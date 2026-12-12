#include "ReadingLock.h"

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include <Arduino.h>
#include <HalStorage.h>
#include <I18n.h>
#include <KOReaderDocumentId.h>
#include <LibraryBuilder.h>
#include <LibraryIndexFile.h>
#include <Logging.h>
#include <Memory.h>
#include <TrustedTime.h>
#include <esp_attr.h>
#include <esp_system.h>
#include <mbedtls/platform_util.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "LockCode.h"
#include "LockText.h"
#include "RecentBooksStore.h"

namespace forklock {

namespace {

constexpr uint32_t TICK_MS = 60 * 1000;
constexpr char UNLOCK_FILE[] = "/UNLOCK.TXT";
constexpr size_t UNLOCK_FILE_CAP = 256;
constexpr size_t SEARCH_CANDIDATES = 8;

struct State {
  StoredState stored = StoredState::Unlocked;
  LockRecord record;
  LockSlot scratch;  // a replacement book being checked
  int64_t coolOff = 0;
  // Where each slot book was last found this boot; empty when missing. It can
  // be longer than the stored path field.
  std::string resolved[MAX_SLOTS];
  // A missing book was looked for in the index since this restart, or since
  // the slot or the index last changed.
  bool searched[MAX_SLOTS] = {};
  bool rebuildFailed = false;  // do not retry a failed rebuild until restart
  bool noticePending = false;
  uint32_t lastTickMs = 0;
};

// Static: about 1.5 KB that lives as long as the firmware, kept off the stack.
State& state() {
  static State s;
  return s;
}

std::atomic<bool> hidden{false};
const std::string NO_PATH;

// The library index was rebuilt for a missing book. Kept in RTC memory: every
// wake from sleep restarts this device, and a rebuild per wake would block
// Home for seconds. Any other restart (power on, after USB drive mode, after a
// crash) clears it, since the card may have changed.
constexpr uint32_t REBUILT_MAGIC = 0x524C4958;  // "RLIX"
RTC_NOINIT_ATTR uint32_t rebuiltMagic;

bool rebuiltSinceRestart() { return rebuiltMagic == REBUILT_MAGIC; }

// What the status line needs, copied for the render task (Home draws it).
struct Published {
  StoredState stored = StoredState::Unlocked;
  int64_t deadline = 0;
  bool untilFinished = false;
  int64_t coolOff = 0;
  std::string missingTitle;
};
std::mutex publishedMutex;
Published published;

void publish() {
  const State& s = state();
  Published next{s.stored, s.record.deadline, s.record.untilFinished, s.coolOff, {}};
  for (uint8_t i = 0; i < s.record.slotCount && s.stored == StoredState::Active; i++) {
    if (s.resolved[i].empty()) {
      next.missingTitle = s.record.slots[i].title;
      break;
    }
  }
  {
    std::lock_guard<std::mutex> guard(publishedMutex);
    published = std::move(next);
  }
  hidden.store(s.stored != StoredState::Unlocked, std::memory_order_release);
}

void copyText(char* out, const size_t cap, const std::string& text) { snprintf(out, cap, "%s", text.c_str()); }

uint32_t fileSizeOf(const std::string& path) {
  HalFile file;
  if (!Storage.openFileForRead("LOCK", path, file)) return 0;
  return static_cast<uint32_t>(file.fileSize());
}

int slotWithId(const LockRecord& record, const std::string& docId) {
  for (uint8_t i = 0; i < record.slotCount && i < MAX_SLOTS; i++) {
    if (docId == record.slots[i].docId) return i;
  }
  return -1;
}

void reload() {
  State& s = state();
  s.stored = loadLock(s.record);
  if (s.stored != StoredState::Active) s.record = LockRecord{};
  s.coolOff = s.stored == StoredState::Unlocked ? 0 : loadCoolOff();
  for (uint8_t i = 0; i < MAX_SLOTS; i++) {
    s.resolved[i] = i < s.record.slotCount ? s.record.slots[i].path : std::string();
    s.searched[i] = false;
  }
  publish();
}

// The sleep screen's cover follows the last opened book; while locked that
// must be a slot book (spec RL-11).
void keepSleepCoverOnSlot() {
  const State& s = state();
  if (s.stored == StoredState::Unlocked) return;
  std::string target;
  for (uint8_t i = 0; i < s.record.slotCount; i++) {
    if (!s.resolved[i].empty() && APP_STATE.openEpubPath == s.resolved[i]) return;
    if (target.empty()) target = s.resolved[i];
  }
  if (APP_STATE.openEpubPath == target) return;
  APP_STATE.openEpubPath = target;
  APP_STATE.saveToFile();
}

bool endWith(const EndReason reason) {
  if (!endLock(reason)) return false;
  LOG_INF("LOCK", "lock ended, reason %u", static_cast<unsigned>(reason));
  state().noticePending = true;
  reload();
  return true;
}

// Recent books and library index rows with the slot's file size; only their
// document IDs are computed. Recent books come first: the reader updates them
// when it moves a finished book to /read/, which the index learns only on its
// next rebuild. The index is closed before any book is read.
bool findInLibrary(const LockSlot& slot, std::string& found) {
  if (slot.fileSize == 0) return false;
  std::vector<std::string> candidates;
  for (const RecentBook& book : RECENT_BOOKS.getBooks()) {
    if (book.path != slot.path && fileSizeOf(book.path) == slot.fileSize) candidates.push_back(book.path);
  }
  {
    struct Reader {
      library::LibraryIndexFile index;
      library::ClixRecord record;
    };
    auto reader = makeUniqueNoThrow<Reader>();
    if (reader && reader->index.open(library::libraryIndexPath())) {
      const size_t cap = candidates.size() + SEARCH_CANDIDATES;
      for (uint16_t ordinal = 0; ordinal < reader->index.bookCount() && candidates.size() < cap; ordinal++) {
        if (!reader->index.readRecord(ordinal, reader->record)) break;
        if (reader->record.fileSize != slot.fileSize) continue;
        std::string path;
        if (reader->index.readPath(reader->record, path)) candidates.push_back(std::move(path));
      }
      reader->index.close();
    }
  }
  for (const std::string& path : candidates) {
    if (KOReaderDocumentId::calculate(path) == slot.docId) {
      found = path;
      return true;
    }
  }
  return false;
}

bool slotPresentAt(const LockSlot& slot, const std::string& path) {
  return !path.empty() && Storage.exists(path.c_str()) && KOReaderDocumentId::calculate(path) == slot.docId;
}

// The book of `slot` is at `path`. Stores the path when it changed and fits;
// a longer one is kept for this boot only. True when the record changed.
bool foundAt(State& s, const int slot, const std::string& path) {
  s.resolved[slot] = path;
  s.searched[slot] = false;
  LockSlot& entry = s.record.slots[slot];
  if (path == entry.path || path.size() >= sizeof(entry.path)) return false;
  copyText(entry.path, sizeof(entry.path), path);
  return true;
}

}  // namespace

void begin() {
  if (esp_reset_reason() != ESP_RST_DEEPSLEEP) rebuiltMagic = 0;
  reload();
  state().noticePending = hasEndNotice();
  checkRelease();
  keepSleepCoverOnSlot();
  if (hidesOtherBooks()) LOG_INF("LOCK", "reading lock active");
}

void tick() {
  State& s = state();
  if (s.stored == StoredState::Unlocked) return;
  const uint32_t now = millis();
  if (now - s.lastTickMs < TICK_MS) return;
  s.lastTickMs = now;
  checkRelease();
}

bool checkRelease() {
  const State& s = state();
  if (s.stored == StoredState::Unlocked) return false;
  const int64_t now = trustedtime::trustedNow();
  EndReason due = EndReason::None;
  if (s.stored == StoredState::Active) {
    due = releaseDue(s.record, now, s.coolOff);
  } else if (now > 0 && s.coolOff > 0 && now >= s.coolOff) {
    // A damaged record still honours a confirmed emergency unlock (spec RL-41).
    due = EndReason::Emergency;
  }
  return due != EndReason::None && endWith(due);
}

bool hidesOtherBooks() { return hidden.load(std::memory_order_acquire); }

bool isDamaged() { return state().stored == StoredState::Damaged; }

const LockRecord& current() { return state().record; }

bool mayOpen(const std::string& path) {
  if (!hidesOtherBooks()) return true;
  State& s = state();
  if (s.stored != StoredState::Active) return false;
  const std::string docId = KOReaderDocumentId::calculate(path);
  const int slot = docId.empty() ? -1 : slotWithId(s.record, docId);
  if (slot < 0) {
    LOG_INF("LOCK", "refused to open %s", path.c_str());
    return false;
  }
  if (foundAt(s, slot, path)) saveRecord(s.record);
  publish();
  return true;
}

void refreshSlots() {
  State& s = state();
  if (s.stored != StoredState::Active) return;
  bool changed = false;
  for (uint8_t i = 0; i < s.record.slotCount; i++) {
    const LockSlot& slot = s.record.slots[i];
    if (slotPresentAt(slot, s.resolved[i])) continue;
    if (s.resolved[i] != slot.path && slotPresentAt(slot, slot.path)) {
      changed = foundAt(s, i, slot.path) || changed;
      continue;
    }
    s.resolved[i].clear();
    if (s.searched[i]) continue;
    s.searched[i] = true;
    std::string found;
    if (findInLibrary(slot, found)) {
      LOG_INF("LOCK", "slot %u book moved to %s", i, found.c_str());
      changed = foundAt(s, i, found) || changed;
    }
  }
  if (changed) saveRecord(s.record);
  publish();
  keepSleepCoverOnSlot();
}

bool needsDeepSearch() {
  const State& s = state();
  if (s.stored != StoredState::Active) return false;
  bool missing = false;
  for (uint8_t i = 0; i < s.record.slotCount; i++) missing = missing || s.resolved[i].empty();
  return missing && !s.rebuildFailed && (!rebuiltSinceRestart() || library::isLibraryIndexDirty());
}

void deepSearch() {
  State& s = state();
  library::BuildStats stats;
  if (library::buildLibraryIndex("/", stats, SETTINGS.libraryUseMetadata != 0)) {
    rebuiltMagic = REBUILT_MAGIC;
  } else {
    LOG_ERR("LOCK", "library rebuild failed");
    s.rebuildFailed = true;
  }
  for (bool& searched : s.searched) searched = false;
  refreshSlots();
}

const std::string& slotPath(const int slot) {
  const State& s = state();
  if (slot < 0 || slot >= s.record.slotCount) return NO_PATH;
  return s.resolved[slot];
}

void homeBooks(std::vector<RecentBook>& out, const int maxBooks) {
  const State& s = state();
  bool added[MAX_SLOTS] = {};
  for (const RecentBook& book : RECENT_BOOKS.getBooks()) {
    for (uint8_t i = 0; i < s.record.slotCount; i++) {
      if (!added[i] && !s.resolved[i].empty() && book.path == s.resolved[i]) {
        out.push_back(book);
        added[i] = true;
      }
    }
  }
  for (uint8_t i = 0; i < s.record.slotCount; i++) {
    if (added[i] || s.resolved[i].empty()) continue;
    out.push_back(RecentBook{s.resolved[i], s.record.slots[i].title, s.record.slots[i].author, {}});
  }
  if (out.size() > static_cast<size_t>(maxBooks)) out.resize(static_cast<size_t>(maxBooks));
}

void noteFinished(const std::string& docId) {
  State& s = state();
  if (s.stored != StoredState::Active) return;
  const int slot = slotWithId(s.record, docId);
  if (slot < 0 || s.record.slots[slot].finished) return;
  s.record.slots[slot].finished = true;
  if (!saveRecord(s.record)) {
    reload();  // keep memory equal to what is stored
    refreshSlots();
    return;
  }
  checkRelease();
}

bool isSlotBook(const std::string& docId) {
  const State& s = state();
  return s.stored == StoredState::Active && slotWithId(s.record, docId) >= 0;
}

bool slotFinished(const std::string& docId, bool& finished) {
  const State& s = state();
  const int slot = s.stored == StoredState::Active ? slotWithId(s.record, docId) : -1;
  if (slot < 0) return false;
  finished = s.record.slots[slot].finished;
  return true;
}

bool start(const LockRecord& record, const char* code) {
  if (hidesOtherBooks() || record.slotCount < 1 || record.slotCount > MAX_SLOTS) return false;
  for (uint8_t i = 0; i < record.slotCount; i++) {
    if (!isDocId(record.slots[i].docId)) return false;
  }
  if (record.slotCount == 2 && strcmp(record.slots[0].docId, record.slots[1].docId) == 0) return false;
  uint8_t mac[MAC_BYTES];
  if (!codeMac(code, mac)) return false;

  State& s = state();
  s.record = record;
  s.record.createdAt = trustedtime::trustedNow();
  for (LockSlot& slot : s.record.slots) slot.finished = false;
  const bool ok = startLock(s.record, mac);
  mbedtls_platform_zeroize(mac, sizeof(mac));
  reload();  // memory follows what was stored, whether or not it worked
  // The flag may be stored even when a later commit reported an error.
  if (s.stored != StoredState::Active) return false;
  if (!ok) LOG_ERR("LOCK", "lock active despite a write error");
  s.noticePending = false;  // startLock dropped the previous lock's notice
  keepSleepCoverOnSlot();
  LOG_INF("LOCK", "lock started: %u book(s), timer %s, until finished %s", s.record.slotCount,
          s.record.deadline > 0 ? "on" : "off", s.record.untilFinished ? "on" : "off");
  return true;
}

AttemptStatus codeAllowed(uint32_t& waitSeconds) {
  Attempts attempts = loadAttempts();
  int64_t startWaitAt = 0;
  const AttemptStatus status =
      attemptStatus(attempts.failures, attempts.nextAllowed, trustedtime::trustedNow(), waitSeconds, startWaitAt);
  if (startWaitAt != 0) {
    attempts.nextAllowed = startWaitAt;
    saveAttempts(attempts);
  }
  return status;
}

CodeResult tryCode(const char* input, uint32_t& waitSeconds) {
  waitSeconds = 0;
  if (!hidesOtherBooks()) return CodeResult::Failed;
  switch (codeAllowed(waitSeconds)) {
    case AttemptStatus::Ready:
      break;
    case AttemptStatus::Wait:
      return CodeResult::Wait;
    case AttemptStatus::NoClock:
      return CodeResult::NoClock;
  }
  char code[CODE_DIGITS + 1];
  if (!parseCode(input, code)) return CodeResult::Invalid;

  // Count the attempt as failed first; the right code clears the counters.
  const Attempts before = loadAttempts();
  const int64_t now = trustedtime::trustedNow();
  Attempts after = before;
  after.failures++;
  after.nextAllowed = nextAllowedAfter(after.failures, now);
  uint8_t stored[MAC_BYTES];
  uint8_t entered[MAC_BYTES];
  if (!saveAttempts(after) || !loadMac(stored) || !codeMac(code, entered)) {
    mbedtls_platform_zeroize(code, sizeof(code));
    saveAttempts(before);
    return CodeResult::Failed;
  }
  mbedtls_platform_zeroize(code, sizeof(code));
  const bool match = equalConstantTime(stored, entered, MAC_BYTES);
  mbedtls_platform_zeroize(entered, sizeof(entered));
  if (match) {
    if (endWith(EndReason::Code)) return CodeResult::Unlocked;
    saveAttempts(before);  // the right code is not a failure
    return CodeResult::Failed;
  }
  waitSeconds = waitAfterFailures(after.failures);
  LOG_INF("LOCK", "wrong code, %u failure(s)", static_cast<unsigned>(after.failures));
  return CodeResult::Wrong;
}

bool extendTimer(const int64_t newDeadline) {
  State& s = state();
  if (s.stored != StoredState::Active || !extendAllowed(s.record, newDeadline)) return false;
  const int64_t previous = s.record.deadline;
  s.record.deadline = newDeadline;
  if (!saveRecord(s.record)) {
    s.record.deadline = previous;
    return false;
  }
  publish();
  return true;
}

ReplaceResult replaceSlot(const int slot, const std::string& path) {
  State& s = state();
  if (s.stored != StoredState::Active) return ReplaceResult::Failed;
  LockSlot& fresh = s.scratch;
  switch (describeSlot(path, fresh)) {
    case BookCheck::Ok:
      break;
    case BookCheck::Unreadable:
      return ReplaceResult::Unreadable;
    case BookCheck::PathTooLong:
      return ReplaceResult::PathTooLong;
  }
  switch (replaceCheck(s.record, slot, fresh.docId)) {
    case ReplaceCheck::Allowed:
      break;
    case ReplaceCheck::BadSlot:
      return ReplaceResult::Failed;
    case ReplaceCheck::NotFinished:
      return ReplaceResult::NotFinished;
    case ReplaceCheck::SameBook:
      return ReplaceResult::SameBook;
  }
  s.record.slots[slot] = fresh;
  if (!saveRecord(s.record)) {
    reload();  // restores the stored slot
    refreshSlots();
    return ReplaceResult::Failed;
  }
  foundAt(s, slot, path);
  publish();
  keepSleepCoverOnSlot();
  LOG_INF("LOCK", "slot %d replaced", slot);
  return ReplaceResult::Replaced;
}

UnlockFile takeUnlockFile() {
  if (!hidesOtherBooks() || !Storage.exists(UNLOCK_FILE)) return UnlockFile::None;
  {
    HalFile file;
    if (Storage.openFileForRead("LOCK", UNLOCK_FILE, file) && file.isDirectory()) return UnlockFile::None;
  }
  std::string text;
  const bool read = Storage.readFileToString("LOCK", UNLOCK_FILE, UNLOCK_FILE_CAP, text);
  // Deleted before the screen shows, so a crash or power cut there cannot
  // make the screen return at every boot.
  if (!Storage.remove(UNLOCK_FILE)) LOG_ERR("LOCK", "cannot delete %s", UNLOCK_FILE);
  const bool matches = read && unlockPhraseMatches(text.data(), text.size());
  LOG_INF("LOCK", "%s found, phrase %s", UNLOCK_FILE, matches ? "matches" : "does not match");
  return matches ? UnlockFile::Matches : UnlockFile::Mismatch;
}

EmergencyResult confirmEmergency() {
  State& s = state();
  if (s.stored == StoredState::Unlocked) return EmergencyResult::Ended;
  const uint32_t hours = delayHours(loadDelay());
  if (hours == 0) return endWith(EndReason::Emergency) ? EmergencyResult::Ended : EmergencyResult::Failed;
  if (s.coolOff > 0) return EmergencyResult::CoolingOff;  // already counting down
  const int64_t now = trustedtime::trustedNow();
  if (now == 0) return EmergencyResult::NoClock;
  const int64_t endTime = now + static_cast<int64_t>(hours) * 3600;
  if (!saveCoolOff(endTime)) return EmergencyResult::Failed;
  s.coolOff = endTime;
  publish();
  return EmergencyResult::CoolingOff;
}

int64_t coolOffEnd() { return state().coolOff; }

bool cancelCoolOff() {
  State& s = state();
  if (s.coolOff == 0) return true;
  if (!saveCoolOff(0)) return false;
  s.coolOff = 0;
  publish();
  return true;
}

EmergencyDelay emergencyDelay() { return loadDelay(); }

bool setEmergencyDelay(const EmergencyDelay delay) { return !hidesOtherBooks() && saveDelay(delay); }

EndReason takeNotice() {
  State& s = state();
  if (!s.noticePending) return EndReason::None;
  s.noticePending = false;
  return takeEndNotice();
}

bool unlockFileGuarded() { return hidesOtherBooks(); }

void describeBook(const std::string& path, std::string& title, std::string& author) {
  title.clear();
  author.clear();
  for (const RecentBook& book : RECENT_BOOKS.getBooks()) {
    if (book.path == path) {
      title = book.title;
      author = book.author;
      break;
    }
  }
  if (title.empty()) {
    struct Reader {
      library::LibraryIndexFile index;
      library::ClixRecord record;
    };
    auto reader = makeUniqueNoThrow<Reader>();
    if (reader && reader->index.open(library::libraryIndexPath())) {
      const uint64_t wanted = library::clixPathHash(path.data(), path.size());
      for (uint16_t ordinal = 0; ordinal < reader->index.bookCount(); ordinal++) {
        uint64_t hash = 0;
        if (!reader->index.readRecord(ordinal, reader->record)) break;
        if (!reader->index.readPathHash(reader->record, hash) || hash != wanted) continue;
        if (!reader->index.readTitle(reader->record, title)) title.clear();
        reader->index.readAuthor(reader->record, author);
        break;
      }
      reader->index.close();
    }
  }
  if (title.empty()) {
    const size_t slash = path.rfind('/');
    title = path.substr(slash == std::string::npos ? 0 : slash + 1);
    const size_t dot = title.rfind('.');
    if (dot != std::string::npos && dot > 0) title.erase(dot);
  }
}

BookCheck describeSlot(const std::string& path, LockSlot& out) {
  // The stored path must fit, or the book could not be found at it again.
  if (path.size() >= sizeof(out.path)) return BookCheck::PathTooLong;
  const std::string docId = KOReaderDocumentId::calculate(path);
  if (!isDocId(docId.c_str())) return BookCheck::Unreadable;
  std::string title;
  std::string author;
  describeBook(path, title, author);
  out = LockSlot{};
  copyText(out.docId, sizeof(out.docId), docId);
  copyText(out.path, sizeof(out.path), path);
  copyText(out.title, sizeof(out.title), title);
  copyText(out.author, sizeof(out.author), author);
  out.fileSize = fileSizeOf(path);
  return BookCheck::Ok;
}

std::string statusLine() {
  Published snapshot;
  {
    std::lock_guard<std::mutex> guard(publishedMutex);
    snapshot = published;
  }
  switch (snapshot.stored) {
    case StoredState::Unlocked:
      return {};
    case StoredState::Damaged:
      return tr(STR_LOCK_DAMAGED_SHORT);
    case StoredState::Active:
      break;
  }
  if (!snapshot.missingTitle.empty()) return std::string(tr(STR_LOCK_MISSING)) + ": " + snapshot.missingTitle;
  if (snapshot.coolOff > 0) return std::string(tr(STR_LOCK_UNLOCKING_AT)) + " " + formatShortTime(snapshot.coolOff);
  if (snapshot.deadline > 0 && trustedtime::trustedNow() == 0) return tr(STR_LOCK_WAITING_CLOCK_SHORT);
  return conditionsText(snapshot.deadline, snapshot.untilFinished, true);
}

}  // namespace forklock

#endif
