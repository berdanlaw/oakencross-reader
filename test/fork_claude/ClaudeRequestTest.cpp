#include <ArduinoJson.h>
#include <gtest/gtest.h>

#include <string>

#include "src/fork/claude/ClaudeAnchor.h"
#include "src/fork/claude/ClaudeModels.h"
#include "src/fork/claude/ClaudeRequest.h"
#include "src/fork/claude/ClaudeStream.h"

namespace {

using forkclaude::RequestOptions;
using forkclaude::RequestWriter;
using forkclaude::StreamParser;
using forkclaude::TextBuffer;

std::string escaped(const std::string& text) {
  TextBuffer buffer;
  EXPECT_TRUE(buffer.appendJsonEscaped(text.data(), text.size()));
  return std::string(buffer.data() ? buffer.data() : "", buffer.size());
}

TEST(ClaudeRequest, EscapesJsonStrings) {
  EXPECT_EQ(escaped("plain"), "plain");
  EXPECT_EQ(escaped("a \"quote\" and \\ slash"), "a \\\"quote\\\" and \\\\ slash");
  EXPECT_EQ(escaped("line\nbreak\ttab\rcr"), "line\\nbreak\\ttab\\rcr");
  EXPECT_EQ(escaped(std::string("nul\x01"
                                "bell\x07",
                                9)),
            "nul\\u0001bell\\u0007");
  EXPECT_EQ(escaped("caf\xC3\xA9 \xE2\x80\x9Cq\xE2\x80\x9D \xF0\x9F\x93\x96"),
            "caf\xC3\xA9 \xE2\x80\x9Cq\xE2\x80\x9D \xF0\x9F\x93\x96");
  // Invalid UTF-8: stray continuation, overlong form, surrogate, cut sequence.
  EXPECT_EQ(escaped("a\x80"
                    "b"),
            "a\\ufffdb");
  EXPECT_EQ(escaped("\xC0\xAF"), "\\ufffd\\ufffd");
  EXPECT_EQ(escaped("\xED\xA0\x80"), "\\ufffd\\ufffd\\ufffd");
  EXPECT_EQ(escaped("end\xE2\x80"), "end\\ufffd\\ufffd");
}

TEST(ClaudeRequest, BuildsAValidConversation) {
  TextBuffer body;
  RequestWriter writer(body);
  RequestOptions options;
  options.model = "claude-opus-5-5";
  options.effort = "medium";
  options.fallbacks = true;
  options.cacheOneHour = true;
  const std::string system = "System \"prompt\"\nline two";
  ASSERT_TRUE(writer.begin(options, system.data(), system.size()));
  ASSERT_TRUE(writer.openBlock());
  ASSERT_TRUE(writer.blockText("Book: T.", 8));
  ASSERT_TRUE(writer.closeBlock(false));
  ASSERT_TRUE(writer.openBlock());
  ASSERT_TRUE(writer.blockText("Chapter: One\n\nIt was \"dark\".", 29));
  ASSERT_TRUE(writer.closeBlock(true));
  ASSERT_TRUE(writer.openBlock());
  ASSERT_TRUE(writer.blockText("Question: why?", 14));
  ASSERT_TRUE(writer.closeBlock(false));
  ASSERT_TRUE(writer.endFirstMessage());
  ASSERT_TRUE(writer.addAssistantTurn(
      R"({"type":"thinking","thinking":"","signature":"sig"},{"type":"text","text":"Because."})"));
  const size_t mark = writer.mark();
  ASSERT_TRUE(writer.addUserTurn("And then?", 9));

  ASSERT_TRUE(writer.finishForSend());
  JsonDocument doc;
  ASSERT_FALSE(deserializeJson(doc, std::string(body.data(), body.size())));
  writer.unfinish();

  EXPECT_STREQ(doc["model"], "claude-opus-5-5");
  EXPECT_EQ(doc["max_tokens"].as<int>(), 16000);
  EXPECT_TRUE(doc["stream"].as<bool>());
  EXPECT_STREQ(doc["output_config"]["effort"], "medium");
  EXPECT_STREQ(doc["fallbacks"], "default");
  EXPECT_STREQ(doc["cache_control"]["ttl"], "1h");
  EXPECT_FALSE(doc["thinking"].is<JsonObject>());
  EXPECT_FALSE(doc["temperature"].is<float>());
  EXPECT_EQ(std::string(doc["system"][0]["text"].as<const char*>()), system);

  JsonArray messages = doc["messages"];
  ASSERT_EQ(messages.size(), 3u);
  EXPECT_STREQ(messages[0]["role"], "user");
  JsonArray first = messages[0]["content"];
  ASSERT_EQ(first.size(), 3u);
  EXPECT_FALSE(first[0]["cache_control"].is<JsonObject>());
  EXPECT_STREQ(first[1]["cache_control"]["type"], "ephemeral");
  EXPECT_STREQ(first[1]["cache_control"]["ttl"], "1h");
  EXPECT_STREQ(first[1]["text"], "Chapter: One\n\nIt was \"dark\".");
  EXPECT_STREQ(messages[1]["role"], "assistant");
  EXPECT_STREQ(messages[1]["content"][0]["signature"], "sig");
  EXPECT_STREQ(messages[2]["content"][0]["text"], "And then?");

  // A failed follow-up is removed again, and the body still closes cleanly.
  writer.rollback(mark);
  ASSERT_TRUE(writer.finishForSend());
  JsonDocument rolledBack;
  ASSERT_FALSE(deserializeJson(rolledBack, std::string(body.data(), body.size())));
  EXPECT_EQ(rolledBack["messages"].size(), 2u);
}

TEST(ClaudeRequest, HaikuSendsNoFallbackAndFiveMinuteCache) {
  TextBuffer body;
  RequestWriter writer(body);
  RequestOptions options;
  options.model = "claude-haiku-5-5";
  options.fallbacks = forkclaude::modelHasFallback(options.model);
  options.cacheOneHour = false;
  ASSERT_TRUE(writer.begin(options, "s", 1));
  ASSERT_TRUE(writer.openBlock() && writer.blockText("q", 1) && writer.closeBlock(true) && writer.endFirstMessage());
  ASSERT_TRUE(writer.finishForSend());
  JsonDocument doc;
  ASSERT_FALSE(deserializeJson(doc, std::string(body.data(), body.size())));
  EXPECT_FALSE(doc["fallbacks"].is<const char*>());
  EXPECT_STREQ(doc["cache_control"]["type"], "ephemeral");
  EXPECT_FALSE(doc["cache_control"]["ttl"].is<const char*>());
  EXPECT_FALSE(doc["messages"][0]["content"][0]["cache_control"]["ttl"].is<const char*>());
}

// --- stream parser -----------------------------------------------------------

constexpr char NORMAL_STREAM[] =
    "event: message_start\n"
    "data: {\"type\":\"message_start\",\"message\":{\"model\":\"claude-opus-5-5\",\"usage\":{\"input_tokens\":12,"
    "\"cache_creation_input_tokens\":3000,\"cache_read_input_tokens\":0,\"output_tokens\":1,"
    "\"cache_creation\":{\"ephemeral_5m_input_tokens\":0,\"ephemeral_1h_input_tokens\":3000}}}}\n\n"
    "event: content_block_start\n"
    "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"thinking\",\"thinking\":\"\","
    "\"signature\":\"\"}}\n\n"
    "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"signature_delta\",\"signature\":"
    "\"EqQBCgIYAhIM\"}}\n\n"
    "data: {\"type\":\"content_block_stop\",\"index\":0}\n\n"
    "event: ping\ndata: {\"type\":\"ping\"}\n\n"
    "data: {\"type\":\"content_block_start\",\"index\":1,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
    "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\"Hello\"}}\n\n"
    "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\", "
    "\\\"world\\\" caf\xC3\xA9.\"}}\n\n"
    "data: {\"type\":\"content_block_stop\",\"index\":1}\n\n"
    "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":42}}\n\n"
    "data: {\"type\":\"message_stop\"}\n\n";

