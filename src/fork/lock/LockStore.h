#pragma once

#include <cstdint>

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include "LockCore.h"

// Reading Lock state in its own NVS namespace, never on the SD card (spec
// RL-40, RL-42). The active flag is written last, so a record that cannot be
// read while the flag is set means damage, not "no lock" (spec RL-41).
namespace forklock {

enum class StoredState : uint8_t { Unlocked, Active, Damaged };

// Stored as a number, so the values are pinned.
enum class EmergencyDelay : uint8_t { None = 0, OneHour = 1, OneDay = 2 };

struct Attempts {
  uint32_t failures = 0;
  int64_t nextAllowed = 0;  // trusted epoch seconds; 0 = no wait
};

StoredState loadLock(LockRecord& record);
bool loadMac(uint8_t (&mac)[MAC_BYTES]);
// Writes the record, code MAC and fresh counters, then the active flag.
bool startLock(const LockRecord& record, const uint8_t (&mac)[MAC_BYTES]);
bool saveRecord(const LockRecord& record);

Attempts loadAttempts();
bool saveAttempts(const Attempts& attempts);

// Emergency unlock cooling-off end (spec RL-26); 0 = none.
int64_t loadCoolOff();
bool saveCoolOff(int64_t endTime);

EmergencyDelay loadDelay();
bool saveDelay(EmergencyDelay delay);

// Clears the active flag, then the rest of the lock, keeping a one-time
// notice of the reason (spec RL-28).
bool endLock(EndReason reason);
// A lock ended and was not reported yet. Read-only.
bool hasEndNotice();
// The reason of a lock that ended and has not been reported yet; clears it.
EndReason takeEndNotice();

}  // namespace forklock

#endif
