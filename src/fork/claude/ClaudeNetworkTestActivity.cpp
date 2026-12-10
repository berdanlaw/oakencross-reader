#include "ClaudeNetworkTestActivity.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <WiFi.h>

#include <cstring>
#include <string>

#include "ClaudeKeyStore.h"
#include "ClaudeNetworkTest.h"
#include "MappedInputManager.h"
#include "SilentRestart.h"
#include "activities/network/WifiSelectionActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"

void ClaudeNetworkTestActivity::onEnter() {
  Activity::onEnter();
  lineCount = 0;
  char suffix[5];
  if (!forkclaude::apiKeySuffix(suffix)) {
    state = State::NoKey;
    addWrappedLine(tr(STR_CLAUDE_NO_KEY));
    addWrappedLine(tr(STR_CLAUDE_NO_KEY_HINT));
    requestUpdate();
    return;
  }
  state = State::Confirm;
  const std::string message =
      std::string(tr(STR_CLAUDE_TEST_INTRO)) + " " + tr(STR_CLAUDE_TEST_COST) + " " + tr(STR_CLAUDE_TEST_TIME);
  const char* options[] = {tr(STR_CANCEL), tr(STR_CONFIRM)};
  confirmPopup.showMessage(tr(STR_CLAUDE_TEST), message.c_str(), options, 2, 0, [this](const int index) {
    if (index == 1) onConfirmed();
  });
  requestUpdate();
}

void ClaudeNetworkTestActivity::onExit() {
  Activity::onExit();
  // Same teardown as ClockSyncActivity: a restart releases the Wi-Fi driver's heap.
  if (shouldTearDownWifiOnExit && WiFi.getMode() != WIFI_MODE_NULL) {
    WiFi.disconnect(false);
    delay(30);
    silentRestart();
  }
}

void ClaudeNetworkTestActivity::onConfirmed() {
  if (WiFi.status() == WL_CONNECTED) {
    state = State::Running;
    requestUpdate();
    return;
  }
  state = State::WaitingForWifi;
  shouldTearDownWifiOnExit = true;
  startActivityForResult(std::make_unique<WifiSelectionActivity>(renderer, mappedInput),
                         [this](const ActivityResult& result) { onWifiResult(!result.isCancelled); });
}

void ClaudeNetworkTestActivity::onWifiResult(const bool connected) {
  if (!connected || WiFi.status() != WL_CONNECTED) {
    LOG_INF("CLAUDE", "Network test cancelled: no Wi-Fi");
    finish();
    return;
  }
  state = State::Running;
}

void ClaudeNetworkTestActivity::runTest() {
  // Paint the "Testing" screen before blocking on the network.
  requestUpdateAndWait();
  forkclaude::runNetworkTest(&ClaudeNetworkTestActivity::onReport, this);
  {
    RenderLock lock;
    state = State::Done;
  }
  requestUpdate();
}

void ClaudeNetworkTestActivity::onReport(void* context, const char* line, const bool summary) {
  if (!summary) return;
  auto* self = static_cast<ClaudeNetworkTestActivity*>(context);
  self->addWrappedLine(line);
  // A plain requestUpdate() would wait for loop() to return, which is after
  // the whole test. Reports come between timed steps, so this wait is untimed.
  self->requestUpdateAndWait();
}

void ClaudeNetworkTestActivity::pushLine(const char* text, const size_t length) {
  if (lineCount == MAX_LINES) {
    memmove(lines[0], lines[1], sizeof(lines[0]) * (MAX_LINES - 1));
    lineCount--;
  }
  const size_t n = length < LINE_CAP - 1 ? length : LINE_CAP - 1;
  memcpy(lines[lineCount], text, n);
  lines[lineCount][n] = '\0';
  lineCount++;
}

// Wraps at spaces to the screen width. Runs under the render lock because it
// measures text with the shared renderer.
void ClaudeNetworkTestActivity::addWrappedLine(const char* text) {
  RenderLock lock;
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int maxWidth = renderer.getScreenWidth() - 2 * metrics.contentSidePadding;
  char piece[LINE_CAP];
  while (*text) {
    const size_t length = strlen(text);
    const size_t limit = length < LINE_CAP - 1 ? length : LINE_CAP - 1;
    size_t fit = 0;
    for (size_t i = 1; i <= limit; i++) {
      if (i < length && text[i] != ' ') continue;
      memcpy(piece, text, i);
      piece[i] = '\0';
      if (renderer.getTextWidth(UI_10_FONT_ID, piece) > maxWidth) break;
      fit = i;
    }
    if (fit == 0) {
      // One word wider than the screen: cut it, keeping UTF-8 sequences whole.
      fit = limit;
      while (fit > 1 && (static_cast<unsigned char>(text[fit]) & 0xC0) == 0x80) fit--;
    }
    pushLine(text, fit);
    text += fit;
    while (*text == ' ') text++;
  }
}

void ClaudeNetworkTestActivity::loop() {
  if (state == State::Confirm) {
    confirmPopup.handleInput(mappedInput, [this] { requestUpdate(); });
    // onConfirmed() moves the state on; a popup closed without it is a cancel.
    // cppcheck-suppress knownConditionTrueFalse
    if (!confirmPopup.isActive() && state == State::Confirm) finish();
    return;
  }
  if (state == State::WaitingForWifi) return;
  if (state == State::Running) {
    runTest();
    return;
  }
  int x = 0;
  int y = 0;
  if (mappedInput.wasPressed(MappedInputManager::Button::Back) || mappedInput.wasScreenTapped(x, y)) {
    finish();
  }
}

void ClaudeNetworkTestActivity::render(RenderLock&&) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();

  renderer.clearScreen();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_CLAUDE_TEST));

  if (state == State::Confirm) {
    confirmPopup.processRender(renderer, mappedInput);
    return;
  }

  const int top = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int lineHeight = renderer.getLineHeight(UI_10_FONT_ID);
  const int bottom = pageHeight - 2 * lineHeight - metrics.verticalSpacing;
  if (state == State::Running && lineCount == 0) {
    renderer.drawText(UI_10_FONT_ID, metrics.contentSidePadding, top, tr(STR_CLAUDE_TEST_RUNNING));
  }
  const int fit = lineHeight > 0 ? (bottom - top) / lineHeight : 0;
  const int first = lineCount > fit ? lineCount - fit : 0;
  for (int i = first; i < lineCount; i++) {
    renderer.drawText(UI_10_FONT_ID, metrics.contentSidePadding, top + (i - first) * lineHeight, lines[i]);
  }

  if (state != State::Running) {
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }
  renderer.displayBuffer();
}

#endif