void collect(void* context, const char* text, const size_t length) {
  static_cast<std::string*>(context)->append(text, length);
}

TEST(ClaudeStream, ParsesANormalStream) {
  std::string shown;
  StreamParser parser(collect, &shown);
  parser.feed(NORMAL_STREAM, sizeof(NORMAL_STREAM) - 1);
  parser.finish();
  EXPECT_TRUE(parser.started());
  EXPECT_TRUE(parser.stopped());
  EXPECT_EQ(parser.model(), "claude-opus-5-5");
  EXPECT_EQ(parser.stopReason(), "end_turn");
  EXPECT_EQ(parser.answerText(), "Hello, \"world\" caf\xC3\xA9.");
  EXPECT_EQ(shown, parser.answerText());
  EXPECT_EQ(parser.usage().input, 12u);
  EXPECT_EQ(parser.usage().cacheWrite, 3000u);
  EXPECT_EQ(parser.usage().cacheWrite1h, 3000u);
  EXPECT_EQ(parser.usage().output, 42u);
  EXPECT_EQ(parser.badLines(), 0);

  JsonDocument history;
  ASSERT_FALSE(deserializeJson(history, "[" + parser.historyJson() + "]"));
  ASSERT_EQ(history.size(), 2u);
  EXPECT_STREQ(history[0]["type"], "thinking");
  EXPECT_STREQ(history[0]["thinking"], "");
  EXPECT_STREQ(history[0]["signature"], "EqQBCgIYAhIM");
  EXPECT_STREQ(history[1]["type"], "text");
  EXPECT_STREQ(history[1]["text"], "Hello, \"world\" caf\xC3\xA9.");
}

