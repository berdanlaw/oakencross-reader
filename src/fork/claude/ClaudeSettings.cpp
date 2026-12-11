#include "ClaudeSettings.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <I18n.h>
#include <Logging.h>
#include <Preferences.h>
#include <TrustedTime.h>

#include <cstdio>
#include <cstring>
#include <ctime>

namespace forkclaude {

namespace {

constexpr char NAMESPACE[] = "claude";
constexpr char ENABLED[] = "enabled";
constexpr char MODEL[] = "model";
constexpr char CUSTOM[] = "custom";
constexpr char EFFORT[] = "effort";
constexpr char CACHE_HOUR[] = "cache1h";
constexpr char SHOW_COST[] = "showcost";
constexpr char SPENT_MONTH[] = "spentmon";
constexpr char SPENT[] = "spent";

// YYYYMM from the trusted clock, or 0 when the time is not known.
uint32_t currentMonth() {
  const int64_t now = trustedtime::trustedNow();
  if (now <= 0) return 0;
  const time_t t = static_cast<time_t>(now);
  struct tm utc;
  gmtime_r(&t, &utc);
  return static_cast<uint32_t>((utc.tm_year + 1900) * 100 + utc.tm_mon + 1);
}

}  // namespace

const char* ClaudeSettings::modelId() const {
  if (model != ModelChoice::Custom) return builtinModelId(model);
  return isValidModelId(customModel) ? customModel : nullptr;
}

ClaudeSettings loadSettings() {
  ClaudeSettings settings;
  Preferences prefs;
  if (!prefs.begin(NAMESPACE, /*readOnly=*/true)) return settings;  // nothing saved yet
  settings.enabled = prefs.getUChar(ENABLED, 1) != 0;
  const uint8_t model = prefs.getUChar(MODEL, static_cast<uint8_t>(ModelChoice::Opus));
  if (isModelChoice(model)) settings.model = static_cast<ModelChoice>(model);
  if (prefs.isKey(CUSTOM)) prefs.getString(CUSTOM, settings.customModel, sizeof(settings.customModel));
  if (!isValidModelId(settings.customModel)) settings.customModel[0] = '\0';
  const uint8_t effort = prefs.getUChar(EFFORT, static_cast<uint8_t>(Effort::Medium));
  if (effort < static_cast<uint8_t>(Effort::Count)) settings.effort = static_cast<Effort>(effort);
  settings.cacheOneHour = prefs.getUChar(CACHE_HOUR, 1) != 0;
  settings.showCost = prefs.getUChar(SHOW_COST, 1) != 0;
  prefs.end();
  return settings;
}

bool saveSettings(const ClaudeSettings& settings) {
  Preferences prefs;
  if (!prefs.begin(NAMESPACE, /*readOnly=*/false)) {
    LOG_ERR("CLAUDE", "Could not open NVS to save settings");
    return false;
  }
  bool ok = prefs.putUChar(ENABLED, settings.enabled ? 1 : 0) == 1;
  ok = prefs.putUChar(MODEL, static_cast<uint8_t>(settings.model)) == 1 && ok;
  if (isValidModelId(settings.customModel)) {
    ok = prefs.putString(CUSTOM, settings.customModel) == strlen(settings.customModel) && ok;
  } else {
    prefs.remove(CUSTOM);
  }
  ok = prefs.putUChar(EFFORT, static_cast<uint8_t>(settings.effort)) == 1 && ok;
  ok = prefs.putUChar(CACHE_HOUR, settings.cacheOneHour ? 1 : 0) == 1 && ok;
  ok = prefs.putUChar(SHOW_COST, settings.showCost ? 1 : 0) == 1 && ok;
  prefs.end();
  if (!ok) LOG_ERR("CLAUDE", "Saving settings to NVS failed");
  return ok;
}

void addMonthCost(const uint64_t nanos) {
  Preferences prefs;
  if (!prefs.begin(NAMESPACE, /*readOnly=*/false)) return;
  const uint32_t month = currentMonth();
  const uint32_t stored = prefs.getUInt(SPENT_MONTH, 0);
  uint64_t spent = prefs.getULong64(SPENT, 0);
  if (month != 0 && month != stored) {
    spent = 0;
    prefs.putUInt(SPENT_MONTH, month);
  }
  prefs.putULong64(SPENT, spent + nanos);
  prefs.end();
}

uint64_t monthCostNanos() {
  Preferences prefs;
  if (!prefs.begin(NAMESPACE, /*readOnly=*/true)) return 0;
  const uint32_t month = currentMonth();
  const uint32_t stored = prefs.getUInt(SPENT_MONTH, 0);
  const uint64_t spent = (month == 0 || month == stored) ? prefs.getULong64(SPENT, 0) : 0;
  prefs.end();
  return spent;
}

std::string costLabel(const uint64_t nanos) {
  char amount[24];
  bool underOneCent = false;
  formatCost(nanos, amount, sizeof(amount), underOneCent);
  if (underOneCent) return tr(STR_CLAUDE_COST_UNDER_CENT);
  if (nanos == 0) return amount;
  char text[48];
  snprintf(text, sizeof(text), tr(STR_CLAUDE_COST_ABOUT), amount);
  return text;
}

}  // namespace forkclaude

#endif
