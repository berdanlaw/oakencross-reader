#include "LockSetupActivity.h"

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <TrustedTime.h>
#include <mbedtls/platform_util.h>

#include <cstring>
#include <memory>
#include <vector>

#include "HoldConfirmActivity.h"
#include "LockCode.h"
#include "LockText.h"
#include "MappedInputManager.h"
#include "ReadingLock.h"
#include "activities/ActivityManager.h"
#include "activities/library/LibraryListActivity.h"
#include "activities/settings/ClockSyncActivity.h"
#include "activities/util/ConfirmationActivity.h"
#include "activities/util/IntervalSelectionActivity.h"
#include "components/UITheme.h"

namespace fui = freeink::ui;

namespace {

constexpr int IDX_BOOK_1 = 0;
constexpr int IDX_BOOK_2 = 1;
constexpr int IDX_TIMER = 2;
constexpr int IDX_UNTIL_FINISHED = 3;
constexpr int IDX_START = 4;

constexpr StrId ROW_NAMES[] = {StrId::STR_LOCK_BOOK_1, StrId::STR_LOCK_BOOK_2, StrId::STR_LOCK_TIMER,
                               StrId::STR_LOCK_UNTIL_FINISHED, StrId::STR_LOCK_START};

constexpr uint32_t MAX_TIMER_HOURS = 90 * 24;  // spec RL-2: custom up to 90 days

const forklock::LockSlot EMPTY_SLOT{};

bool chosen(const forklock::LockSlot& slot) { return slot.docId[0] != '\0'; }

}  // namespace

LockSetupActivity::LockSetupActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string firstBook)
    : UiListActivity("LockSetup", renderer, mappedInput), firstBook(std::move(firstBook)) {
  draft.untilFinished = true;
  for (int i = 0; i < ROWS; i++) {
    items[i].label = I18N.get(ROW_NAMES[i]);
    items[i].actionValue = static_cast<int16_t>(i);
  }
}

LockSetupActivity::~LockSetupActivity() { mbedtls_platform_zeroize(code, sizeof(code)); }

void LockSetupActivity::onEnter() {
  if (!firstBook.empty()) setBook(0, firstBook);
  refreshRows();
  UiListActivity::onEnter();
}

const char* LockSetupActivity::headerTitle() const { return tr(STR_LOCK_START); }

bool LockSetupActivity::handleCustomInput() {
  return popup.handleInput(mappedInput, [this] { requestUpdate(); });
}

void LockSetupActivity::refreshRows() {
  RenderLock lock(*this);
  // Titles go in the subtitle: a long one in the value would push the label off the row.
  subtitles[IDX_BOOK_1] = chosen(draft.slots[0]) ? draft.slots[0].title : tr(STR_LOCK_CHOOSE);
  subtitles[IDX_BOOK_2] = chosen(draft.slots[1]) ? draft.slots[1].title : tr(STR_NONE_OPT);
  values[IDX_TIMER] = timerHours > 0 ? forklock::durationLabel(timerHours) : tr(STR_STATE_OFF);
  for (int i = 0; i < ROWS; i++) {
    items[i].value = values[i].empty() ? nullptr : values[i].c_str();
    items[i].subtitle = subtitles[i].empty() ? nullptr : subtitles[i].c_str();
  }
  GUI.setCheckboxRow(items[IDX_UNTIL_FINISHED], draft.untilFinished);
}

void LockSetupActivity::buildScreen(UiScreen& screen) {
  fui::ListProps props;
  props.items = items;
  props.count = static_cast<uint16_t>(ROWS);
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;
  props.valueInset = 8;
  props.labelText = screen.theme().smallText;
  props.labelText.maxLines = 2;
  syncListViewport(screen, props);
  screen.list(props);
}

void LockSetupActivity::render(RenderLock&& lock) {
  if (popup.processRender(renderer, mappedInput)) return;
  UiListActivity::render(std::move(lock));
}

void LockSetupActivity::showMessage(const std::string& message) {
  const char* options[] = {tr(STR_OK_BUTTON)};
  popup.showMessage(tr(STR_READING_LOCK), message.c_str(), options, 1, 0, [](int) {});
  requestUpdate();
}