TEST(ClaudeStream, SplitPacketsAndCrLfGiveTheSameResult) {
  std::string crlf;
  for (const char* p = NORMAL_STREAM; *p; ++p) {
    if (*p == '\n') crlf += '\r';
    crlf += *p;
  }
  StreamParser whole;
  whole.feed(NORMAL_STREAM, sizeof(NORMAL_STREAM) - 1);
  for (const std::string& input : {std::string(NORMAL_STREAM), crlf}) {
    StreamParser split;
    for (const char c : input) split.feed(&c, 1);
    split.finish();
    EXPECT_EQ(split.answerText(), whole.answerText());
    EXPECT_EQ(split.historyJson(), whole.historyJson());
    EXPECT_EQ(split.stopReason(), "end_turn");
  }
}

TEST(ClaudeStream, RefusalMaxTokensAndErrors) {
  StreamParser refusal;
  const std::string refused =
      "data: {\"type\":\"message_start\",\"message\":{\"model\":\"claude-opus-5-5\",\"usage\":{\"input_tokens\":5}}}\n"
      "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"refusal\"},\"usage\":{\"output_tokens\":0}}\n"
      "data: {\"type\":\"message_stop\"}\n";
  refusal.feed(refused.data(), refused.size());
  EXPECT_EQ(refusal.stopReason(), "refusal");
  EXPECT_EQ(refusal.answerText(), "");
  EXPECT_EQ(refusal.historyJson(), "");

  StreamParser cut;
  const std::string cutOff =
      "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"Part\"}}\n"
      "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"max_tokens\"}}\n";
  cut.feed(cutOff.data(), cutOff.size());
  EXPECT_EQ(cut.stopReason(), "max_tokens");
  EXPECT_EQ(cut.answerText(), "Part");

  StreamParser error;
  const std::string failed =
      "event: error\ndata: {\"type\":\"error\",\"error\":{\"type\":\"overloaded_error\",\"message\":\"Overloaded\"}}\n";
  error.feed(failed.data(), failed.size());
  EXPECT_EQ(error.errorType(), "overloaded_error");
  EXPECT_EQ(error.errorMessage(), "Overloaded");

  StreamParser junk;
  const std::string bad = "data: {not json\ndata: {\"type\":\"content_block_delta\",\"index\":7}\n";
  junk.feed(bad.data(), bad.size());
  EXPECT_EQ(junk.badLines(), 2);
}

