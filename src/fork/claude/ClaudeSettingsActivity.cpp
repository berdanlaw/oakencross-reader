#include "ClaudeSettingsActivity.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <WiFi.h>

#include <memory>

#include "ClaudeClient.h"
#include "ClaudeKeyStore.h"
#include "ClaudeRequest.h"
#include "ClaudeStream.h"
#include "MappedInputManager.h"
#include "SilentRestart.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UIScale.h"
#include "components/UITheme.h"

namespace fui = freeink::ui;

namespace {

constexpr int IDX_ENABLED = 0;
constexpr int IDX_MODEL = 1;
constexpr int IDX_CUSTOM = 2;
constexpr int IDX_EFFORT = 3;
constexpr int IDX_CACHE = 4;
constexpr int IDX_COST = 5;
constexpr int IDX_MONTH = 6;
constexpr int IDX_KEY = 7;
constexpr int IDX_TEST = 8;

constexpr StrId ROW_NAMES[ClaudeSettingsActivity::ROWS] = {
    StrId::STR_CLAUDE_SHOW_IN_READER, StrId::STR_CLAUDE_MODEL,   StrId::STR_CLAUDE_CUSTOM_MODEL,
    StrId::STR_CLAUDE_EFFORT,         StrId::STR_CLAUDE_CACHE,   StrId::STR_CLAUDE_SHOW_COST,
    StrId::STR_CLAUDE_MONTH,          StrId::STR_CLAUDE_API_KEY, StrId::STR_CLAUDE_TEST_CONNECTION};

constexpr StrId EFFORT_NAMES[] = {StrId::STR_CLAUDE_EFFORT_LOW, StrId::STR_CLAUDE_EFFORT_MEDIUM,
                                  StrId::STR_CLAUDE_EFFORT_HIGH};
constexpr StrId CACHE_NAMES[] = {StrId::STR_CLAUDE_CACHE_5MIN, StrId::STR_CLAUDE_CACHE_1HOUR};

std::string modelName(const forkclaude::ModelChoice choice) {
  const char* name = forkclaude::choiceName(choice);
  return name ? name : tr(STR_CUSTOM);
}

int choiceIndex(const forkclaude::ModelChoice choice) {
  for (size_t i = 0; i < forkclaude::MODEL_CHOICE_COUNT; i++) {
    if (forkclaude::MODEL_CHOICES[i] == choice) return static_cast<int>(i);
  }
  return 0;
}

}  // namespace

ClaudeSettingsActivity::ClaudeSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : UiListActivity("ClaudeSettings", renderer, mappedInput) {
  for (int i = 0; i < ROWS; i++) {
    rowItems[i].label = I18N.get(ROW_NAMES[i]);
    rowItems[i].actionValue = static_cast<int16_t>(i);
  }
}

void ClaudeSettingsActivity::onEnter() {
  settings = forkclaude::loadSettings();
  UiListActivity::onEnter();
}

void ClaudeSettingsActivity::onExit() {
  Activity::onExit();
  // Same teardown as the other network screens: a restart releases the Wi-Fi driver's heap.
  if (wifiUsed && WiFi.getMode() != WIFI_MODE_NULL) {
    WiFi.disconnect(false);
    delay(30);
    silentRestart();
  }
}

const char* ClaudeSettingsActivity::headerTitle() const { return tr(STR_ASK_CLAUDE); }

bool ClaudeSettingsActivity::handleCustomInput() {
  return popup.handleInput(mappedInput, [this] { requestUpdate(); });
}

void ClaudeSettingsActivity::save() {
  if (!forkclaude::saveSettings(settings)) showMessage(tr(STR_CLAUDE_SAVE_FAILED));
  requestUpdate();
}

void ClaudeSettingsActivity::showMessage(const std::string& message) {
  const char* options[] = {tr(STR_CLAUDE_CLOSE)};
  popup.showMessage(tr(STR_ASK_CLAUDE), message.c_str(), options, 1, 0, [](int) {});
  requestUpdate();
}

