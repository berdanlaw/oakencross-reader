#pragma once

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

namespace forkclaude {

// PEM roots trusted for api.anthropic.com. Requests that carry the API key
// always verify against these, never with setInsecure().
extern const char CLAUDE_ROOT_CAS[];

}  // namespace forkclaude

#endif
