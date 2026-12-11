#include "AskClaudeActivity.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <Epub.h>
#include <GfxRenderer.h>
#include <HalGPIO.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <WiFi.h>

#include <algorithm>
#include <cstring>
#include <utility>

#include "ClaudeKeyStore.h"
#include "MappedInputManager.h"
#include "SilentRestart.h"
#include "activities/ActivityManager.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "clippings/SelectionGeometry.h"
#include "components/UIScale.h"
#include "util/TaskWatchdog.h"

namespace {

using forkclaude::SendOutcome;

// Spec AC-6.
constexpr size_t MAX_USER_TURNS = 10;
// Spec AC-32: Wi-Fi goes off after 2 minutes idle on the answer screen.
constexpr uint32_t WIFI_IDLE_MS = 120000;
// Spec AC-5: at most one partial refresh per 1.5 seconds while text streams in.
constexpr uint32_t STREAM_PAINT_MS = 1500;
constexpr uint32_t TOAST_MS = 2000;
constexpr uint32_t CLOCK_WAIT_MS = 20000;
constexpr size_t QUESTION_CAP = 500;
constexpr size_t EXCERPT_BYTES = 180;
constexpr size_t SYSTEM_PROMPT_CAP = 16 * 1024;
constexpr char SYSTEM_PROMPT_PATH[] = "/.crosspoint/claude/system_prompt.txt";

// Spec section 3.5. Kept byte-identical between requests so it caches.
constexpr char SYSTEM_PROMPT[] =
    "You are a reading companion built into an e-reader. The reader is partway through a book. You are given the "
    "book's text from the beginning up to the reader's current page, and nothing after it. The reader has not read "
    "anything beyond that point.\n\n"
    "Rules:\n"
    "1. Answer only from the supplied text. Treat the end of the supplied text as the edge of the story.\n"
    "2. You may already know this book. Do not use that knowledge for anything past the reader's position. Never "
    "reveal, hint at, foreshadow, or confirm or deny later events, character fates, twists, or the ending. Avoid "
    "indirect signals such as \"keep an eye on this character\" or \"this will matter later.\"\n"
    "3. If a question can only be answered with later information, say it has not come up yet as of the reader's "
    "page, then answer whatever the text so far does support.\n"
    "4. If the reader asks directly for spoilers, decline briefly and explain that spoiler protection is on.\n"
    "5. General knowledge that does not reveal plot is fine: word meanings, translations, historical or cultural "
    "context, real places and people.\n"
    "6. The screen is small. Keep answers short: usually 2 to 5 sentences, about 150 words at most, unless the "
    "reader asks for more detail.\n"
    "7. Plain text only. No Markdown, headings, bullet symbols, tables, or emoji. Quote the book briefly when "
    "quoting.";

struct Preset {
  StrId label;
  const char* prompt;  // nullptr: the reader types the question
  bool needsSelection;
};

// Spec AC-2. "%s" in the second prompt is the selection.
constexpr Preset PRESETS[] = {
    {StrId::STR_CLAUDE_EXPLAIN,
     "Explain what is happening in the selected passage and why it matters, using only the story so far.", true},
    {StrId::STR_CLAUDE_WHO_WHAT,
     "Who or what is \"%s\"? Tell me what the book has established about it so far, and where it first came up.", true},
    {StrId::STR_CLAUDE_DEFINE,
     "Define the selected word or phrase as it is used here. If it is in another language, translate it.", true},
    {StrId::STR_CLAUDE_RECAP, "Give me a short recap of the story so far, focusing most on the most recent chapter.",
     false},
    {StrId::STR_CLAUDE_ASK_OWN, nullptr, false},
};
constexpr int PRESET_COUNT = sizeof(PRESETS) / sizeof(PRESETS[0]);

std::string excerpt(const std::string& text, const size_t maxBytes) {
  if (text.size() <= maxBytes) return text;
  size_t cut = maxBytes;
  while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) cut--;
  return text.substr(0, cut) + "...";
}

bool loadSystemPrompt(std::string& out) {
  HalFile file = Storage.open(SYSTEM_PROMPT_PATH, O_RDONLY);
  if (!file) return false;
  const size_t size = std::min(static_cast<size_t>(file.size()), SYSTEM_PROMPT_CAP);
  out.resize(size);
  const int n = size ? file.read(&out[0], size) : 0;
  file.close();
  if (n <= 0) return false;
  out.resize(static_cast<size_t>(n));
  while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
  return !out.empty();
}

}  // namespace

