#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include "LockStore.h"

// Reading Lock display text. Reads only strings and settings, so any task may
// call it.
namespace forklock {

// Timer and extension choices (spec RL-2): 1 hour to 30 days.
constexpr uint32_t DURATION_PRESET_HOURS[] = {1, 3, 8, 24, 72, 168, 336, 720};
constexpr size_t DURATION_PRESETS = sizeof(DURATION_PRESET_HOURS) / sizeof(DURATION_PRESET_HOURS[0]);

// "Fri Dec 11, 6:00 PM", following the clock format setting.
std::string formatTime(int64_t epoch);
// "Dec 11, 6:00 PM": fits the Home header.
std::string formatShortTime(int64_t epoch);
// "1 hour", "3 days"
std::string durationLabel(uint32_t hours);
// "1 hour", "24 hours": the emergency unlock delay setting's names.
const char* delayLabel(EmergencyDelay delay);
uint32_t delayHours(EmergencyDelay delay);

// "Locked until Fri Dec 11, 6:00 PM or you finish". `brief` gives the Home
// header form: "Until Dec 11, 6:00 PM or finished".
std::string conditionsText(int64_t deadline, bool untilFinished, bool brief);

}  // namespace forklock

#endif
