#include "ClaudeNotesActivity.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <GfxRenderer.h>
#include <I18n.h>

#include <algorithm>

#include "ClaudeNotes.h"
#include "MappedInputManager.h"
#include "clippings/SelectionGeometry.h"
#include "components/UIScale.h"

namespace {
// Older notes stay in the file; the viewer shows the newest part.
constexpr size_t VIEW_BYTES = 48 * 1024;
}  // namespace

Rect ClaudeNotesActivity::bodyRect() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, !mappedInput.hasTouch(), false);
  const Rect header = UITheme::getInstance().getHeaderRect(renderer, !mappedInput.hasTouch(), false);
  const int top = header.y + header.height + metrics.verticalSpacing;
  return Rect{safe.x + metrics.contentSidePadding, top, safe.width - 2 * metrics.contentSidePadding,
              std::max(1, safe.y + safe.height - top - metrics.verticalSpacing)};
}

void ClaudeNotesActivity::onEnter() {
  Activity::onEnter();
  missing = !forkclaude::readNotesTail(path, VIEW_BYTES, text) || text.empty();
  {
    RenderLock lock;
    const Rect body = bodyRect();
    pager.wrap(renderer, uiScaleSpec().bodyFontId, text, body.width, body.height);
    page = pager.pageCount() - 1;
  }
  requestUpdate();
}

void ClaudeNotesActivity::loop() {
  using Button = MappedInputManager::Button;
  if (mappedInput.wasPressed(Button::Back)) {
    finish();
    return;
  }
  int x = 0;
  int y = 0;
  int next = page;
  if (mappedInput.wasScreenTapped(x, y)) {
    const Rect body = bodyRect();
    if (selectionGeometry::contains(body, x, y)) next = x < body.x + body.width / 2 ? page - 1 : page + 1;
  } else if (mappedInput.wasPressed(Button::Left) || mappedInput.wasPressed(Button::Up) ||
             mappedInput.wasPressed(Button::PageBack)) {
    next = page - 1;
  } else if (mappedInput.wasPressed(Button::Right) || mappedInput.wasPressed(Button::Down) ||
             mappedInput.wasPressed(Button::PageForward)) {
    next = page + 1;
  }
  if (next != page && next >= 0 && next < pager.pageCount()) {
    page = next;
    requestUpdate();
  }
}

void ClaudeNotesActivity::render(RenderLock&&) {
  renderer.clearScreen();
  char counter[16] = {};
  if (pager.pageCount() > 1) snprintf(counter, sizeof(counter), "%d/%d", page + 1, pager.pageCount());
  GUI.drawHeader(renderer, UITheme::getInstance().getHeaderRect(renderer, !mappedInput.hasTouch(), false),
                 tr(STR_CLAUDE_NOTES), counter[0] ? counter : nullptr);
  const Rect body = bodyRect();
  if (missing) {
    UITheme::drawCenteredWrappedText(renderer, body, uiScaleSpec().bodyFontId, tr(STR_CLAUDE_NO_NOTES), 4);
  } else {
    pager.draw(renderer, uiScaleSpec().bodyFontId, text, body.x, body.y, page);
  }
  const auto labels =
      mappedInput.mapLabels(tr(STR_BACK), "", page > 0 ? "<" : "", page + 1 < pager.pageCount() ? ">" : "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}

#endif
