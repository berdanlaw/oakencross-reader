#pragma once

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include <string>

#include "LockCore.h"
#include "activities/UiListActivity.h"
#include "components/OptionPopup.h"

// Start a lock (spec RL-1 to RL-3): books, release conditions, summary, then
// the one-time code screen. Success goes Home.
class LockSetupActivity final : public UiListActivity {
 public:
  // A non-empty path fills Book 1 ("Lock to this book").
  LockSetupActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string firstBook);
  ~LockSetupActivity() override;

  void onEnter() override;
  void render(RenderLock&&) override;

 private:
  static constexpr int ROWS = 5;

  int listCount() const override { return ROWS; }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  bool handleCustomInput() override;
  const char* headerTitle() const override;

  void refreshRows();
  void showMessage(const std::string& message);
  void chooseBook(int slot);
  void setBook(int slot, const std::string& path);
  void chooseTimer();
  void askForClock();
  void confirmStart();
  void showSummary();
  void showCode();
  void activate();

  std::string firstBook;
  forklock::LockRecord draft;  // slots may have a gap until activate()
  forklock::LockSlot pending;  // a chosen book being checked
  uint32_t timerHours = 0;     // 0 = no timer
  char code[forklock::CODE_DIGITS + 1] = {};

  OptionPopup popup;
  std::string values[ROWS];
  std::string subtitles[ROWS];
  freeink::ui::ListItem items[ROWS]{};
};

#endif
