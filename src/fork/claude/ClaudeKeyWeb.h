#pragma once

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

class WebServer;

// Web page and endpoints for entering the Claude API key. The key is
// write-only: responses carry at most its last four characters.
namespace forkclaude {

void handleKeyPage(WebServer& server);
void handleGetKeyStatus(WebServer& server);
void handlePostKey(WebServer& server);
void handleDeleteKey(WebServer& server);

}  // namespace forkclaude

#endif
