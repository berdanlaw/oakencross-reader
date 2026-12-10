#pragma once

#include <cstddef>

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

namespace forkclaude {

// Root CAs that may anchor api.anthropic.com's chain. The network test tries
// each one alone and reports which verify the live chain; only those are then
// trusted for requests that carry the API key.
struct RootCandidate {
  const char* name;
  const char* pem;
};

extern const RootCandidate ROOT_CANDIDATES[];
extern const size_t ROOT_CANDIDATE_COUNT;

}  // namespace forkclaude

#endif