void ClaudeSettingsActivity::activateIndex(const int index) {
  if (popup.isActive()) return;
  app.clearTapFlash();
  switch (index) {
    case IDX_ENABLED:
      settings.enabled = !settings.enabled;
      save();
      break;
    case IDX_MODEL: {
      std::vector<std::string> names;
      for (size_t i = 0; i < forkclaude::MODEL_CHOICE_COUNT; i++) {
        names.push_back(modelName(forkclaude::MODEL_CHOICES[i]));
      }
      popup.show(StrId::STR_CLAUDE_MODEL, std::move(names), choiceIndex(settings.model), [this](const int selected) {
        settings.model = forkclaude::MODEL_CHOICES[selected];
        save();
        if (settings.model == forkclaude::ModelChoice::Custom && !settings.modelId()) {
          activateIndex(IDX_CUSTOM);
        }
      });
      requestUpdate();
      break;
    }
    case IDX_CUSTOM:
      startActivityForResult(std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_CLAUDE_CUSTOM_MODEL),
                                                                     settings.customModel,
                                                                     forkclaude::CUSTOM_MODEL_CAP - 1, InputType::Text),
                             [this](const ActivityResult& result) {
                               if (result.isCancelled) return;
                               const std::string& text = std::get<KeyboardResult>(result.data).text;
                               if (!text.empty() && !forkclaude::isValidModelId(text.c_str())) {
                                 showMessage(tr(STR_CLAUDE_BAD_MODEL_ID));
                                 return;
                               }
                               snprintf(settings.customModel, sizeof(settings.customModel), "%s", text.c_str());
                               if (!text.empty()) settings.model = forkclaude::ModelChoice::Custom;
                               save();
                             });
      break;
    case IDX_EFFORT:
      popup.show(StrId::STR_CLAUDE_EFFORT, EFFORT_NAMES, 3, static_cast<int>(settings.effort),
                 [this](const int selected) {
                   settings.effort = static_cast<forkclaude::Effort>(selected);
                   save();
                 });
      requestUpdate();
      break;
    case IDX_CACHE:
      settings.cacheOneHour = !settings.cacheOneHour;
      save();
      break;
    case IDX_COST:
      settings.showCost = !settings.showCost;
      save();
      break;
    case IDX_KEY:
      showMessage(tr(STR_CLAUDE_NO_KEY_HINT));
      break;
    case IDX_TEST:
      startTest();
      break;
    default:
      break;
  }
}

void ClaudeSettingsActivity::startTest() {
  char suffix[5];
  if (!forkclaude::apiKeySuffix(suffix)) {
    showMessage(std::string(tr(STR_CLAUDE_NO_KEY)) + " " + tr(STR_CLAUDE_NO_KEY_HINT));
    return;
  }
  if (!settings.modelId()) {
    showMessage(tr(STR_CLAUDE_NO_MODEL));
    return;
  }
  if (WiFi.status() == WL_CONNECTED) {
    testPending = true;
    return;
  }
  wifiUsed = true;
  startActivityForResult(std::make_unique<WifiSelectionActivity>(renderer, mappedInput),
                         [this](const ActivityResult& result) {
                           if (!result.isCancelled && WiFi.status() == WL_CONNECTED) {
                             testPending = true;
                           } else {
                             showMessage(tr(STR_CLAUDE_NO_WIFI));
                           }
                         });
}

