#include "HoldConfirmActivity.h"

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalGPIO.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <mbedtls/platform_util.h>

#include <algorithm>
#include <memory>

#include "MappedInputManager.h"
#include "activities/reader/QrDisplayActivity.h"
#include "components/UIScale.h"
#include "components/UITheme.h"
#include "fontIds.h"

namespace {

#ifndef OMIT_FONTS
constexpr int BIG_FONT_ID = NOTOSANS_18_FONT_ID;
#else
constexpr int BIG_FONT_ID = UI_12_FONT_ID;
#endif
constexpr int BUTTON_FONT_ID = UI_12_FONT_ID;

void drawButton(const GfxRenderer& renderer, const Rect& rect, const char* label, const int step, const int steps) {
  renderer.drawRoundedRect(rect.x, rect.y, rect.width, rect.height, 2, 8, true);
  const int textWidth = renderer.getTextWidth(BUTTON_FONT_ID, label, EpdFontFamily::BOLD);
  const int lineHeight = renderer.getLineHeight(BUTTON_FONT_ID);
  renderer.drawText(BUTTON_FONT_ID, rect.x + (rect.width - textWidth) / 2, rect.y + (rect.height - lineHeight) / 2,
                    label, true, EpdFontFamily::BOLD);
  if (step > 0) {
    constexpr int INSET = 6;
    constexpr int BAR = 8;
    renderer.fillRect(rect.x + INSET, rect.y + rect.height - INSET - BAR, (rect.width - 2 * INSET) * step / steps, BAR,
                      true);
  }
}

}  // namespace

HoldConfirmActivity::HoldConfirmActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, Content content,
                                         Done done)
    : Activity("HoldConfirm", renderer, mappedInput), content(std::move(content)), done(std::move(done)) {}

HoldConfirmActivity::~HoldConfirmActivity() {
  if (!content.secret) return;
  mbedtls_platform_zeroize(content.bigText.data(), content.bigText.size());
  mbedtls_platform_zeroize(content.qrPayload.data(), content.qrPayload.size());
}

void HoldConfirmActivity::onEnter() {
  Activity::onEnter();
  layout();
  int x = 0;
  int y = 0;
  confirmArmed = !mappedInput.isPressed(MappedInputManager::Button::Confirm);
  touchArmed = !mappedInput.isScreenTouchHeld(x, y);
  requestUpdate(true);
}

// Geometry is fixed while the screen is up, so it is computed once here and
// read by both the input loop and the render task.
void HoldConfirmActivity::layout() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const int buttonHeight = renderer.getLineHeight(BUTTON_FONT_ID) * 3;
  const int width = safe.width * 4 / 5;
  const int x = safe.x + (safe.width - width) / 2;
  const int gap = metrics.verticalSpacing * 2;
  int bottom = safe.y + safe.height - gap;
  if (!content.qrPayload.empty()) {
    qrRect = Rect{x, bottom - buttonHeight, width, buttonHeight};
    bottom -= buttonHeight + gap;
  }
  actionRect = Rect{x, bottom - buttonHeight, width, buttonHeight};
}

bool HoldConfirmActivity::inside(const Rect& rect, const int x, const int y) const {
  return x >= rect.x && x < rect.x + rect.width && y >= rect.y && y < rect.y + rect.height;
}

void HoldConfirmActivity::complete(const bool confirmed) {
  finished = true;
  if (done) {
    done(confirmed);
    return;
  }
  ActivityResult result;
  result.isCancelled = !confirmed;
  setResult(std::move(result));
  finish();
}

