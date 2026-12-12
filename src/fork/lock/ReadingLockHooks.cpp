#include "ReadingLockHooks.h"

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include "FinishedStore.h"
#include "HoldConfirmActivity.h"
#include "LockSetupActivity.h"
#include "LockText.h"
#include "ReadingLock.h"
#include "ReadingLockActivity.h"
#include "RecentBooksStore.h"
#include "activities/ActivityManager.h"
#include "components/UITheme.h"

namespace forklock {

namespace {

enum class RecentExtra : uint8_t { LockToBook, MarkFinished, MarkUnread };

// The entries for this book, in menu order. Showing and running the menu both
// call this, so it must give the same list for the same book. The library
// holds the card's index open, so this reads no file: the mark follows the
// file name, and the chosen screen checks the book itself.
int recentExtras(const std::string& path, RecentExtra (&extras)[MAX_RECENT_EXTRAS]) {
  int count = 0;
  if (!hidesOtherBooks()) extras[count++] = RecentExtra::LockToBook;
  extras[count++] = forkfinish::looksFinished(path) ? RecentExtra::MarkUnread : RecentExtra::MarkFinished;
  return count;
}

const char* recentExtraLabel(const RecentExtra extra) {
  switch (extra) {
    case RecentExtra::LockToBook:
      return tr(STR_LOCK_TO_BOOK);
    case RecentExtra::MarkFinished:
      return tr(STR_MARK_FINISHED);
    case RecentExtra::MarkUnread:
      return tr(STR_MARK_UNREAD);
  }
  return "";
}

// An OK-only message that goes Home.
std::unique_ptr<Activity> message(GfxRenderer& renderer, MappedInputManager& mappedInput, const char* title,
                                  std::string body) {
  HoldConfirmActivity::Content content;
  content.title = title;
  content.body = std::move(body);
  content.button = tr(STR_OK_BUTTON);
  content.action = HoldConfirmActivity::Action::Ok;
  content.cancellable = false;
  return makeUniqueNoThrow<HoldConfirmActivity>(renderer, mappedInput, std::move(content),
                                                [](bool) { activityManager.goHome(); });
}

void replaceOrGoHome(std::unique_ptr<Activity> screen) {
  if (screen) {
    activityManager.replaceActivity(std::move(screen));
  } else {
    LOG_ERR("LOCK", "OOM: lock screen");
    activityManager.goHome();
  }
}

const char* endedText(const EndReason reason) {
  switch (reason) {
    case EndReason::Timer:
      return tr(STR_LOCK_ENDED_TIMER);
    case EndReason::Finished:
      return tr(STR_LOCK_ENDED_FINISHED);
    case EndReason::Code:
      return tr(STR_LOCK_ENDED_CODE);
    case EndReason::Emergency:
      return tr(STR_LOCK_ENDED_EMERGENCY);
    case EndReason::None:
      break;
  }
  return "";
}

std::unique_ptr<Activity> holdToMark(GfxRenderer& renderer, MappedInputManager& mappedInput, const std::string& title,
                                     const bool finished, HoldConfirmActivity::Done done) {
  HoldConfirmActivity::Content content;
  content.title = finished ? tr(STR_MARK_FINISHED) : tr(STR_MARK_UNREAD);
  content.body = title;
  content.button = finished ? tr(STR_HOLD_MARK_FINISHED) : tr(STR_HOLD_MARK_UNREAD);
  return makeUniqueNoThrow<HoldConfirmActivity>(renderer, mappedInput, std::move(content), std::move(done));
}

}  // namespace

std::unique_ptr<Activity> lockScreen(GfxRenderer& renderer, MappedInputManager& mappedInput) {
  return makeUniqueNoThrow<ReadingLockActivity>(renderer, mappedInput);
}

std::unique_ptr<Activity> replaceScreen(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                        const std::string& path) {
  if (!hidesOtherBooks() || isDamaged()) return nullptr;
  // By document ID: the reader may move a finished book to /read/ when it closes.
  return makeUniqueNoThrow<ReadingLockActivity>(renderer, mappedInput, forkfinish::documentId(path));
}

std::unique_ptr<Activity> refusalScreen(GfxRenderer& renderer, MappedInputManager& mappedInput) {
  return message(renderer, mappedInput, tr(STR_READING_LOCK), tr(STR_LOCK_REFUSED));
}

std::unique_ptr<Activity> noticeScreen(GfxRenderer& renderer, MappedInputManager& mappedInput) {
  checkRelease();
  const EndReason reason = takeNotice();
  if (reason == EndReason::None) return nullptr;
  return message(renderer, mappedInput, tr(STR_LOCK_ENDED), endedText(reason));
}

std::unique_ptr<Activity> bootScreen(GfxRenderer& renderer, MappedInputManager& mappedInput) {
  switch (takeUnlockFile()) {
    case UnlockFile::None:
      return nullptr;
    case UnlockFile::Mismatch:
      return message(renderer, mappedInput, tr(STR_LOCK_EMERGENCY), tr(STR_LOCK_PHRASE_MISMATCH));
    case UnlockFile::Matches:
      break;
  }
  HoldConfirmActivity::Content content;
  content.title = tr(STR_LOCK_EMERGENCY);
  content.body = tr(STR_LOCK_EMERGENCY_ASK);
  const EmergencyDelay delay = emergencyDelay();
  if (delayHours(delay) > 0) content.body += std::string(" ") + tr(STR_LOCK_DELAY_IS) + " " + delayLabel(delay) + ".";
  content.button = tr(STR_LOCK_HOLD_END);
  // renderer and mappedInput are the firmware's singletons.
  return makeUniqueNoThrow<HoldConfirmActivity>(
      renderer, mappedInput, std::move(content), [&renderer, &mappedInput](const bool confirmed) {
        if (!confirmed) {
          activityManager.goHome();
          return;
        }
        // The file is already gone: a retry needs a new one.
        const std::string retry = std::string(" ") + tr(STR_LOCK_EMERGENCY_RETRY);
        switch (confirmEmergency()) {
          case EmergencyResult::Ended:
          case EmergencyResult::CoolingOff:
            activityManager.goHome();
            return;
          case EmergencyResult::NoClock:
            replaceOrGoHome(message(renderer, mappedInput, tr(STR_LOCK_EMERGENCY), tr(STR_LOCK_WAITING_CLOCK) + retry));
            return;
          case EmergencyResult::Failed:
            replaceOrGoHome(message(renderer, mappedInput, tr(STR_LOCK_EMERGENCY), tr(STR_LOCK_FAILED_SHORT) + retry));
            return;
        }
      });
}

void searchMissingBooks(GfxRenderer& renderer) {
  refreshSlots();
  if (!needsDeepSearch()) return;
  GUI.drawPopup(renderer, tr(STR_LOCK_SEARCHING));
  deepSearch();
}

void loadHomeBooks(GfxRenderer& renderer, std::vector<RecentBook>& out, const int maxBooks) {
  searchMissingBooks(renderer);
  homeBooks(out, maxBooks);
}

int withRecentExtras(const char* const* base, const int baseCount, const char** out, const std::string& path) {
  int count = 0;
  for (int i = 0; i < baseCount; i++) out[count++] = base[i];
  RecentExtra extras[MAX_RECENT_EXTRAS];
  const int extraCount = recentExtras(path, extras);
  for (int i = 0; i < extraCount; i++) out[count++] = recentExtraLabel(extras[i]);
  return count;
}

void runRecentExtra(const int index, const std::string& path, const std::string& title, GfxRenderer& renderer,
                    MappedInputManager& mappedInput) {
  RecentExtra extras[MAX_RECENT_EXTRAS];
  const int extraCount = recentExtras(path, extras);
  if (index < 0 || index >= extraCount) return;
  switch (extras[index]) {
    case RecentExtra::LockToBook:
      replaceOrGoHome(makeUniqueNoThrow<LockSetupActivity>(renderer, mappedInput, path));
      return;
    case RecentExtra::MarkFinished:
    case RecentExtra::MarkUnread: {
      const bool finished = extras[index] == RecentExtra::MarkFinished;
      replaceOrGoHome(holdToMark(renderer, mappedInput, title, finished, [path, finished](const bool confirmed) {
        if (confirmed) forkfinish::applyMark(path, finished);
        activityManager.goToLibrary();
      }));
      return;
    }
  }
}

std::unique_ptr<Activity> markScreen(GfxRenderer& renderer, MappedInputManager& mappedInput, const std::string& title,
                                     const bool finished) {
  return holdToMark(renderer, mappedInput, title, finished, nullptr);
}

}  // namespace forklock

#endif
