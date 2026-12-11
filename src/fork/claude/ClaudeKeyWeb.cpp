#include "ClaudeKeyWeb.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <ArduinoJson.h>
#include <Logging.h>
#include <WebServer.h>

#include <cstring>
#include <string>

#include "ClaudeKeyStore.h"
#include "ClaudeSettings.h"

namespace forkclaude {

namespace {

constexpr char KEY_PAGE_HTML[] = R"HTML(<!DOCTYPE html>
<html>
<head>
  <meta charset="UTF-8" />
  <meta name="viewport" content="width=device-width, initial-scale=1.0" />
  <title>Claude - CrossPoint Reader</title>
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
  <div class="card">
    <h2>Ask Claude settings</h2>
    <p><label><input type="checkbox" id="enabled" /> Show Ask Claude in the reader</label></p>
    <p>Model<br /><select id="model"></select></p>
    <p>Custom model ID (used when Model is Custom)<br />
      <input type="text" id="custom" autocomplete="off" spellcheck="false" maxlength="63" style="width:100%" /></p>
    <p>Effort<br /><select id="effort">
      <option value="0">Low</option><option value="1">Medium</option><option value="2">High</option></select></p>
    <p>Cache length<br /><select id="cache">
      <option value="0">5 minutes</option><option value="1">1 hour</option></select></p>
    <p><label><input type="checkbox" id="showCost" /> Show estimated cost</label></p>
    <p><button onclick="saveSettings()">Save settings</button> <span id="saved"></span></p>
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
  async function loadSettings() {
    try {
      const r = await fetch('/api/claude/settings');
      const j = await r.json();
      const select = document.getElementById('model');
      select.textContent = '';
      for (const m of j.models) {
        const option = document.createElement('option');
        option.value = String(m.value);
        option.textContent = m.name;
        select.appendChild(option);
      }
      document.getElementById('enabled').checked = j.enabled;
      document.getElementById('model').value = String(j.model);
      document.getElementById('custom').value = j.custom;
      document.getElementById('effort').value = String(j.effort);
      document.getElementById('cache').value = j.cache1h ? '1' : '0';
      document.getElementById('showCost').checked = j.showCost;
    } catch (e) {
      document.getElementById('saved').textContent = 'Could not read settings.';
    }
  }
  async function saveSettings() {
    const saved = document.getElementById('saved');
    const r = await fetch('/api/claude/settings', {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({
        enabled: document.getElementById('enabled').checked,
        model: Number(document.getElementById('model').value),
        custom: document.getElementById('custom').value.trim(),
        effort: Number(document.getElementById('effort').value),
        cache1h: document.getElementById('cache').value === '1',
        showCost: document.getElementById('showCost').checked
      })
    });
    saved.textContent = r.ok ? 'Saved.' : await r.text();
    if (r.ok) loadSettings();
  }
  refresh();
  loadSettings();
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

void handleGetSettings(WebServer& server) {
  const ClaudeSettings settings = loadSettings();
  JsonDocument doc;
  doc["enabled"] = settings.enabled;
  doc["model"] = static_cast<int>(settings.model);
  // The page builds its model list from this, so the firmware owns it.
  JsonArray models = doc["models"].to<JsonArray>();
  for (size_t i = 0; i < MODEL_CHOICE_COUNT; i++) {
    JsonObject model = models.add<JsonObject>();
    model["value"] = static_cast<int>(MODEL_CHOICES[i]);
    const char* name = choiceName(MODEL_CHOICES[i]);
    model["name"] = name ? name : "Custom";
  }
  doc["custom"] = settings.customModel;
  doc["effort"] = static_cast<int>(settings.effort);
  doc["cache1h"] = settings.cacheOneHour;
  doc["showCost"] = settings.showCost;
  std::string json;
  serializeJson(doc, json);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", json.c_str());
}

void handlePostSettings(WebServer& server) {
  if (!server.hasArg("plain")) {
    server.send(400, "text/plain", "Missing JSON body");
    return;
  }
  JsonDocument doc;
  if (deserializeJson(doc, server.arg("plain"))) {
    server.send(400, "text/plain", "Invalid JSON");
    return;
  }
  ClaudeSettings settings = loadSettings();
  if (doc["enabled"].is<bool>()) settings.enabled = doc["enabled"].as<bool>();
  if (doc["model"].is<int>()) {
    const int model = doc["model"].as<int>();
    if (!isModelChoice(model)) {
      server.send(400, "text/plain", "Unknown model choice.");
      return;
    }
    settings.model = static_cast<ModelChoice>(model);
  }
  if (doc["custom"].is<const char*>()) {
    const char* custom = doc["custom"].as<const char*>();
    if (*custom && !isValidModelId(custom)) {
      server.send(400, "text/plain", "A model ID uses letters, digits, '-', '.', '_' or ':' only.");
      return;
    }
    snprintf(settings.customModel, sizeof(settings.customModel), "%s", custom);
  }
  if (settings.model == ModelChoice::Custom && !settings.modelId()) {
    server.send(400, "text/plain", "Enter a custom model ID, or choose another model.");
    return;
  }
  if (doc["effort"].is<int>()) {
    const int effort = doc["effort"].as<int>();
    if (effort < 0 || effort >= static_cast<int>(Effort::Count)) {
      server.send(400, "text/plain", "Unknown effort.");
      return;
    }
    settings.effort = static_cast<Effort>(effort);
  }
  if (doc["cache1h"].is<bool>()) settings.cacheOneHour = doc["cache1h"].as<bool>();
  if (doc["showCost"].is<bool>()) settings.showCost = doc["showCost"].as<bool>();
  if (!saveSettings(settings)) {
    server.send(500, "text/plain", "Could not save the settings.");
    return;
  }
  LOG_INF("CLAUDE", "Settings saved from web page");
  handleGetSettings(server);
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