// A tiny request with no book text (spec AC-35).
void ClaudeSettingsActivity::runTest() {
  testPending = false;
  {
    RenderLock lock;
    testing = true;
  }
  requestUpdateAndWait();

  // Same request shape as a real question, minus the book text.
  const char* model = settings.modelId();
  forkclaude::RequestOptions options;
  options.model = model;
  options.effort = "low";
  options.fallbacks = forkclaude::modelHasFallback(model);
  options.cacheOneHour = settings.cacheOneHour;
  options.maxTokens = 1024;
  static constexpr char SYSTEM[] = "You are answering a connection test from an e-reader.";
  static constexpr char QUESTION[] = "Reply with the single word: ready";
  forkclaude::TextBuffer body;
  forkclaude::RequestWriter writer(body);
  const bool built = writer.begin(options, SYSTEM, sizeof(SYSTEM) - 1) && writer.openBlock() &&
                     writer.blockText(QUESTION, sizeof(QUESTION) - 1) && writer.closeBlock(false) &&
                     writer.endFirstMessage() && writer.finishForSend();
  forkclaude::StreamParser parser;
  forkclaude::ClaudeClient client;
  const auto cancel = [](void* context) {
    auto* self = static_cast<ClaudeSettingsActivity*>(context);
    self->mappedInput.update(true);
    // Release, so the same key does not also close the result popup.
    if (self->mappedInput.wasReleased(MappedInputManager::Button::Back)) self->testCancelled = true;
    return self->testCancelled;
  };
  testCancelled = false;
  forkclaude::SendResult result;
  if (!built) {
    result.outcome = forkclaude::SendOutcome::OutOfMemory;
  } else if (!forkclaude::ClaudeClient::waitForClock(20000, cancel, this)) {
    result.outcome = testCancelled ? forkclaude::SendOutcome::Cancelled : forkclaude::SendOutcome::ClockNotSet;
  } else {
    result = client.send(body.data(), body.size(), options.fallbacks, parser, cancel, nullptr, this);
  }

  std::string message;
  if (result.outcome == forkclaude::SendOutcome::Ok && parser.stopReason() != "refusal") {
    const char* name = forkclaude::modelShortName(parser.model().c_str());
    message = std::string(tr(STR_CLAUDE_TEST_OK)) + " (" + (name ? name : parser.model()) + ")";
    uint64_t nanos = 0;
    if (forkclaude::estimateCostNanos(parser.model().c_str(), parser.usage(), false, nanos)) {
      forkclaude::addMonthCost(nanos);
    }
  } else if (result.outcome == forkclaude::SendOutcome::Ok) {
    message = tr(STR_CLAUDE_REFUSED);
  } else if (result.outcome == forkclaude::SendOutcome::Cancelled) {
    message = tr(STR_CLAUDE_TEST_STOPPED);
  } else {
    message = I18N.get(forkclaude::outcomeMessage(result.outcome));
    if (!result.message.empty()) message += "\n\n" + result.message;
  }
  LOG_INF("CLAUDE", "Test connection: %s", message.c_str());
  {
    RenderLock lock;
    testing = false;
  }
  showMessage(message);
}

void ClaudeSettingsActivity::loop() {
  if (testPending) {
    runTest();
    return;
  }
  UiListActivity::loop();
}

void ClaudeSettingsActivity::buildScreen(UiScreen& screen) {
  for (int i = 0; i < ROWS; i++) {
    std::string& value = rowValues[i];
    value.clear();
    switch (i) {
      case IDX_MODEL:
        value = modelName(settings.model);
        break;
      case IDX_CUSTOM:
        value = settings.customModel[0] ? settings.customModel : tr(STR_NOT_SET);
        break;
      case IDX_EFFORT:
        value = I18N.get(EFFORT_NAMES[static_cast<int>(settings.effort)]);
        break;
      case IDX_CACHE:
        value = I18N.get(CACHE_NAMES[settings.cacheOneHour ? 1 : 0]);
        break;
      case IDX_MONTH:
        value = forkclaude::costLabel(forkclaude::monthCostNanos());
        break;
      case IDX_KEY: {
        char suffix[5];
        value =
            forkclaude::apiKeySuffix(suffix) ? std::string(tr(STR_CLAUDE_KEY_ENDS_IN)) + " " + suffix : tr(STR_NOT_SET);
        break;
      }
      default:
        break;
    }
    rowItems[i].value = value.empty() ? nullptr : value.c_str();
  }
  GUI.setCheckboxRow(rowItems[IDX_ENABLED], settings.enabled);
  GUI.setCheckboxRow(rowItems[IDX_COST], settings.showCost);

  fui::ListProps props;
  props.items = rowItems;
  props.count = static_cast<uint16_t>(ROWS);
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;
  props.valueInset = 8;
  props.labelText = screen.theme().smallText;
  props.labelText.maxLines = 2;
  syncListViewport(screen, props);
  screen.list(props);
}

void ClaudeSettingsActivity::render(RenderLock&& lock) {
  if (testing) {
    renderer.clearScreen();
    GUI.drawHeader(renderer, UITheme::getInstance().getHeaderRect(renderer, !mappedInput.hasTouch(), false),
                   tr(STR_ASK_CLAUDE));
    UITheme::drawCenteredWrappedText(renderer, UITheme::getInstance().getScreenSafeArea(renderer),
                                     uiScaleSpec().bodyFontId, tr(STR_CLAUDE_TESTING), 3);
    renderer.displayBuffer();
    return;
  }
  if (popup.processRender(renderer, mappedInput)) return;
  UiListActivity::render(std::move(lock));
}

#endif