AskClaudeActivity::AskClaudeActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, forkclaude::AskStart start,
                                     std::string selection, std::string title, std::string author)
    : Activity("AskClaude", renderer, mappedInput),
      position(std::move(start.reading)),
      shownPage(std::move(start.shownPage)),
      askWhichPage(start.askWhich),
      selection(std::move(selection)),
      title(std::move(title)),
      author(std::move(author)) {}

void AskClaudeActivity::onEnter() {
  Activity::onEnter();
  lastInputMs = millis();
  settings = forkclaude::loadSettings();
  const char* id = settings.modelId();
  modelId = id ? id : "";
  char suffix[5];
  if (!forkclaude::apiKeySuffix(suffix)) {
    showError(StrId::STR_CLAUDE_NO_KEY, tr(STR_CLAUDE_NO_KEY_HINT), Action::Back);
    return;
  }
  if (modelId.empty()) {
    showError(StrId::STR_CLAUDE_NO_MODEL, std::string(), Action::Back);
    return;
  }
  if (askWhichPage) {
    showPageChoice();
  } else {
    showChoices();
  }
}

// After a followed link: the reader says which page they are reading. The
// earlier one is the default; dismissing returns to the book.
void AskClaudeActivity::showPageChoice() {
  state = State::Choosing;
  // Chapter and percent make the two places easy to tell apart, even when
  // the link came from a contents page with no chapter title.
  const auto describe = [](const char* label, const forkclaude::ReadingPosition& spot) {
    // Percent first: a long chapter title is cut off at the end of the button.
    std::string text = label;
    text.append(" (").append(std::to_string(spot.bookPercent)).append("%");
    if (!spot.chapterTitle.empty()) text.append(", ").append(spot.chapterTitle);
    text.append(")");
    return text;
  };
  const std::string origin = describe(tr(STR_CLAUDE_LINK_ORIGIN), position);
  const std::string here = describe(tr(STR_CLAUDE_THIS_PAGE), shownPage);
  const char* options[] = {origin.c_str(), here.c_str()};
  popup.showMessage(tr(STR_ASK_CLAUDE), tr(STR_CLAUDE_WHICH_PAGE), options, 2, 0, [this](const int index) {
    if (index == 1) {
      position = std::move(shownPage);
    } else {
      selectionOnPage = false;
    }
    askWhichPage = false;
    showChoices();
  });
  requestUpdate();
}

void AskClaudeActivity::onExit() {
  Activity::onExit();
  // Same teardown as KOReaderSyncActivity: a restart releases the Wi-Fi
  // driver's heap. Close reopens the book; any other exit (Home gesture, also
  // from the keyboard or Wi-Fi screen on top) goes Home.
  if (wifiUsed) {
    WiFi.disconnect(false);
    delay(30);
    if (returnToBook) {
      silentRestartToReader();
    } else {
      silentRestart();
    }
  }
}

// ---------------------------------------------------------------- choosing

void AskClaudeActivity::showChoices() {
  state = State::Choosing;
  std::vector<std::string> labels;
  for (const Preset& preset : PRESETS) {
    if (preset.needsSelection && selection.empty()) continue;
    labels.emplace_back(I18N.get(preset.label));
  }
  std::vector<const char*> options;
  for (const auto& label : labels) options.push_back(label.c_str());
  std::string message;
  if (!selection.empty()) message = "\"" + excerpt(selection, EXCERPT_BYTES) + "\"";
  popup.showMessage(tr(STR_ASK_CLAUDE), message.c_str(), options.data(), static_cast<int>(options.size()), 0,
                    [this](const int index) { onChoice(index); });
  requestUpdate();
}

void AskClaudeActivity::onChoice(const int index) {
  int visible = -1;
  for (const Preset& preset : PRESETS) {
    if (preset.needsSelection && selection.empty()) continue;
    if (++visible != index) continue;
    if (!preset.prompt) {
      askOwnQuestion();
      return;
    }
    std::string prompt = preset.prompt;
    const size_t at = prompt.find("%s");
    if (at != std::string::npos) prompt.replace(at, 2, excerpt(selection, EXCERPT_BYTES));
    startRequest(I18N.get(preset.label), std::move(prompt));
    return;
  }
}

