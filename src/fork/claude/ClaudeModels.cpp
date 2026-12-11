#include "ClaudeModels.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>

namespace forkclaude {

namespace {

// Dollars per million tokens, in billionths of a dollar per token. Anthropic
// API list prices as of 2026-12; verify before relying on them.
struct Price {
  const char* id;
  const char* shortName;
  uint32_t input;
  uint32_t output;
  uint32_t cacheRead;
  // Haiku 5.5 charges more for every token once a prompt exceeds this size.
  uint32_t longPromptTokens;
  uint32_t longInput;
  uint32_t longOutput;
  uint32_t longCacheRead;
};

constexpr Price PRICES[] = {
    {"claude-opus-5-5", "Opus 5.5", 4000, 20000, 200, 0, 0, 0, 0},
    {"claude-sonnet-5-5", "Sonnet 5.5", 2000, 10000, 100, 0, 0, 0, 0},
    // Cache reads at the usual tenth of the input price.
    {"claude-haiku-5-5", "Haiku 5.5", 100, 500, 10, 100000, 500, 2500, 50},
    // Possible server-side fallback targets.
    {"claude-opus-5", "Opus 5", 5000, 25000, 500, 0, 0, 0, 0},
    {"claude-opus-4-8", "Opus 4.8", 5000, 25000, 500, 0, 0, 0, 0},
    {"claude-sonnet-5", "Sonnet 5", 2000, 10000, 200, 0, 0, 0, 0},
};

const Price* findPrice(const char* modelId) {
  if (!modelId) return nullptr;
  const auto* end = std::end(PRICES);
  const auto* found =
      std::find_if(std::begin(PRICES), end, [modelId](const Price& price) { return strcmp(price.id, modelId) == 0; });
  return found == end ? nullptr : found;
}

}  // namespace

const ModelChoice MODEL_CHOICES[] = {ModelChoice::Opus, ModelChoice::Sonnet, ModelChoice::Haiku, ModelChoice::Custom};
const size_t MODEL_CHOICE_COUNT = sizeof(MODEL_CHOICES) / sizeof(MODEL_CHOICES[0]);

bool isModelChoice(const int value) {
  return std::any_of(std::begin(MODEL_CHOICES), std::end(MODEL_CHOICES),
                     [value](const ModelChoice choice) { return static_cast<int>(choice) == value; });
}

const char* choiceName(const ModelChoice choice) { return modelShortName(builtinModelId(choice)); }

const char* builtinModelId(const ModelChoice choice) {
  switch (choice) {
    case ModelChoice::Opus:
      return "claude-opus-5-5";
    case ModelChoice::Sonnet:
      return "claude-sonnet-5-5";
    case ModelChoice::Haiku:
      return "claude-haiku-5-5";
    default:
      return nullptr;
  }
}

const char* modelShortName(const char* modelId) {
  const Price* price = findPrice(modelId);
  return price ? price->shortName : nullptr;
}

bool modelHasFallback(const char* modelId) { return modelId && strncmp(modelId, "claude-haiku", 12) != 0; }

const char* effortValue(const Effort effort) {
  switch (effort) {
    case Effort::Low:
      return "low";
    case Effort::High:
      return "high";
    default:
      return "medium";
  }
}

bool isValidModelId(const char* modelId) {
  if (!modelId) return false;
  const size_t length = strlen(modelId);
  if (length == 0 || length >= CUSTOM_MODEL_CAP) return false;
  for (size_t i = 0; i < length; i++) {
    const char c = modelId[i];
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                    c == '.' || c == '_' || c == ':';
    if (!ok) return false;
  }
  return true;
}

bool estimateCostNanos(const char* servedModel, const Usage& usage, const bool requestedOneHourCache, uint64_t& nanos) {
  const Price* price = findPrice(servedModel);
  if (!price) return false;
  const uint64_t prompt = static_cast<uint64_t>(usage.input) + usage.cacheWrite + usage.cacheRead;
  const bool longPrompt = price->longPromptTokens && prompt > price->longPromptTokens;
  const uint64_t input = longPrompt ? price->longInput : price->input;
  const uint64_t output = longPrompt ? price->longOutput : price->output;
  const uint64_t cacheRead = longPrompt ? price->longCacheRead : price->cacheRead;
  // Cache writes: 1.25x input for 5 minutes, 2x for 1 hour.
  uint64_t oneHour = usage.cacheSplitKnown ? usage.cacheWrite1h : (requestedOneHourCache ? usage.cacheWrite : 0);
  if (oneHour > usage.cacheWrite) oneHour = usage.cacheWrite;
  const uint64_t fiveMinute = usage.cacheWrite - oneHour;
  nanos = usage.input * input + usage.output * output + usage.cacheRead * cacheRead + oneHour * input * 2 +
          fiveMinute * input * 5 / 4;
  return true;
}

void formatCost(const uint64_t nanos, char* out, const size_t capacity, bool& underOneCent) {
  const uint64_t cents = (nanos + 5000000) / 10000000;
  underOneCent = nanos > 0 && cents == 0;
  snprintf(out, capacity, "$%u.%02u", static_cast<unsigned>(cents / 100), static_cast<unsigned>(cents % 100));
}

}  // namespace forkclaude

#endif
