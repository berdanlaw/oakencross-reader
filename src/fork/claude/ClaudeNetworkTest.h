#pragma once

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

namespace forkclaude {

// One finished result line. Summary lines are shown on screen; every line goes
// to the serial log and the results file on the SD card.
using NetworkTestReport = void (*)(void* context, const char* line, bool summary);

// Milestone 1 network test (docs/fork/, section 9). Finds which candidate root
// verifies api.anthropic.com, then times one tiny and three ~600 KB requests to
// the Messages API. Blocking: needs Wi-Fi up and an API key stored. Returns
// true when all four requests answered correctly and the prompt cache worked.
// Replaced by the AC-35 "Test connection" setting in milestones M5 and M6.
bool runNetworkTest(NetworkTestReport report, void* context);

}  // namespace forkclaude

#endif
