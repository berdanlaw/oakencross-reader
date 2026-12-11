#pragma once

#include <cstdint>
#include <string>

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include "ClaudeModels.h"

namespace forkclaude {

// Ask Claude settings (spec AC-35), in the same NVS namespace as the API key.
struct ClaudeSettings {
  bool enabled = true;
  ModelChoice model = ModelChoice::Opus;
  char customModel[CUSTOM_MODEL_CAP] = {};
  Effort effort = Effort::Medium;
  bool cacheOneHour = true;
  bool showCost = true;

  // Model ID to request, or nullptr when Custom is chosen with no valid ID.
  const char* modelId() const;
};

ClaudeSettings loadSettings();
bool saveSettings(const ClaudeSettings& settings);

// Month-to-date estimate (spec AC-43). Without a trusted clock the cost is
// added to the month last seen.
void addMonthCost(uint64_t nanos);
uint64_t monthCostNanos();

// "about $0.03", "under $0.01" or "$0.00", for the answer footer and Settings.
std::string costLabel(uint64_t nanos);

}  // namespace forkclaude

#endif
