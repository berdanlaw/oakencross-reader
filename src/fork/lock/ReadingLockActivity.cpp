#include "ReadingLockActivity.h"

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <TrustedTime.h>
#include <mbedtls/platform_util.h>

#include <memory>

#include "LockSetupActivity.h"
#include "LockText.h"
#include "MappedInputManager.h"
#include "ReadingLock.h"
#include "ReadingLockHooks.h"
#include "activities/ActivityManager.h"
#include "activities/library/LibraryListActivity.h"
#include "activities/settings/ClockSyncActivity.h"
#include "activities/util/ConfirmationActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UITheme.h"

namespace fui = freeink::ui;

namespace {

// Popup order of the emergency unlock delay choices.
constexpr forklock::EmergencyDelay DELAY_CHOICES[] = {forklock::EmergencyDelay::None, forklock::EmergencyDelay::OneHour,
                                                      forklock::EmergencyDelay::OneDay};
constexpr size_t CODE_INPUT_CAP = 13;  // 10 digits plus room for the spaces of "123 456 7890"

bool waitingForClock() { return forklock::current().deadline > 0 && trustedtime::trustedNow() == 0; }

std::string waitMessage(const uint32_t seconds) {
  char text[64];
  snprintf(text, sizeof(text), tr(STR_LOCK_TRY_AGAIN_FORMAT), static_cast<unsigned>((seconds + 59) / 60));
  return text;
}

}  // namespace

ReadingLockActivity::ReadingLockActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                         std::string replaceDocId)
    : UiListActivity("ReadingLock", renderer, mappedInput), replaceDocId(std::move(replaceDocId)) {}

void ReadingLockActivity::onEnter() {
  forklock::checkRelease();
  forklock::searchMissingBooks(renderer);
  if (!replaceDocId.empty()) {
    const forklock::LockRecord& record = forklock::current();
    for (int i = 0; i < record.slotCount; i++) {
      if (replaceDocId == record.slots[i].docId && record.slots[i].finished) replaceOnStart = i;
    }
  }
  rebuildRows();
  UiListActivity::onEnter();
}

void ReadingLockActivity::loop() {
  if (replaceOnStart >= 0) {
    const int slot = replaceOnStart;
    replaceOnStart = -1;
    pickReplacement(slot);
    return;
  }
  UiListActivity::loop();
}

const char* ReadingLockActivity::headerTitle() const { return tr(STR_READING_LOCK); }

bool ReadingLockActivity::handleCustomInput() {
  return popup.handleInput(mappedInput, [this] { requestUpdate(); });
}

void ReadingLockActivity::rebuildRows() {
  RenderLock lock(*this);
  rows.clear();
  const auto add = [this](const RowKind kind, const int slot, std::string label, std::string value,
                          std::string subtitle) {
    if (rows.size() >= MAX_ROWS) return;
    labels[rows.size()] = std::move(label);
    values[rows.size()] = std::move(value);
    subtitles[rows.size()] = std::move(subtitle);
    rows.push_back(Row{kind, slot});
  };

  if (!forklock::hidesOtherBooks()) {
    add(RowKind::Start, -1, tr(STR_LOCK_START), {}, {});
    add(RowKind::EmergencyDelay, -1, tr(STR_LOCK_EMERGENCY_DELAY), forklock::delayLabel(forklock::emergencyDelay()),
        {});
  } else if (forklock::isDamaged()) {
    add(RowKind::Status, -1, tr(STR_LOCK_DAMAGED), {}, {});
    add(RowKind::Unlock, -1, tr(STR_LOCK_UNLOCK_CODE), {}, {});
  } else {
    const forklock::LockRecord& record = forklock::current();
    for (int i = 0; i < record.slotCount; i++) {
      const forklock::LockSlot& slot = record.slots[i];
      const char* state = forklock::slotPath(i).empty() ? tr(STR_LOCK_MISSING) : slot.finished ? tr(STR_FINISHED) : "";
      add(RowKind::Book, i, slot.title, state, slot.author);
    }
    add(RowKind::Status, -1,
        waitingForClock() ? tr(STR_LOCK_WAITING_CLOCK)
                          : forklock::conditionsText(record.deadline, record.untilFinished, false),
        {}, {});
    if (record.deadline > 0) add(RowKind::Extend, -1, tr(STR_LOCK_EXTEND), {}, {});
    add(RowKind::Unlock, -1, tr(STR_LOCK_UNLOCK_CODE), {}, {});
  }
  if (forklock::hidesOtherBooks() && forklock::coolOffEnd() > 0) {
    add(RowKind::CancelEmergency, -1, tr(STR_LOCK_CANCEL_EMERGENCY), {},
        std::string(tr(STR_LOCK_UNLOCKING_AT)) + " " + forklock::formatTime(forklock::coolOffEnd()));
  }

  for (size_t i = 0; i < rows.size(); i++) {
    items[i] = fui::ListItem{};
    items[i].label = labels[i].c_str();
    items[i].value = values[i].empty() ? nullptr : values[i].c_str();
    items[i].subtitle = subtitles[i].empty() ? nullptr : subtitles[i].c_str();
    items[i].actionValue = static_cast<int16_t>(i);
  }
}