void HoldConfirmActivity::loop() {
  if (finished) return;
  const bool confirmDown = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  int touchX = 0;
  int touchY = 0;
  const bool touchDown = mappedInput.isScreenTouchHeld(touchX, touchY);
  // A release or tap counts only for a press that began on this screen.
  const bool confirmWasArmed = confirmArmed;
  const bool touchWasArmed = touchArmed;
  if (!confirmDown) confirmArmed = true;
  if (!touchDown) touchArmed = true;

  if (content.cancellable && mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    complete(false);
    return;
  }

  int tapX = 0;
  int tapY = 0;
  const bool tapped = mappedInput.wasScreenTapped(tapX, tapY) && touchWasArmed;
  if (tapped && !content.qrPayload.empty() && inside(qrRect, tapX, tapY)) {
    auto qr = makeUniqueNoThrow<QrDisplayActivity>(renderer, mappedInput, content.qrPayload);
    if (!qr) {
      LOG_ERR("LOCK", "OOM: QR screen");
      return;
    }
    startActivityForResult(std::move(qr), [this](const ActivityResult&) {
      confirmArmed = false;
      touchArmed = false;
      requestUpdate();
    });
    return;
  }

  switch (content.action) {
    case Action::Ok:
      if ((tapped && inside(actionRect, tapX, tapY)) ||
          (confirmWasArmed && mappedInput.wasReleased(MappedInputManager::Button::Confirm))) {
        complete(true);
      }
      return;
    case Action::Hold:
      break;
  }

  const bool holdingButton = confirmArmed && confirmDown;
  const bool holdingTouch = touchArmed && touchDown && inside(actionRect, touchX, touchY);
  if (!holdingButton && !holdingTouch) {
    if (holdStart != 0) {
      holdStart = 0;
      shownStep = 0;
      requestUpdate();
    }
    return;
  }
  const unsigned long now = millis();
  if (holdStart == 0) holdStart = now;
  // The release that follows must not reach the next screen: wasLongPressed
  // consumes the button's, and a touch contact is suppressed until it ends
  // (a released hold otherwise still counts as a tap).
  if (holdingButton && mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, HOLD_MS)) {
    complete(true);
    return;
  }
  if (holdingTouch && now - holdStart >= HOLD_MS) {
    gpio.suppressTouchContact();  // as MappedInputManager::wasScreenLongPress does
    complete(true);
    return;
  }
  const int step = std::min(STEPS, static_cast<int>((now - holdStart) * STEPS / HOLD_MS));
  if (step != shownStep) {
    shownStep = step;
    requestUpdate();
  }
}

void HoldConfirmActivity::render(RenderLock&&) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  renderer.clearScreen();
  const Rect header = UITheme::getInstance().getHeaderRect(renderer, true, false);
  GUI.drawHeader(renderer, header, content.title.c_str(), nullptr, content.cancellable);

  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const int gap = metrics.verticalSpacing * 2;
  const int pad = metrics.contentSidePadding;
  const int top = header.y + header.height + gap;
  int bodyBottom = actionRect.y - gap;
  if (!content.bigText.empty()) {
    const int bigY = bodyBottom - renderer.getLineHeight(BIG_FONT_ID) - gap;
    UITheme::drawCenteredText(renderer, safe, BIG_FONT_ID, bigY, content.bigText.c_str(), true, EpdFontFamily::BOLD);
    bodyBottom = bigY - gap;
  }
  if (!content.body.empty() && bodyBottom > top) {
    UITheme::drawCenteredWrappedText(renderer, Rect{safe.x + pad, top, safe.width - 2 * pad, bodyBottom - top},
                                     uiScaleSpec().bodyFontId, content.body.c_str(), 14, true, EpdFontFamily::REGULAR,
                                     UITheme::TextVerticalAlignment::TOP);
  }

  drawButton(renderer, actionRect, content.button.c_str(), content.action == Action::Hold ? shownStep.load() : 0,
             STEPS);
  if (!content.qrPayload.empty()) drawButton(renderer, qrRect, tr(STR_LOCK_SHOW_QR), 0, STEPS);

  const auto labels =
      mappedInput.mapLabels(content.cancellable ? tr(STR_CANCEL) : "",
                            content.action == Action::Hold ? tr(STR_LOCK_HOLD) : tr(STR_OK_BUTTON), "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}

#endif
