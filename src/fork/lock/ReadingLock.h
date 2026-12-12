#pragma once

#include <cstdint>
#include <string>
#include <vector>

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include "LockCore.h"
#include "LockStore.h"

struct RecentBook;

// Reading Lock runtime state (docs/fork/, spec section 4). Main task only,
// except hidesOtherBooks(), unlockFileGuarded() and statusLine(), which any
// task may call.
namespace forklock {

// Boot: load the stored lock and apply releases that came due (spec RL-20).
// Call after the SD card and trusted time are up.
void begin();
// Main loop: the once-a-minute release check (spec RL-20).
void tick();
// Checks every release condition now. True when the lock ended.
bool checkRelease();

// A lock is active or damaged: only slot books may be listed or opened.
bool hidesOtherBooks();
bool isDamaged();
const LockRecord& current();

// The central guard (spec RL-10): a book may open only when its document ID
// is in a slot. Remembers the new path when the book moved.
bool mayOpen(const std::string& path);

// Checks each slot book where it was last seen; a missing one is looked for
// once in the recent books and the library index (spec RL-12). Reads the card.
void refreshSlots();
// A slot book is missing and the library index was not rebuilt since the last
// restart other than a wake from sleep, or was marked out of date since. A
// rebuild takes seconds on a large card.
bool needsDeepSearch();
// Rebuilds the library index, then looks for missing slot books again.
void deepSearch();
// Path of a slot's book, or empty when it is missing.
const std::string& slotPath(int slot);
// Slot books for Home, most recently opened first. Call refreshSlots() first.
void homeBooks(std::vector<RecentBook>& out, int maxBooks);

// A book was finished (spec RL-21, RL-30): marks its slot.
void noteFinished(const std::string& docId);
bool isSlotBook(const std::string& docId);
// True for a slot book of the active lock; `finished` is its slot's flag.
bool slotFinished(const std::string& docId, bool& finished);

// Starts a lock with this code (spec RL-2). The record holds the books and
// conditions; creation time and unfinished slots are set here.
bool start(const LockRecord& record, const char* code);

// Whether a code attempt is allowed now (spec RL-23).
AttemptStatus codeAllowed(uint32_t& waitSeconds);
enum class CodeResult : uint8_t { Unlocked, Wrong, Wait, NoClock, Invalid, Failed };
// One code attempt (spec RL-22, RL-23). The attempt counts as a failure
// before the code is checked, so a power cut cannot give a free try.
CodeResult tryCode(const char* input, uint32_t& waitSeconds);

// Stricter changes only (spec RL-32, RL-33).
bool extendTimer(int64_t newDeadline);
enum class BookCheck : uint8_t { Ok, Unreadable, PathTooLong };
enum class ReplaceResult : uint8_t { Replaced, NotFinished, SameBook, Unreadable, PathTooLong, Failed };
ReplaceResult replaceSlot(int slot, const std::string& path);

// /UNLOCK.TXT at boot, which follows every USB drive session (spec RL-25).
// Reads and deletes the file; does nothing without a lock.
enum class UnlockFile : uint8_t { None, Matches, Mismatch };
UnlockFile takeUnlockFile();
enum class EmergencyResult : uint8_t { Ended, CoolingOff, NoClock, Failed };
EmergencyResult confirmEmergency();
int64_t coolOffEnd();
bool cancelCoolOff();
EmergencyDelay emergencyDelay();
bool setEmergencyDelay(EmergencyDelay delay);

// The reason of a lock that ended and was not reported yet; clears it.
EndReason takeNotice();

// The web, WebDAV and plugins may not touch /UNLOCK.TXT while locked (spec
// RL-11, 4.5.4).
bool unlockFileGuarded();

// Title and author for a path: recent books, then the library index, then
// the file name.
void describeBook(const std::string& path, std::string& title, std::string& author);
// A fresh, unfinished slot for the book at path.
BookCheck describeSlot(const std::string& path, LockSlot& out);

// The Home header status line (spec RL-11, RL-12, RL-20, RL-26, RL-41).
std::string statusLine();

}  // namespace forklock

#endif