void ReadingLockActivity::buildScreen(UiScreen& screen) {
  fui::ListProps props;
  props.items = items;
  props.count = static_cast<uint16_t>(rows.size());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;
  props.valueInset = 8;
  props.labelText = screen.theme().bodyText;
  props.labelText.maxLines = 3;
  syncListViewport(screen, props);
  screen.list(props);
}

void ReadingLockActivity::render(RenderLock&& lock) {
  if (popup.processRender(renderer, mappedInput)) return;
  UiListActivity::render(std::move(lock));
}

void ReadingLockActivity::showMessage(const std::string& message) {
  const char* options[] = {tr(STR_OK_BUTTON)};
  popup.showMessage(tr(STR_READING_LOCK), message.c_str(), options, 1, 0, [](int) {});
  requestUpdate();
}

void ReadingLockActivity::activateIndex(const int index) {
  if (popup.isActive() || index < 0 || index >= static_cast<int>(rows.size())) return;
  const Row row = rows[static_cast<size_t>(index)];
  switch (row.kind) {
    case RowKind::Book:
      openBook(row.slot);
      break;
    case RowKind::Status:
      if (!forklock::isDamaged() && waitingForClock()) {
        if (auto sync = makeUniqueNoThrow<ClockSyncActivity>(renderer, mappedInput)) {
          startActivityForResult(std::move(sync), [this](const ActivityResult&) {
            forklock::checkRelease();
            rebuildRows();
          });
        }
      }
      break;
    case RowKind::Extend:
      chooseExtension();
      break;
    case RowKind::Unlock:
      enterCode();
      break;
    case RowKind::CancelEmergency: {
      auto confirm = makeUniqueNoThrow<ConfirmationActivity>(
          renderer, mappedInput, tr(STR_LOCK_CANCEL_EMERGENCY),
          std::string(tr(STR_LOCK_UNLOCKING_AT)) + " " + forklock::formatTime(forklock::coolOffEnd()));
      if (!confirm) break;
      startActivityForResult(std::move(confirm), [this](const ActivityResult& result) {
        if (!result.isCancelled && !forklock::cancelCoolOff()) showMessage(tr(STR_LOCK_FAILED));
        rebuildRows();
      });
      break;
    }
    case RowKind::Start:
      if (auto setup = makeUniqueNoThrow<LockSetupActivity>(renderer, mappedInput, std::string())) {
        app.clearTapFlash();
        startActivityForResult(std::move(setup), [this](const ActivityResult&) { rebuildRows(); });
      }
      break;
    case RowKind::EmergencyDelay:
      chooseDelay();
      break;
  }
}

void ReadingLockActivity::openBook(const int slot) {
  const forklock::LockSlot& entry = forklock::current().slots[slot];
  const std::string path = forklock::slotPath(slot);
  if (path.empty()) {
    showMessage(std::string(tr(STR_LOCK_MISSING)) + ": " + entry.title + ". " + tr(STR_LOCK_MISSING_HINT));
    return;
  }
  if (!entry.finished) {
    app.clearTapFlash();
    activityManager.goToReader(path);
    return;
  }
  const char* options[] = {tr(STR_OPEN), tr(STR_LOCK_REPLACE)};
  popup.show(tr(STR_READING_LOCK), entry.title, options, 2, 0, [this, slot, path](const int choice) {
    if (choice == 0) {
      activityManager.goToReader(path);
    } else {
      pickReplacement(slot);
    }
  });
  requestUpdate();
}