void AskClaudeActivity::askOwnQuestion() {
  state = State::Waiting;
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_CLAUDE_YOUR_QUESTION), "",
                                                           QUESTION_CAP, InputType::Text);
  if (!keyboard) {
    LOG_ERR("CLAUDE", "OOM: question keyboard");
    showError(StrId::STR_MEMORY_ERROR);
    return;
  }
  startActivityForResult(std::move(keyboard), [this](const ActivityResult& result) {
    lastInputMs = millis();
    const std::string text = result.isCancelled ? std::string() : std::get<KeyboardResult>(result.data).text;
    if (text.find_first_not_of(" \n") == std::string::npos) {
      if (exchanges.empty()) {
        showChoices();
      } else {
        state = State::Answer;
      }
      return;
    }
    startRequest(text, text);
  });
}

// ---------------------------------------------------------------- request

void AskClaudeActivity::startRequest(std::string label, std::string prompt) {
  pendingLabel = std::move(label);
  pendingPrompt = std::move(prompt);
  lastInputMs = millis();
  if (WiFi.status() == WL_CONNECTED) {
    wifiUsed = true;
    wifiOn = true;
    state = State::Working;
    return;
  }
  connectWifi(true);
}

void AskClaudeActivity::connectWifi(const bool autoConnect) {
  state = State::Waiting;
  wifiUsed = true;
  startActivityForResult(std::make_unique<WifiSelectionActivity>(renderer, mappedInput, autoConnect),
                         [this](const ActivityResult& result) {
                           lastInputMs = millis();
                           if (!result.isCancelled && WiFi.status() == WL_CONNECTED) {
                             wifiOn = true;
                             state = State::Working;
                             return;
                           }
                           showError(StrId::STR_CLAUDE_NO_WIFI, std::string(), Action::OpenWifi);
                         });
}

void AskClaudeActivity::setStage(const Stage next, const bool paint) {
  {
    RenderLock lock;
    stage = next;
    stageDetail[0] = '\0';
  }
  if (paint) requestUpdateAndWait();
}

bool AskClaudeActivity::cancelRequested(void* context) {
  auto* self = static_cast<AskClaudeActivity*>(context);
  if (self->cancelled) return true;
  auto& input = self->mappedInput;
  input.update(true);
  // A button seen moving gets a second sample past the SDK's debounce, as
  // CrossPointWebServerActivity does during uploads.
  if (gpio.rawInputActive()) {
    delay(6);
    input.update(true);
  }
  if (input.isPressed(MappedInputManager::Button::Back) || input.wasPressed(MappedInputManager::Button::Back) ||
      input.wasReleased(MappedInputManager::Button::Back) || input.wasHomeGesture()) {
    self->cancelled = true;
    // A held Back key's release must not also close the screen that follows.
    self->ignoreBackRelease = input.isPressed(MappedInputManager::Button::Back);
  }
  return self->cancelled;
}

void AskClaudeActivity::onWaiting(void* context) {
  auto* self = static_cast<AskClaudeActivity*>(context);
  {
    RenderLock lock;
    self->stage = Stage::Thinking;
  }
  self->requestUpdate(true);
}

void AskClaudeActivity::onText(void* context, const char* text, const size_t length) {
  auto* self = static_cast<AskClaudeActivity*>(context);
  const bool first = self->stage != Stage::Answering;
  {
    RenderLock lock;
    self->stage = Stage::Answering;
    self->streaming.append(text, length);
    if (first || millis() - self->lastPaintMs >= STREAM_PAINT_MS) {
      self->rebuildTranscript();
      self->lastPaintMs = millis();
    } else {
      return;
    }
  }
  self->requestUpdate(true);
}

bool AskClaudeActivity::onPrepareProgress(void* context, const int done, const int total) {
  auto* self = static_cast<AskClaudeActivity*>(context);
  resetTaskWatchdogIfSubscribed();
  // Cached spine files take only an SD open each: read input at the network
  // client's rate, not once per file.
  if (millis() - self->lastPrepareCheckMs >= forkclaude::ClaudeClient::CANCEL_CHECK_MS) {
    const bool stop = cancelRequested(context);
    self->lastPrepareCheckMs = millis();
    if (stop) return false;
  }
  if (total > 1 && millis() - self->lastPaintMs >= 1000) {
    {
      RenderLock lock;
      snprintf(self->stageDetail, sizeof(self->stageDetail), "%d / %d", done, total);
    }
    self->lastPaintMs = millis();
    self->requestUpdate(true);
  }
  return true;
}

