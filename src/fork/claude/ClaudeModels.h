#pragma once

#include <cstddef>
#include <cstdint>

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include "ClaudeStream.h"

namespace forkclaude {

// Stored in NVS and sent by the /claude page: append new models, never renumber.
enum class ModelChoice : uint8_t { Opus = 0, Sonnet = 1, Haiku = 2, Custom = 255 };
enum class Effort : uint8_t { Low = 0, Medium = 1, High = 2, Count };

// The built-in choices in menu order, then Custom.
extern const ModelChoice MODEL_CHOICES[];
extern const size_t MODEL_CHOICE_COUNT;
bool isModelChoice(int value);

constexpr size_t CUSTOM_MODEL_CAP = 64;

// Model ID sent for a built-in choice; nullptr for Custom.
const char* builtinModelId(ModelChoice choice);
// Short name for the answer footer ("Opus 5.5"), or nullptr for an unknown ID.
const char* modelShortName(const char* modelId);
// Display name of a built-in choice; nullptr for Custom.
const char* choiceName(ModelChoice choice);
// Server-side refusal fallback exists for this model (not for Haiku 5.5).
bool modelHasFallback(const char* modelId);
const char* effortValue(Effort effort);
// Model IDs: letters, digits, '-', '.', '_' and ':' only, 1 to 63 characters.
bool isValidModelId(const char* modelId);

// Estimated cost in billionths of a dollar from a response's usage (spec
// AC-42), priced by the model that served it. False for unknown models.
bool estimateCostNanos(const char* servedModel, const Usage& usage, bool requestedOneHourCache, uint64_t& nanos);

// Dollar amount rounded to cents: "$0.03". `underOneCent` is set when a
// nonzero cost rounds to $0.00, so the caller can say "under $0.01".
void formatCost(uint64_t nanos, char* out, size_t capacity, bool& underOneCent);

}  // namespace forkclaude

#endif
