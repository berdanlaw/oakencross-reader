#pragma once

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include <string>
#include <vector>

#include "activities/UiListActivity.h"
#include "components/OptionPopup.h"

// The Reading Lock screen, from Settings (Library section) and Home (spec
// RL-1, RL-11, RL-22, RL-26, RL-30, RL-33): status, the locked books, extend,
// unlock, and the emergency unlock delay. Without a lock it offers Start a
// lock.
class ReadingLockActivity final : public UiListActivity {
 public:
  // A non-empty replaceDocId opens the Replace picker for that finished book
  // straight away (the end-of-book screen's "Replace this book").
  ReadingLockActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string replaceDocId = {});

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  enum class RowKind : uint8_t {
    Book,
    Status,
    Extend,
    Unlock,
    CancelEmergency,
    Start,
    EmergencyDelay,
  };
  struct Row {
    RowKind kind;
    int slot;
  };
  static constexpr size_t MAX_ROWS = 8;

  int listCount() const override { return static_cast<int>(rows.size()); }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  bool handleCustomInput() override;
  const char* headerTitle() const override;

  void rebuildRows();
  void showMessage(const std::string& message);
  void openBook(int slot);
  void pickReplacement(int slot);
  void enterCode();
  void chooseExtension();
  void chooseDelay();

  std::string replaceDocId;
  int replaceOnStart = -1;
  OptionPopup popup;
  std::vector<Row> rows;
  std::string labels[MAX_ROWS];
  std::string values[MAX_ROWS];
  std::string subtitles[MAX_ROWS];
  freeink::ui::ListItem items[MAX_ROWS]{};
};

#endif
