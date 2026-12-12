#pragma once

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include "LockCore.h"

// The unlock code (spec RL-23): drawn from the hardware random number
// generator; only HMAC-SHA256(key, code) is stored, with the key derived from
// the device secret.
namespace forklock {

void newCode(char (&code)[CODE_DIGITS + 1]);
bool codeMac(const char* code, uint8_t (&mac)[MAC_BYTES]);

}  // namespace forklock

#endif