void ReadingLockActivity::pickReplacement(const int slot) {
  auto library = makeUniqueNoThrow<LibraryListActivity>(renderer, mappedInput);
  if (!library) {
    LOG_ERR("LOCK", "OOM: library picker");
    return;
  }
  library->setPickMode();
  app.clearTapFlash();
  startActivityForResult(std::move(library), [this, slot](const ActivityResult& result) {
    const auto* picked = std::get_if<FilePathResult>(&result.data);
    if (result.isCancelled || !picked) return;
    switch (forklock::replaceSlot(slot, picked->path)) {
      case forklock::ReplaceResult::Replaced:
        break;
      case forklock::ReplaceResult::SameBook:
        showMessage(tr(STR_LOCK_ALREADY_LOCKED));
        break;
      case forklock::ReplaceResult::Unreadable:
        showMessage(tr(STR_LOCK_UNREADABLE));
        break;
      case forklock::ReplaceResult::PathTooLong:
        showMessage(tr(STR_LOCK_PATH_TOO_LONG));
        break;
      case forklock::ReplaceResult::NotFinished:
      case forklock::ReplaceResult::Failed:
        showMessage(tr(STR_LOCK_FAILED));
        break;
    }
    rebuildRows();
  });
}

void ReadingLockActivity::enterCode() {
  uint32_t wait = 0;
  switch (forklock::codeAllowed(wait)) {
    case forklock::AttemptStatus::Ready:
      break;
    case forklock::AttemptStatus::Wait:
      showMessage(std::string(tr(STR_LOCK_TOO_MANY)) + " " + waitMessage(wait));
      return;
    case forklock::AttemptStatus::NoClock:
      showMessage(tr(STR_LOCK_WAITING_CLOCK));
      return;
  }
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_LOCK_UNLOCK_CODE), "",
                                                           CODE_INPUT_CAP, InputType::Text);
  if (!keyboard) return;
  app.clearTapFlash();
  startActivityForResult(std::move(keyboard), [this](const ActivityResult& result) {
    if (result.isCancelled) return;
    std::string text = std::get<KeyboardResult>(result.data).text;
    uint32_t waitSeconds = 0;
    const forklock::CodeResult outcome = forklock::tryCode(text.c_str(), waitSeconds);
    mbedtls_platform_zeroize(text.data(), text.size());
    switch (outcome) {
      case forklock::CodeResult::Unlocked:
        activityManager.goHome();  // shows the "lock ended" notice
        return;
      case forklock::CodeResult::Wrong:
        showMessage(waitSeconds > 0 ? std::string(tr(STR_LOCK_WRONG_CODE)) + " " + waitMessage(waitSeconds)
                                    : tr(STR_LOCK_WRONG_CODE));
        break;
      case forklock::CodeResult::Wait:
        showMessage(std::string(tr(STR_LOCK_TOO_MANY)) + " " + waitMessage(waitSeconds));
        break;
      case forklock::CodeResult::NoClock:
        showMessage(tr(STR_LOCK_WAITING_CLOCK));
        break;
      case forklock::CodeResult::Invalid:
        showMessage(tr(STR_LOCK_CODE_DIGITS));
        break;
      case forklock::CodeResult::Failed:
        showMessage(tr(STR_LOCK_FAILED));
        break;
    }
    rebuildRows();
  });
}

void ReadingLockActivity::chooseExtension() {
  std::vector<std::string> names;
  for (const uint32_t hours : forklock::DURATION_PRESET_HOURS) {
    char label[48];
    snprintf(label, sizeof(label), tr(STR_LOCK_ADD_FORMAT), forklock::durationLabel(hours).c_str());
    names.emplace_back(label);
  }
  popup.show(StrId::STR_LOCK_EXTEND, std::move(names), 0, [this](const int choice) {
    const forklock::LockRecord& record = forklock::current();
    const int64_t deadline = record.deadline + static_cast<int64_t>(forklock::DURATION_PRESET_HOURS[choice]) * 3600;
    auto confirm = makeUniqueNoThrow<ConfirmationActivity>(
        renderer, mappedInput, tr(STR_LOCK_EXTEND), forklock::conditionsText(deadline, record.untilFinished, false));
    if (!confirm) return;
    startActivityForResult(std::move(confirm), [this, deadline](const ActivityResult& result) {
      if (!result.isCancelled && !forklock::extendTimer(deadline)) showMessage(tr(STR_LOCK_FAILED));
      rebuildRows();
    });
  });
  requestUpdate();
}

void ReadingLockActivity::chooseDelay() {
  std::vector<std::string> names;
  int current = 0;
  const forklock::EmergencyDelay delay = forklock::emergencyDelay();
  for (size_t i = 0; i < std::size(DELAY_CHOICES); i++) {
    names.emplace_back(forklock::delayLabel(DELAY_CHOICES[i]));
    if (DELAY_CHOICES[i] == delay) current = static_cast<int>(i);
  }
  popup.show(StrId::STR_LOCK_EMERGENCY_DELAY, std::move(names), current, [this](const int choice) {
    if (!forklock::setEmergencyDelay(DELAY_CHOICES[choice])) showMessage(tr(STR_LOCK_FAILED));
    rebuildRows();
  });
  requestUpdate();
}

#endif
