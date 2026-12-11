#pragma once

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <string>

#include "ClaudeSettings.h"
#include "activities/UiListActivity.h"
#include "components/OptionPopup.h"

// Settings > Connectivity > Ask Claude (spec AC-35, AC-43).
class ClaudeSettingsActivity final : public UiListActivity {
 public:
  ClaudeSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);

  static constexpr int ROWS = 9;

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool skipLoopDelay() override { return testPending; }

 private:
  int listCount() const override { return ROWS; }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  bool handleCustomInput() override;
  const char* headerTitle() const override;

  void save();
  void startTest();
  void runTest();
  void showMessage(const std::string& message);

  forkclaude::ClaudeSettings settings;
  OptionPopup popup;
  bool testPending = false;
  bool testing = false;
  bool testCancelled = false;
  bool wifiUsed = false;

  std::string rowValues[ROWS];
  freeink::ui::ListItem rowItems[ROWS]{};
};

#endif