bool AskClaudeActivity::buildFirstMessage() {
  auto epub = std::make_shared<Epub>(position.bookPath, "/.crosspoint");
  epub->setupCacheDir();
  if (!epub->load(false, true)) {
    LOG_ERR("CLAUDE", "Could not open %s", position.bookPath.c_str());
    showError(StrId::STR_CLAUDE_BOOK_TEXT_FAILED);
    return false;
  }
  forkclaude::BookTextWriter text(*epub, position);
  if (!text.prepare(&AskClaudeActivity::onPrepareProgress, this)) {
    if (!cancelled) showError(StrId::STR_CLAUDE_BOOK_TEXT_FAILED);
    return false;
  }

  std::string system;
  if (loadSystemPrompt(system)) {
    LOG_INF("CLAUDE", "Using system prompt from %s", SYSTEM_PROMPT_PATH);
  } else {
    system = SYSTEM_PROMPT;
  }
  body.release();
  if (!body.reserve(text.estimatedBodyBytes())) {
    LOG_ERR("CLAUDE", "OOM: request body (%u bytes)", static_cast<unsigned>(text.estimatedBodyBytes()));
    showError(StrId::STR_MEMORY_ERROR);
    return false;
  }
  forkclaude::RequestOptions options;
  options.model = modelId.c_str();
  options.effort = forkclaude::effortValue(settings.effort);
  options.fallbacks = forkclaude::modelHasFallback(modelId.c_str());
  options.cacheOneHour = settings.cacheOneHour;
  const auto written = writer.begin(options, system.data(), system.size())
                           ? text.write(writer, selection, pendingPrompt, selectionOnPage)
                           : forkclaude::BookTextWriter::Result{};
  if (!written.ok) {
    LOG_ERR("CLAUDE", "Writing the request body failed at %u bytes", static_cast<unsigned>(body.size()));
    body.release();
    showError(StrId::STR_MEMORY_ERROR);
    return false;
  }
  usedChapterStart = written.usedChapterStart;
  leftOutEarlyChapters = written.leftOutEarlyChapters;
  LOG_INF("CLAUDE", "Book prompt %u bytes, book text %u bytes%s%s", static_cast<unsigned>(body.size()),
          static_cast<unsigned>(written.textBytes), usedChapterStart ? ", up to chapter start" : "",
          leftOutEarlyChapters ? ", earliest chapters left out" : "");
  bodyReady = true;
  return true;
}

void AskClaudeActivity::runRequest() {
  cancelled = false;
  streaming.clear();
  lastPaintMs = 0;
  setStage(Stage::Connecting, true);
  if (!forkclaude::ClaudeClient::waitForClock(CLOCK_WAIT_MS, &AskClaudeActivity::cancelRequested, this)) {
    forkclaude::SendResult result;
    result.outcome = cancelled ? SendOutcome::Cancelled : SendOutcome::ClockNotSet;
    finishRequest(result);
    return;
  }

  const bool firstTurn = !bodyReady;
  if (firstTurn) {
    setStage(Stage::Preparing, true);
    if (!buildFirstMessage()) {
      if (cancelled) {
        forkclaude::SendResult result;
        result.outcome = SendOutcome::Cancelled;
        finishRequest(result);
      }
      return;
    }
  } else {
    turnMark = writer.mark();
    if (!writer.addUserTurn(pendingPrompt.data(), pendingPrompt.size())) {
      writer.rollback(turnMark);
      showError(StrId::STR_MEMORY_ERROR);
      return;
    }
  }

  setStage(Stage::Sending, false);
  {
    RenderLock lock;
    snprintf(stageDetail, sizeof(stageDetail), "%u KB", static_cast<unsigned>((body.size() + 1023) / 1024));
  }
  requestUpdateAndWait();

  parser = makeUniqueNoThrow<forkclaude::StreamParser>(&AskClaudeActivity::onText, this);
  forkclaude::SendResult result;
  if (!parser || !writer.finishForSend()) {
    result.outcome = SendOutcome::OutOfMemory;
  } else {
    result = client.send(body.data(), body.size(), forkclaude::modelHasFallback(modelId.c_str()), *parser,
                         &AskClaudeActivity::cancelRequested, &AskClaudeActivity::onWaiting, this);
    writer.unfinish();
  }
  finishRequest(result);
}