void LockSetupActivity::activateIndex(const int index) {
  if (popup.isActive()) return;
  switch (index) {
    case IDX_BOOK_1:
      chooseBook(0);
      break;
    case IDX_BOOK_2: {
      if (!chosen(draft.slots[1])) {
        chooseBook(1);
        break;
      }
      const char* options[] = {tr(STR_LOCK_CHOOSE_ANOTHER), tr(STR_LOCK_REMOVE)};
      popup.show(tr(STR_LOCK_BOOK_2), draft.slots[1].title, options, 2, 0, [this](const int choice) {
        if (choice == 0) {
          chooseBook(1);
        } else {
          draft.slots[1] = EMPTY_SLOT;
          refreshRows();
        }
      });
      requestUpdate();
      break;
    }
    case IDX_TIMER:
      chooseTimer();
      break;
    case IDX_UNTIL_FINISHED:
      draft.untilFinished = !draft.untilFinished;
      refreshRows();
      requestUpdate();
      break;
    case IDX_START:
      confirmStart();
      break;
    default:
      break;
  }
}

void LockSetupActivity::chooseBook(const int slot) {
  auto library = makeUniqueNoThrow<LibraryListActivity>(renderer, mappedInput);
  if (!library) {
    LOG_ERR("LOCK", "OOM: library picker");
    return;
  }
  library->setPickMode();
  app.clearTapFlash();
  startActivityForResult(std::move(library), [this, slot](const ActivityResult& result) {
    const auto* picked = std::get_if<FilePathResult>(&result.data);
    if (!result.isCancelled && picked) setBook(slot, picked->path);
    refreshRows();
  });
}

void LockSetupActivity::setBook(const int slot, const std::string& path) {
  switch (forklock::describeSlot(path, pending)) {
    case forklock::BookCheck::Ok:
      break;
    case forklock::BookCheck::Unreadable:
      showMessage(tr(STR_LOCK_UNREADABLE));
      return;
    case forklock::BookCheck::PathTooLong:
      showMessage(tr(STR_LOCK_PATH_TOO_LONG));
      return;
  }
  const forklock::LockSlot& other = draft.slots[1 - slot];
  if (chosen(other) && strcmp(other.docId, pending.docId) == 0) {
    showMessage(tr(STR_LOCK_ALREADY_CHOSEN));
    return;
  }
  draft.slots[slot] = pending;
}

void LockSetupActivity::chooseTimer() {
  std::vector<std::string> names;
  names.emplace_back(tr(STR_STATE_OFF));
  int current = 0;
  for (size_t i = 0; i < forklock::DURATION_PRESETS; i++) {
    names.push_back(forklock::durationLabel(forklock::DURATION_PRESET_HOURS[i]));
    if (forklock::DURATION_PRESET_HOURS[i] == timerHours) current = static_cast<int>(i) + 1;
  }
  names.emplace_back(tr(STR_CUSTOM));
  if (timerHours > 0 && current == 0) current = static_cast<int>(forklock::DURATION_PRESETS) + 1;
  popup.show(StrId::STR_LOCK_TIMER, std::move(names), current, [this](const int choice) {
    if (choice == 0) {
      timerHours = 0;
      refreshRows();
      return;
    }
    // Spec RL-3: the timer needs a trusted clock.
    if (trustedtime::trustedNow() == 0) {
      askForClock();
      return;
    }
    if (choice <= static_cast<int>(forklock::DURATION_PRESETS)) {
      timerHours = forklock::DURATION_PRESET_HOURS[choice - 1];
      refreshRows();
      return;
    }
    auto picker = makeUniqueNoThrow<IntervalSelectionActivity>(renderer, mappedInput, "LockTimer",
                                                               StrId::STR_LOCK_TIMER, timerHours > 0 ? timerHours : 24,
                                                               1, MAX_TIMER_HOURS, 1, 24, StrId::STR_LOCK_HOURS_SHORT);
    if (!picker) return;
    startActivityForResult(std::move(picker), [this](const ActivityResult& result) {
      if (!result.isCancelled) timerHours = std::get<IntervalResult>(result.data).value;
      refreshRows();
    });
  });
  requestUpdate();
}

void LockSetupActivity::askForClock() {
  const char* options[] = {tr(STR_CLOCK_SYNC), tr(STR_CANCEL)};
  popup.showMessage(tr(STR_READING_LOCK), tr(STR_LOCK_CLOCK_FIRST), options, 2, 0, [this](const int choice) {
    if (choice != 0) return;
    if (auto sync = makeUniqueNoThrow<ClockSyncActivity>(renderer, mappedInput)) {
      startActivityForResult(std::move(sync), [this](const ActivityResult&) { refreshRows(); });
    }
  });
  requestUpdate();
}

