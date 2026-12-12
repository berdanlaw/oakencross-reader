#include "LockText.h"

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include <I18n.h>

#include <cstdio>
#include <ctime>

#include "CrossPointSettings.h"

namespace forklock {

namespace {

std::string format(const int64_t epoch, const char* dayFormat) {
  const time_t seconds = static_cast<time_t>(epoch);
  struct tm local{};
  if (!localtime_r(&seconds, &local)) return {};
  char day[16];
  strftime(day, sizeof(day), dayFormat, &local);  // the C locale gives English names
  char out[40];
  if (SETTINGS.clockFormat == 1) {
    const int hour = local.tm_hour % 12 == 0 ? 12 : local.tm_hour % 12;
    snprintf(out, sizeof(out), "%s %d, %d:%02d %s", day, local.tm_mday, hour, local.tm_min,
             local.tm_hour >= 12 ? "PM" : "AM");
  } else {
    snprintf(out, sizeof(out), "%s %d, %02d:%02d", day, local.tm_mday, local.tm_hour, local.tm_min);
  }
  return out;
}

}  // namespace

std::string formatTime(const int64_t epoch) { return format(epoch, "%a %b"); }

std::string formatShortTime(const int64_t epoch) { return format(epoch, "%b"); }

std::string durationLabel(const uint32_t hours) {
  if (hours == 1) return tr(STR_LOCK_ONE_HOUR);
  if (hours == 24) return tr(STR_LOCK_ONE_DAY);
  char out[32];
  if (hours % 24 == 0) {
    snprintf(out, sizeof(out), tr(STR_LOCK_DAYS_FORMAT), static_cast<unsigned>(hours / 24));
  } else {
    snprintf(out, sizeof(out), tr(STR_LOCK_HOURS_FORMAT), static_cast<unsigned>(hours));
  }
  return out;
}

const char* delayLabel(const EmergencyDelay delay) {
  switch (delay) {
    case EmergencyDelay::None:
      return tr(STR_NONE_OPT);
    case EmergencyDelay::OneHour:
      return tr(STR_LOCK_ONE_HOUR);
    case EmergencyDelay::OneDay:
      return tr(STR_LOCK_DELAY_DAY);
  }
  return "";
}

uint32_t delayHours(const EmergencyDelay delay) {
  switch (delay) {
    case EmergencyDelay::None:
      return 0;
    case EmergencyDelay::OneHour:
      return 1;
    case EmergencyDelay::OneDay:
      return 24;
  }
  return 0;
}

std::string conditionsText(const int64_t deadline, const bool untilFinished, const bool brief) {
  if (deadline > 0) {
    if (brief && untilFinished) {
      return std::string(tr(STR_LOCK_UNTIL_SHORT)) + " " + formatShortTime(deadline) + " " + tr(STR_LOCK_OR_FINISHED);
    }
    std::string line =
        std::string(tr(STR_LOCK_UNTIL)) + " " + (brief ? formatShortTime(deadline) : formatTime(deadline));
    if (untilFinished) line += std::string(" ") + tr(STR_LOCK_OR_FINISH);
    return line;
  }
  if (untilFinished) return tr(STR_LOCK_UNTIL_FINISH);
  return brief ? tr(STR_LOCK_LOCKED) : tr(STR_LOCK_CODE_ONLY);
}

}  // namespace forklock

#endif