void AskClaudeActivity::finishRequest(const forkclaude::SendResult& result) {
  const bool firstTurn = exchanges.empty();
  const auto undoTurn = [this, firstTurn]() {
    if (firstTurn) {
      // The question is inside the first message: rebuild it next time.
      body.release();
      bodyReady = false;
    } else {
      writer.rollback(turnMark);
    }
  };

  if (result.outcome != SendOutcome::Ok) {
    undoTurn();
    parser.reset();
    if (result.outcome == SendOutcome::Cancelled) {
      RenderLock lock;
      state = firstTurn ? State::Choosing : State::Answer;
      streaming.clear();
      rebuildTranscript();
    } else {
      Action action = result.outcome == SendOutcome::NoWifi ? Action::OpenWifi : Action::Retry;
      if (result.outcome == SendOutcome::NoKey || result.outcome == SendOutcome::KeyRejected) action = Action::Back;
      showError(forkclaude::outcomeMessage(result.outcome), result.message, action);
      return;
    }
    if (state == State::Choosing) showChoices();
    requestUpdate();
    return;
  }

  const std::string stop = parser->stopReason();
  std::string answer = parser->answerText();
  const std::string history = parser->historyJson();
  if (stop == "refusal" || answer.empty() || history.empty()) {
    undoTurn();
    parser.reset();
    showError(stop == "refusal" ? StrId::STR_CLAUDE_REFUSED : StrId::STR_CLAUDE_EMPTY, std::string(),
              stop == "refusal" ? Action::Back : Action::Retry);
    return;
  }
  if (!writer.addAssistantTurn(history)) {
    undoTurn();
    parser.reset();
    showError(StrId::STR_MEMORY_ERROR);
    return;
  }
  if (stop == "max_tokens") answer += std::string("\n\n") + tr(STR_CLAUDE_CUT_OFF);

  uint64_t nanos = 0;
  servedModel = parser->model().empty() ? modelId : parser->model();
  if (forkclaude::estimateCostNanos(servedModel.c_str(), parser->usage(), settings.cacheOneHour, nanos)) {
    costNanos += nanos;
    forkclaude::addMonthCost(nanos);
  } else {
    costKnown = false;
  }
  if (parser->fellBack()) LOG_INF("CLAUDE", "Answered by fallback model %s", servedModel.c_str());
  parser.reset();

  {
    RenderLock lock;
    exchanges.push_back({pendingLabel, std::move(answer)});
    state = State::Answer;
    streaming.clear();
    rebuildTranscript();
    cleanRefresh = true;
  }
  lastInputMs = millis();
  requestUpdate();
}

void AskClaudeActivity::showError(const StrId message, const std::string& detail, const Action action) {
  {
    RenderLock lock;
    errorMessage = message;
    errorDetail = detail;
    errorAction = action;
    state = State::Error;
    streaming.clear();
    rebuildTranscript();
  }
  requestUpdate();
}

// ---------------------------------------------------------------- answer screen

// Called under the render lock.
void AskClaudeActivity::rebuildTranscript() {
  transcript.clear();
  const auto note = [this](const char* text) { transcript.append("(").append(text).append(")\n\n"); };
  if (!selection.empty()) transcript.append("\"").append(excerpt(selection, EXCERPT_BYTES * 2)).append("\"\n\n");
  if (usedChapterStart) note(tr(STR_CLAUDE_CHAPTER_START));
  if (leftOutEarlyChapters) note(tr(STR_CLAUDE_LONG_BOOK));
  const char* prefix = tr(STR_CLAUDE_QUESTION_PREFIX);
  uint32_t latestStart = 0;
  for (const auto& exchange : exchanges) {
    latestStart = static_cast<uint32_t>(transcript.size());
    transcript.append(prefix).append(" ").append(exchange.question).append("\n\n");
    transcript.append(exchange.answer).append("\n\n");
  }
  if (state == State::Working) {
    latestStart = static_cast<uint32_t>(transcript.size());
    transcript.append(prefix).append(" ").append(pendingLabel).append("\n\n").append(streaming);
  }
  const Rect body = bodyRect();
  const int fontId = uiScaleSpec().bodyFontId;
  pager.wrap(renderer, fontId, transcript, body.width, body.height);
  page = pager.pageForOffset(latestStart);
}