void LockSetupActivity::confirmStart() {
  if (!chosen(draft.slots[0]) && !chosen(draft.slots[1])) {
    showMessage(tr(STR_LOCK_CHOOSE_BOOK));
    return;
  }
  if (timerHours > 0 && trustedtime::trustedNow() == 0) {
    askForClock();
    return;
  }
  if (timerHours > 0 || draft.untilFinished) {
    showSummary();
    return;
  }
  // Spec RL-2 step 3.
  auto warning = makeUniqueNoThrow<ConfirmationActivity>(
      renderer, mappedInput, tr(STR_READING_LOCK), tr(STR_LOCK_NO_CONDITIONS), tr(STR_CANCEL), tr(STR_LOCK_CONTINUE));
  if (!warning) return;
  startActivityForResult(std::move(warning), [this](const ActivityResult& result) {
    if (!result.isCancelled) showSummary();
  });
}

// Conditions first: the message wraps, but a long pair of titles must not
// push them out of view.
void LockSetupActivity::showSummary() {
  const int64_t now = trustedtime::trustedNow();
  const int64_t deadline = timerHours > 0 && now > 0 ? now + static_cast<int64_t>(timerHours) * 3600 : 0;
  std::string body = forklock::conditionsText(deadline, draft.untilFinished, false) + ".";
  bool first = true;
  for (const forklock::LockSlot& slot : draft.slots) {
    if (!chosen(slot)) continue;
    body += first ? std::string(" ") : std::string(" ") + tr(STR_LOCK_AND) + " ";
    body += slot.title;
    first = false;
  }
  const char* options[] = {tr(STR_CANCEL), tr(STR_LOCK_START_SHORT)};
  popup.showMessage(tr(STR_LOCK_SUMMARY), body.c_str(), options, 2, 1, [this](const int choice) {
    if (choice == 1) showCode();
  });
  requestUpdate();
}

// Spec RL-2 step 5: shown once; the lock starts only after the hold.
void LockSetupActivity::showCode() {
  forklock::newCode(code);
  char grouped[forklock::CODE_DIGITS + 3];
  forklock::groupCode(code, grouped);
  HoldConfirmActivity::Content content;
  content.title = tr(STR_LOCK_CODE_TITLE);
  content.body = tr(STR_LOCK_CODE_SAVE);
  content.bigText = grouped;
  content.button = tr(STR_LOCK_SAVED_IT);
  content.qrPayload = code;
  content.secret = true;
  mbedtls_platform_zeroize(grouped, sizeof(grouped));
  auto screen = makeUniqueNoThrow<HoldConfirmActivity>(renderer, mappedInput, std::move(content));
  if (!screen) {
    mbedtls_platform_zeroize(code, sizeof(code));
    showMessage(tr(STR_LOCK_START_FAILED));
    return;
  }
  startActivityForResult(std::move(screen), [this](const ActivityResult& result) {
    if (result.isCancelled) {
      mbedtls_platform_zeroize(code, sizeof(code));
      showMessage(tr(STR_LOCK_NOT_STARTED));
      return;
    }
    activate();
  });
}

void LockSetupActivity::activate() {
  // Close a gap left by an empty Book 1.
  if (!chosen(draft.slots[0])) {
    draft.slots[0] = draft.slots[1];
    draft.slots[1] = EMPTY_SLOT;
  }
  draft.slotCount = chosen(draft.slots[1]) ? 2 : 1;
  draft.deadline = 0;
  if (timerHours > 0) {
    // Measured from now, after the code screen: the lock never ends before
    // the time the summary showed.
    const int64_t now = trustedtime::trustedNow();
    if (now == 0) {
      mbedtls_platform_zeroize(code, sizeof(code));
      askForClock();
      return;
    }
    draft.deadline = now + static_cast<int64_t>(timerHours) * 3600;
  }
  const bool started = forklock::start(draft, code);
  mbedtls_platform_zeroize(code, sizeof(code));
  if (!started) {
    showMessage(tr(STR_LOCK_START_FAILED));
    refreshRows();
    return;
  }
  activityManager.goHome();
}

#endif
