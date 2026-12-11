#pragma once

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <string>

#include "ClaudeTextPager.h"
#include "activities/Activity.h"
#include "components/UITheme.h"

// Read-only viewer for this book's Claude notes file (spec AC-41). Opens on
// the newest notes, at the end of the file.
class ClaudeNotesActivity final : public Activity {
 public:
  ClaudeNotesActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string path)
      : Activity("ClaudeNotes", renderer, mappedInput), path(std::move(path)) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  Rect bodyRect() const;

  std::string path;
  std::string text;
  forkclaude::TextPager pager;
  int page = 0;
  bool missing = false;
};

#endif