TEST(ClaudeStream, UnknownBlocksStayInHistoryAndFallbackRulesApply) {
  StreamParser parser;
  const std::string stream =
      "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"thinking\","
      "\"thinking\":\"\",\"signature\":\"a\"}}\n"
      "data: {\"type\":\"content_block_start\",\"index\":1,\"content_block\":{\"type\":\"text\",\"text\":\"Par\"}}\n"
      "data: {\"type\":\"content_block_start\",\"index\":2,\"content_block\":{\"type\":\"mystery\",\"x\":1}}\n"
      "data: {\"type\":\"content_block_start\",\"index\":3,\"content_block\":{\"type\":\"fallback\","
      "\"from\":{\"model\":\"claude-opus-5-5\"},\"to\":{\"model\":\"claude-opus-4-8\"}}}\n"
      "data: {\"type\":\"content_block_start\",\"index\":4,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n"
      "data: {\"type\":\"content_block_start\",\"index\":5,\"content_block\":{\"type\":\"redacted_thinking\","
      "\"data\":\"zz\"}}\n"
      "data: {\"type\":\"content_block_start\",\"index\":6,\"content_block\":{\"type\":\"text\",\"text\":\"tial\"}}\n"
      "data: {\"type\":\"some_new_event\",\"x\":2}\n";
  parser.feed(stream.data(), stream.size());
  EXPECT_TRUE(parser.fellBack());
  EXPECT_EQ(parser.answerText(), "Partial");
  JsonDocument history;
  ASSERT_FALSE(deserializeJson(history, "[" + parser.historyJson() + "]"));
  // Before the fallback: thinking and unknown blocks are left out, text stays.
  ASSERT_EQ(history.size(), 4u);
  EXPECT_STREQ(history[0]["type"], "text");
  EXPECT_STREQ(history[1]["type"], "fallback");
  EXPECT_STREQ(history[1]["to"]["model"], "claude-opus-4-8");
  // After it: everything except the empty text block.
  EXPECT_STREQ(history[2]["type"], "redacted_thinking");
  EXPECT_STREQ(history[2]["data"], "zz");
  EXPECT_STREQ(history[3]["text"], "tial");

  StreamParser plain;
  const std::string unknown =
      "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"mystery\",\"x\":1}}\n";
  plain.feed(unknown.data(), unknown.size());
  EXPECT_EQ(plain.historyJson(), "{\"type\":\"mystery\",\"x\":1}");
}

TEST(ClaudeStream, FallbackNamesTheModelThatAnswered) {
  StreamParser parser;
  const std::string stream =
      "data: {\"type\":\"message_start\",\"message\":{\"model\":\"claude-opus-5-5\",\"usage\":{}}}\n"
      "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"A\"}}\n"
      "data: {\"type\":\"content_block_start\",\"index\":1,\"content_block\":{\"type\":\"fallback\","
      "\"from\":{\"model\":\"claude-opus-5-5\"},\"to\":{\"model\":\"claude-opus-4-8\"}}}\n";
  parser.feed(stream.data(), stream.size());
  EXPECT_EQ(parser.model(), "claude-opus-4-8");
}

// --- cost --------------------------------------------------------------------

TEST(ClaudeModels, EstimatesCost) {
  forkclaude::Usage usage;
  usage.input = 1000;
  usage.cacheWrite = 100000;
  usage.cacheRead = 0;
  usage.output = 200;
  uint64_t nanos = 0;
  // Opus 5.5, 1-hour writes at 2x input: 1000*4000 + 200*20000 + 100000*8000.
  ASSERT_TRUE(forkclaude::estimateCostNanos("claude-opus-5-5", usage, true, nanos));
  EXPECT_EQ(nanos, 4000000ull + 4000000ull + 800000000ull);
  // 5-minute writes at 1.25x.
  ASSERT_TRUE(forkclaude::estimateCostNanos("claude-opus-5-5", usage, false, nanos));
  EXPECT_EQ(nanos, 4000000ull + 4000000ull + 500000000ull);
  // Reported split wins over the setting.
  usage.cacheSplitKnown = true;
  usage.cacheWrite1h = 0;
  ASSERT_TRUE(forkclaude::estimateCostNanos("claude-opus-5-5", usage, true, nanos));
  EXPECT_EQ(nanos, 4000000ull + 4000000ull + 500000000ull);

  // Haiku 5.5 above 100K prompt tokens: every rate goes up.
  forkclaude::Usage haiku;
  haiku.input = 150000;
  haiku.output = 100;
  ASSERT_TRUE(forkclaude::estimateCostNanos("claude-haiku-5-5", haiku, false, nanos));
  EXPECT_EQ(nanos, 150000ull * 500 + 100ull * 2500);
  haiku.input = 90000;
  ASSERT_TRUE(forkclaude::estimateCostNanos("claude-haiku-5-5", haiku, false, nanos));
  EXPECT_EQ(nanos, 90000ull * 100 + 100ull * 500);

  EXPECT_FALSE(forkclaude::estimateCostNanos("claude-unknown", haiku, false, nanos));

  char text[32];
  bool under = false;
  forkclaude::formatCost(30000000, text, sizeof(text), under);
  EXPECT_STREQ(text, "$0.03");
  EXPECT_FALSE(under);
  forkclaude::formatCost(1000000, text, sizeof(text), under);
  EXPECT_STREQ(text, "$0.00");
  EXPECT_TRUE(under);
  forkclaude::formatCost(0, text, sizeof(text), under);
  EXPECT_STREQ(text, "$0.00");
  EXPECT_FALSE(under);
  forkclaude::formatCost(1234567890, text, sizeof(text), under);
  EXPECT_STREQ(text, "$1.23");
}

