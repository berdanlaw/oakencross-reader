#include "ClaudeKeyWeb.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <ArduinoJson.h>
#include <Logging.h>
#include <WebServer.h>

#include <cstring>

#include "ClaudeKeyStore.h"

namespace forkclaude {

namespace {

constexpr char KEY_PAGE_HTML[] = R"HTML(<!DOCTYPE html>
<html>
<head>
  <meta charset="UTF-8" />
  <meta name="viewport" content="width=device-width, initial-scale=1.0" />
  <title>Claude API key - CrossPoint Reader</title>
  <link rel="stylesheet" href="/assets/web.css" />
</head>
<body class="web-ui">
<main class="page-content">
  <div class="card">
    <h2>Claude API key</h2>
    <p id="status">Checking...</p>
    <p><input type="password" id="key" autocomplete="off" spellcheck="false" placeholder="sk-ant-..." style="width:100%" /></p>
    <p><button onclick="saveKey()">Save key</button> <button onclick="removeKey()">Remove key</button></p>
    <p>The key is kept in the reader's internal memory, never on the SD card. Only its last four characters are shown.</p>
  </div>
</main>
<script>
  async function refresh() {
    const status = document.getElementById('status');
    try {
      const r = await fetch('/api/claude/key');
      const j = await r.json();
      status.textContent = j.set ? 'Key saved (ends in ' + j.suffix + ').' : 'No key saved.';
    } catch (e) {
      status.textContent = 'Could not read key status.';
    }
  }
  async function saveKey() {
    const field = document.getElementById('key');
    const key = field.value.trim();
    if (!key) return;
    const r = await fetch('/api/claude/key', {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({key: key})
    });
    field.value = '';
    if (!r.ok) alert(await r.text());
    refresh();
  }
  async function removeKey() {
    if (!confirm('Remove the saved key?')) return;
    const r = await fetch('/api/claude/key/delete', {method: 'POST'});
    if (!r.ok) alert(await r.text());
    refresh();
  }
  refresh();
</script>
</body>
</html>
)HTML";

void sendStatus(WebServer& server) {
  char suffix[5];
  const bool set = apiKeySuffix(suffix);
  char json[48];
  snprintf(json, sizeof(json), "{\"set\":%s,\"suffix\":\"%s\"}", set ? "true" : "false", set ? suffix : "");
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", json);
}

}  // namespace

void handleKeyPage(WebServer& server) {
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "text/html", KEY_PAGE_HTML);
}

void handleGetKeyStatus(WebServer& server) { sendStatus(server); }

void handlePostKey(WebServer& server) {
  if (!server.hasArg("plain")) {
    server.send(400, "text/plain", "Missing JSON body");
    return;
  }
  JsonDocument doc;
  if (deserializeJson(doc, server.arg("plain"))) {
    server.send(400, "text/plain", "Invalid JSON");
    return;
  }
  const char* key = doc["key"] | "";
  const size_t length = strlen(key);
  if (!isValidApiKey(key, length)) {
    server.send(400, "text/plain", "That does not look like a Claude API key. Paste the whole key, with no spaces.");
    return;
  }
  if (!saveApiKey(key, length)) {
    server.send(500, "text/plain", "Could not save the key.");
    return;
  }
  LOG_INF("CLAUDE", "API key saved from web page");
  sendStatus(server);
}

void handleDeleteKey(WebServer& server) {
  if (!clearApiKey()) {
    server.send(500, "text/plain", "Could not remove the key.");
    return;
  }
  LOG_INF("CLAUDE", "API key removed from web page");
  sendStatus(server);
}

}  // namespace forkclaude

#endif
