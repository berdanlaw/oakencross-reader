#pragma once

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

class WebServer;

// The /claude web page (spec AC-36): the API key and the Ask Claude settings.
// The key is write-only: responses carry at most its last four characters.
namespace forkclaude {

void handleKeyPage(WebServer& server);
void handleGetKeyStatus(WebServer& server);
void handlePostKey(WebServer& server);
void handleDeleteKey(WebServer& server);
void handleGetSettings(WebServer& server);
void handlePostSettings(WebServer& server);

}  // namespace forkclaude

#endif