TEST(ClaudeModels, ChoicesKeepTheirStoredValues) {
  // Stored in NVS: these numbers must never change.
  EXPECT_EQ(static_cast<int>(forkclaude::ModelChoice::Opus), 0);
  EXPECT_EQ(static_cast<int>(forkclaude::ModelChoice::Sonnet), 1);
  EXPECT_EQ(static_cast<int>(forkclaude::ModelChoice::Haiku), 2);
  EXPECT_EQ(static_cast<int>(forkclaude::ModelChoice::Custom), 255);
  EXPECT_TRUE(forkclaude::isModelChoice(255));
  EXPECT_FALSE(forkclaude::isModelChoice(3));
  EXPECT_STREQ(forkclaude::choiceName(forkclaude::ModelChoice::Sonnet), "Sonnet 5.5");
  EXPECT_EQ(forkclaude::choiceName(forkclaude::ModelChoice::Custom), nullptr);
  EXPECT_EQ(forkclaude::MODEL_CHOICES[forkclaude::MODEL_CHOICE_COUNT - 1], forkclaude::ModelChoice::Custom);
}

TEST(ClaudeModels, ValidatesModelIds) {
  EXPECT_TRUE(forkclaude::isValidModelId("claude-opus-5-5"));
  EXPECT_TRUE(forkclaude::isValidModelId("claude-x:1.0_beta"));
  EXPECT_FALSE(forkclaude::isValidModelId(""));
  EXPECT_FALSE(forkclaude::isValidModelId("bad\"id"));
  EXPECT_FALSE(forkclaude::isValidModelId("space id"));
  EXPECT_FALSE(forkclaude::modelHasFallback("claude-haiku-5-5"));
  EXPECT_TRUE(forkclaude::modelHasFallback("claude-sonnet-5-5"));
}

// --- reading position after followed links -----------------------------------

TEST(ClaudeAnchor, UsesTheEarliestKnownPosition) {
  using forkclaude::askAnchor;
  using forkclaude::BookSpot;
  // No links followed: the current page.
  BookSpot spot = askAnchor({5, 12}, nullptr, 0);
  EXPECT_EQ(spot.spine, 5);
  EXPECT_EQ(spot.page, 12);
  // In endnotes at the back: where the link was followed.
  const BookSpot inNotes[] = {{5, 12}};
  spot = askAnchor({39, 3}, inNotes, 1);
  EXPECT_EQ(spot.spine, 5);
  EXPECT_EQ(spot.page, 12);
  // Back on the reading page through the notes' return links.
  const BookSpot returned[] = {{5, 12}, {39, 3}, {5, 12}};
  spot = askAnchor({5, 12}, returned, 3);
  EXPECT_EQ(spot.spine, 5);
  EXPECT_EQ(spot.page, 12);
  // A note at the end of the same chapter.
  const BookSpot sameChapter[] = {{5, 12}};
  spot = askAnchor({5, 30}, sameChapter, 1);
  EXPECT_EQ(spot.spine, 5);
  EXPECT_EQ(spot.page, 12);
  // Read on past an earlier link (a contents page): the earlier position is
  // only the default; the reader is asked which page to use.
  spot = askAnchor({7, 2}, inNotes, 1);
  EXPECT_EQ(spot.spine, 5);
}

}  // namespace