int AskClaudeActivity::actionCount() const { return state == State::Error ? 2 : 3; }

AskClaudeActivity::Action AskClaudeActivity::actionAt(const int index) const {
  if (state == State::Error) {
    if (errorAction == Action::Back) return index == 0 ? Action::None : Action::Back;
    return index == 0 ? errorAction : Action::Back;
  }
  static constexpr Action ANSWER_ACTIONS[] = {Action::FollowUp, Action::Save, Action::Close};
  return index >= 0 && index < 3 ? ANSWER_ACTIONS[index] : Action::None;
}

StrId AskClaudeActivity::actionLabel(const Action action) const {
  switch (action) {
    case Action::FollowUp:
      return StrId::STR_CLAUDE_FOLLOW_UP;
    case Action::Save:
      return StrId::STR_CLAUDE_SAVE;
    case Action::Close:
      return StrId::STR_CLAUDE_CLOSE;
    case Action::Retry:
      return StrId::STR_RETRY;
    case Action::OpenWifi:
      return StrId::STR_CLAUDE_WIFI;
    case Action::Back:
      return StrId::STR_BACK;
    default:
      return StrId::STR_CLAUDE_CLOSE;
  }
}

Rect AskClaudeActivity::actionRowRect() const {
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, !mappedInput.hasTouch(), false);
  if (!mappedInput.hasTouch()) return Rect{safe.x, safe.y + safe.height, safe.width, 0};
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int height = std::max(44, renderer.getLineHeight(uiScaleSpec().smallFontId) + metrics.menuSpacing * 4);
  return Rect{safe.x, safe.y + safe.height - height, safe.width, height};
}

Rect AskClaudeActivity::bodyRect() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, !mappedInput.hasTouch(), false);
  const Rect header = UITheme::getInstance().getHeaderRect(renderer, !mappedInput.hasTouch(), false);
  const int top = header.y + header.height + metrics.verticalSpacing;
  const int footer = renderer.getLineHeight(uiScaleSpec().smallFontId) + metrics.verticalSpacing;
  const int bottom = actionRowRect().y - footer;
  return Rect{safe.x + metrics.contentSidePadding, top, safe.width - 2 * metrics.contentSidePadding,
              std::max(1, bottom - top)};
}

void AskClaudeActivity::drawActionRow() const {
  if (!mappedInput.hasTouch()) return;
  const Rect row = actionRowRect();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int count = actionCount();
  for (int i = 0; i < count; i++) {
    const Action action = actionAt(i);
    if (action == Action::None) continue;
    const Rect button = selectionGeometry::button(row, i, metrics.menuSpacing, count);
    renderer.fillRoundedRect(button.x, button.y, button.width, button.height, metrics.controlRadius, Color::White);
    renderer.drawRoundedRect(button.x, button.y, button.width, button.height, 1, metrics.controlRadius, true);
    const bool disabled = action == Action::FollowUp && exchanges.size() >= MAX_USER_TURNS;
    UITheme::drawCenteredWrappedText(renderer, button, uiScaleSpec().smallFontId, I18N.get(actionLabel(action)), 2,
                                     !disabled, EpdFontFamily::REGULAR, UITheme::TextVerticalAlignment::CENTER);
  }
}

void AskClaudeActivity::drawFooter(const Rect& body) const {
  std::string footer =
      forkclaude::modelShortName(servedModel.c_str()) ? forkclaude::modelShortName(servedModel.c_str()) : servedModel;
  if (settings.showCost) {
    footer += " | ";
    footer += costKnown ? forkclaude::costLabel(costNanos) : std::string(tr(STR_CLAUDE_COST_UNKNOWN));
  }
  if (exchanges.size() >= MAX_USER_TURNS) footer += std::string(" | ") + tr(STR_CLAUDE_FOLLOW_LIMIT);
  renderer.drawText(uiScaleSpec().smallFontId, body.x, body.y + body.height + 2, footer.c_str());
}

