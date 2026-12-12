#pragma once

#include <cstddef>
#include <cstdint>

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

// Reading Lock rules with no device dependencies (docs/fork/, spec section 4),
// so the host tests cover them.
namespace forklock {

constexpr uint8_t MAX_SLOTS = 2;
constexpr size_t DOC_ID_CHARS = 32;
constexpr size_t PATH_CAP = 256;
constexpr size_t TITLE_CAP = 96;
constexpr size_t AUTHOR_CAP = 64;
constexpr size_t CODE_DIGITS = 10;
constexpr size_t MAC_BYTES = 32;
constexpr uint32_t FREE_ATTEMPTS = 5;
constexpr uint32_t MAX_WAIT_SECONDS = 60 * 60;

struct LockSlot {
  char docId[DOC_ID_CHARS + 1] = {};  // KOReader partial-MD5 document ID
  char path[PATH_CAP] = {};           // last known path
  char title[TITLE_CAP] = {};
  char author[AUTHOR_CAP] = {};
  uint32_t fileSize = 0;  // narrows the library search for a moved book
  bool finished = false;
};

struct LockRecord {
  uint8_t slotCount = 0;
  bool untilFinished = false;
  int64_t deadline = 0;  // trusted epoch seconds; 0 = no timer
  int64_t createdAt = 0;
  LockSlot slots[MAX_SLOTS];
};

// Why a lock ended. Stored for the one-time message, so the values are pinned.
enum class EndReason : uint8_t { None = 0, Timer = 1, Finished = 2, Code = 3, Emergency = 4 };

// The release condition that is met, if any (spec RL-20, RL-21, RL-26). A
// `now` of 0 means the clock is not trusted: time conditions stay unmet.
EndReason releaseDue(const LockRecord& record, int64_t now, int64_t coolOffEnd);

// Seconds to wait after `failures` wrong codes: none for the first 5, then
// 1 minute, doubling, at most 60 minutes (spec RL-23).
uint32_t waitAfterFailures(uint32_t failures);

// Whether a code attempt may run now (spec RL-23). The wait is measured on the
// trusted clock; `now` of 0 means untrusted, so no attempt once a wait
// applies. A wait earned while the clock was untrusted (nextAllowed 0) starts
// at the first trusted `now`: startWaitAt then holds the new nextAllowed.
enum class AttemptStatus : uint8_t { Ready, Wait, NoClock };
AttemptStatus attemptStatus(uint32_t failures, int64_t nextAllowed, int64_t now, uint32_t& waitSeconds,
                            int64_t& startWaitAt);
// The next allowed attempt time after a failure brings the count to
// `failures`; 0 when no wait applies or the clock is untrusted.
int64_t nextAllowedAfter(uint32_t failures, int64_t now);

// Stricter changes only (spec RL-32, RL-33): a later end for an existing timer.
bool extendAllowed(const LockRecord& record, int64_t newDeadline);
// Only a finished book may be replaced, and not by a book already locked.
enum class ReplaceCheck : uint8_t { Allowed, BadSlot, NotFinished, SameBook };
ReplaceCheck replaceCheck(const LockRecord& record, int slot, const char* newDocId);

// Fixed-size record with a version byte and a CRC-32 (spec RL-41).
constexpr size_t SLOT_BYTES = DOC_ID_CHARS + 4 + 1 + PATH_CAP + TITLE_CAP + AUTHOR_CAP;
constexpr size_t RECORD_BYTES = 6 + 16 + MAX_SLOTS * SLOT_BYTES + 4;
void encodeRecord(const LockRecord& record, uint8_t (&out)[RECORD_BYTES]);
// False for a wrong size, version or checksum, or a record that breaks the
// rules (no slot, a malformed document ID). `out` is unspecified on false.
bool decodeRecord(const uint8_t* data, size_t size, LockRecord& out);

// 32-character lowercase hex, as KOReaderDocumentId produces.
bool isDocId(const char* text);

// Uniform over 0000000000..9999999999 by rejection sampling (spec RL-23).
using RandomSource = uint32_t (*)(void* context);
void generateCode(RandomSource random, void* context, char (&out)[CODE_DIGITS + 1]);
// "123 456 7890"
void groupCode(const char* code, char (&out)[CODE_DIGITS + 3]);
// Exactly 10 digits; spaces and dashes are ignored.
bool parseCode(const char* input, char (&out)[CODE_DIGITS + 1]);
bool equalConstantTime(const uint8_t* a, const uint8_t* b, size_t length);

// "END MY READING LOCK", any case, surrounding whitespace and a UTF-8 byte
// order mark ignored (spec RL-25).
bool unlockPhraseMatches(const char* text, size_t length);

}  // namespace forklock

#endif
