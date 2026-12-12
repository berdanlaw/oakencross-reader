#pragma once

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

#include "activities/Activity.h"
#include "components/themes/BaseTheme.h"

// A message with one action button. A Hold action fires only after a
// 2-second hold on Confirm or on the button (spec MF-1, RL-2, RL-25); an Ok
// action fires on a tap or Confirm. Back cancels when cancellable.
//
// Pushed screens return the outcome as an ActivityResult (isCancelled). A
// screen that replaced another passes `done` instead and leaves for itself.
class HoldConfirmActivity final : public Activity {
 public:
  enum class Action : uint8_t { Ok, Hold };
  struct Content {
    std::string title;
    std::string body;
    std::string bigText;    // e.g. the unlock code, in large type
    std::string button;     // action button label
    std::string qrPayload;  // non-empty: adds a "Show QR code" button
    Action action = Action::Hold;
    bool cancellable = true;
    bool secret = false;  // bigText and qrPayload are wiped when the screen closes
  };
  using Done = std::function<void(bool confirmed)>;

  static constexpr unsigned long HOLD_MS = 2000;

  HoldConfirmActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, Content content, Done done = nullptr);
  ~HoldConfirmActivity() override;

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  static constexpr int STEPS = 4;

  void complete(bool confirmed);
  void layout();
  bool inside(const Rect& rect, int x, int y) const;

  Content content;
  Done done;
  Rect actionRect;
  Rect qrRect;
  // A press or touch already down when the screen opened must not count.
  bool confirmArmed = false;
  bool touchArmed = false;
  unsigned long holdStart = 0;
  std::atomic<int> shownStep{0};  // read by the render task
  bool finished = false;
};

#endif