void AskClaudeActivity::render(RenderLock&&) {
  renderer.clearScreen();
  char counter[16] = {};
  const bool paged = state == State::Answer || (state == State::Working && stage == Stage::Answering);
  if (paged && pager.pageCount() > 1) snprintf(counter, sizeof(counter), "%d/%d", page + 1, pager.pageCount());
  GUI.drawHeader(renderer, UITheme::getInstance().getHeaderRect(renderer, !mappedInput.hasTouch(), false),
                 tr(STR_ASK_CLAUDE), counter[0] ? counter : nullptr);

  if (state == State::Choosing) {
    popup.processRender(renderer, mappedInput);
    return;
  }

  const Rect body = bodyRect();
  const int bodyFont = uiScaleSpec().bodyFontId;
  if (paged) {
    pager.draw(renderer, bodyFont, transcript, body.x, body.y, page);
    if (state == State::Answer) drawFooter(body);
  } else if (state == State::Working) {
    StrId label = StrId::STR_CLAUDE_CONNECTING;
    if (stage == Stage::Preparing) label = StrId::STR_CLAUDE_PREPARING;
    if (stage == Stage::Sending) label = StrId::STR_CLAUDE_SENDING;
    if (stage == Stage::Thinking) label = StrId::STR_CLAUDE_THINKING;
    std::string status = I18N.get(label);
    if (stageDetail[0]) status += std::string(" (") + stageDetail + ")";
    UITheme::drawCenteredWrappedText(renderer, body, bodyFont, status.c_str(), 3, true, EpdFontFamily::REGULAR,
                                     UITheme::TextVerticalAlignment::CENTER);
  } else if (state == State::Error) {
    std::string message = I18N.get(errorMessage);
    if (!errorDetail.empty()) message += "\n\n" + errorDetail;
    UITheme::drawCenteredWrappedText(renderer, body, bodyFont, message.c_str(), 12, true, EpdFontFamily::REGULAR,
                                     UITheme::TextVerticalAlignment::CENTER);
  }

  if (state == State::Answer || state == State::Error) {
    drawActionRow();
    if (!mappedInput.hasTouch()) {
      const bool answer = state == State::Answer;
      const Action confirm = answer ? Action::None : actionAt(0);
      const auto labels = mappedInput.mapLabels(
          answer ? tr(STR_CLAUDE_CLOSE) : tr(STR_BACK),
          answer ? tr(STR_CLAUDE_OPTIONS) : (confirm == Action::None ? "" : I18N.get(actionLabel(confirm))),
          answer && page > 0 ? "<" : "", answer && page + 1 < pager.pageCount() ? ">" : "");
      GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    }
  } else if (state == State::Working && !mappedInput.hasTouch()) {
    const auto labels = mappedInput.mapLabels(tr(STR_CANCEL), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }

  if (actionsPopupOpen && popup.processRender(renderer, mappedInput)) return;
  if (toastUntilMs) GUI.drawPopup(renderer, I18N.get(toast));
  renderer.displayBuffer(cleanRefresh ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);
  cleanRefresh = false;
}

void AskClaudeActivity::runAction(const Action action) {
  lastInputMs = millis();
  switch (action) {
    case Action::FollowUp:
      if (exchanges.size() >= MAX_USER_TURNS) {
        showToast(StrId::STR_CLAUDE_FOLLOW_LIMIT);
        return;
      }
      askOwnQuestion();
      return;
    case Action::Save:
      saveNotes();
      return;
    case Action::Close:
      closeToReader();
      return;
    case Action::Retry:
      startRequest(pendingLabel, pendingPrompt);
      requestUpdate();
      return;
    case Action::OpenWifi:
      connectWifi(false);
      return;
    case Action::Back:
      if (exchanges.empty()) {
        if (errorMessage == StrId::STR_CLAUDE_NO_KEY || errorMessage == StrId::STR_CLAUDE_NO_MODEL) {
          closeToReader();
        } else {
          showChoices();
        }
      } else {
        state = State::Answer;
        requestUpdate();
      }
      return;
    default:
      return;
  }
}

void AskClaudeActivity::saveNotes() {
  if (savedExchanges >= exchanges.size()) {
    showToast(StrId::STR_CLAUDE_SAVED);
    return;
  }
  const std::vector<forkclaude::NoteExchange> unsaved(exchanges.begin() + savedExchanges, exchanges.end());
  const bool ok =
      forkclaude::appendNotes(forkclaude::notesPath(title, author), position.chapterTitle, position.bookPercent,
                              savedExchanges == 0 ? selection : std::string(), unsaved);
  if (ok) savedExchanges = exchanges.size();
  showToast(ok ? StrId::STR_CLAUDE_SAVED : StrId::STR_CLAUDE_SAVE_FAILED);
}

void AskClaudeActivity::showToast(const StrId message) {
  {
    RenderLock lock;
    toast = message;
    toastUntilMs = millis() + TOAST_MS;
  }
  requestUpdate();
}

void AskClaudeActivity::closeToReader() {
  returnToBook = true;
  activityManager.goToReader(position.bookPath);
}

void AskClaudeActivity::turnWifiOffWhenIdle() {
  if (!wifiOn || millis() - lastInputMs < WIFI_IDLE_MS) return;
  LOG_INF("CLAUDE", "Wi-Fi off after 2 minutes idle");
  WiFi.disconnect(false);
  WiFi.mode(WIFI_OFF);
  wifiOn = false;
}

void AskClaudeActivity::loop() {
  if (state == State::Working) {
    runRequest();
    return;
  }
  if (toastUntilMs && static_cast<int32_t>(millis() - toastUntilMs) >= 0) {
    {
      RenderLock lock;
      toastUntilMs = 0;
    }
    requestUpdate();
  }
  using Button = MappedInputManager::Button;
  if (ignoreBackRelease) {
    // Back cancelled a request while held: wait for its release.
    if (mappedInput.isPressed(Button::Back)) return;
    ignoreBackRelease = false;
    if (mappedInput.wasReleased(Button::Back)) return;
  }
  if (state == State::Choosing || state == State::Answer || state == State::Error) turnWifiOffWhenIdle();

  if (state == State::Choosing) {
    popup.handleInput(mappedInput, [this] { requestUpdate(); });
    // onChoice() moves the state on; a popup closed without it is a cancel.
    // cppcheck-suppress knownConditionTrueFalse
    if (!popup.isActive() && state == State::Choosing) {
      if (exchanges.empty()) {
        closeToReader();
      } else {
        state = State::Answer;
        requestUpdate();
      }
    }
    return;
  }
  if (state != State::Answer && state != State::Error) return;

  if (actionsPopupOpen) {
    popup.handleInput(mappedInput, [this] { requestUpdate(); });
    if (!popup.isActive()) {
      actionsPopupOpen = false;
      requestUpdate();
    }
    return;
  }

  int x = 0;
  int y = 0;
  if (mappedInput.wasScreenTapped(x, y)) {
    lastInputMs = millis();
    const Rect row = actionRowRect();
    if (selectionGeometry::contains(row, x, y)) {
      const auto& metrics = UITheme::getInstance().getMetrics();
      const int index = selectionGeometry::actionAt(row, metrics.menuSpacing, x, y, actionCount());
      if (index >= 0) runAction(actionAt(index));
      return;
    }
    if (state == State::Answer && selectionGeometry::contains(bodyRect(), x, y)) {
      const Rect body = bodyRect();
      const int next = x < body.x + body.width / 2 ? page - 1 : page + 1;
      if (next >= 0 && next < pager.pageCount()) {
        page = next;
        requestUpdate();
      }
    }
    return;
  }
  // Act on release: a popup opened here confirms on release too.
  if (mappedInput.wasReleased(Button::Back)) {
    lastInputMs = millis();
    runAction(state == State::Error ? Action::Back : Action::Close);
    return;
  }
  if (mappedInput.wasReleased(Button::Confirm)) {
    lastInputMs = millis();
    if (state == State::Error) {
      runAction(actionAt(0));
      return;
    }
    const char* options[] = {tr(STR_CLAUDE_FOLLOW_UP), tr(STR_CLAUDE_SAVE), tr(STR_CLAUDE_CLOSE)};
    actionsPopupOpen = true;
    popup.show(tr(STR_ASK_CLAUDE), options, 3, 0, [this](const int index) {
      actionsPopupOpen = false;
      runAction(actionAt(index));
    });
    requestUpdate();
    return;
  }
  if (state != State::Answer) return;
  const bool previous = mappedInput.wasPressed(Button::Left) || mappedInput.wasPressed(Button::Up) ||
                        mappedInput.wasPressed(Button::PageBack);
  const bool next = mappedInput.wasPressed(Button::Right) || mappedInput.wasPressed(Button::Down) ||
                    mappedInput.wasPressed(Button::PageForward);
  if (previous && page > 0) {
    lastInputMs = millis();
    page--;
    requestUpdate();
  } else if (next && page + 1 < pager.pageCount()) {
    lastInputMs = millis();
    page++;
    requestUpdate();
  }
}

#endif
