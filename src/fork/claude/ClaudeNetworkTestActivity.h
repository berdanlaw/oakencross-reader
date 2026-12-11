#pragma once

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include "activities/Activity.h"
#include "components/OptionPopup.h"

// Settings > Connectivity > Claude Connection Test: asks before spending, brings
// up Wi-Fi, runs forkclaude::runNetworkTest() and lists its summary lines.
class ClaudeNetworkTestActivity final : public Activity {
 public:
  explicit ClaudeNetworkTestActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("ClaudeNetworkTest", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  // Full CPU speed while the test blocks; normal power saving on other screens.
  bool skipLoopDelay() override { return state == State::Running; }
  void render(RenderLock&&) override;

 private:
  enum class State { NoKey, Confirm, WaitingForWifi, Running, Done };
  static constexpr int MAX_LINES = 40;
  static constexpr int LINE_CAP = 96;

  State state = State::Confirm;
  bool shouldTearDownWifiOnExit = false;
  OptionPopup confirmPopup;
  // Screen-width lines from the test; the oldest scroll off when full.
  char lines[MAX_LINES][LINE_CAP] = {};
  int lineCount = 0;

  void onConfirmed();
  void onWifiResult(bool connected);
  void runTest();
  static void onReport(void* context, const char* line, bool summary);
  void addWrappedLine(const char* text);
  void pushLine(const char* text, size_t length);
};

#endif
