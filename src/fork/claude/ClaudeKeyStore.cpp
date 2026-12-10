#include "ClaudeKeyStore.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <Logging.h>
#include <Preferences.h>

#include <cstring>

namespace forkclaude {

namespace {
constexpr char NAMESPACE[] = "claude";
constexpr char KEY_FIELD[] = "apikey";
constexpr size_t MIN_KEY_LENGTH = 20;

bool isKeyChar(const char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}
}  // namespace

bool isValidApiKey(const char* key, const size_t length) {
  if (!key || length < MIN_KEY_LENGTH || length >= API_KEY_CAP) return false;
  for (size_t i = 0; i < length; i++) {
    if (!isKeyChar(key[i])) return false;
  }
  return true;
}

bool saveApiKey(const char* key, const size_t length) {
  if (!isValidApiKey(key, length)) return false;
  char copy[API_KEY_CAP];
  memcpy(copy, key, length);
  copy[length] = '\0';
  Preferences prefs;
  bool ok = prefs.begin(NAMESPACE, /*readOnly=*/false);
  if (ok) {
    ok = prefs.putString(KEY_FIELD, copy) == length;
    prefs.end();
  }
  memset(copy, 0, sizeof(copy));
  if (!ok) LOG_ERR("CLAUDE", "Could not save API key to NVS");
  return ok;
}

bool loadApiKey(char* out, const size_t capacity) {
  if (!out || capacity < API_KEY_CAP) return false;
  out[0] = '\0';
  Preferences prefs;
  if (!prefs.begin(NAMESPACE, /*readOnly=*/true)) return false;
  const bool found = prefs.isKey(KEY_FIELD) && prefs.getString(KEY_FIELD, out, capacity) > 0;
  prefs.end();
  return found && isValidApiKey(out, strlen(out));
}

bool clearApiKey() {
  Preferences prefs;
  if (!prefs.begin(NAMESPACE, /*readOnly=*/false)) {
    LOG_ERR("CLAUDE", "Could not open NVS to clear API key");
    return false;
  }
  // Removing a missing key fails; that still leaves no key stored.
  const bool ok = prefs.remove(KEY_FIELD) || !prefs.isKey(KEY_FIELD);
  prefs.end();
  return ok;
}

bool apiKeySuffix(char (&out)[5]) {
  out[0] = '\0';
  char key[API_KEY_CAP];
  const bool found = loadApiKey(key, sizeof(key));
  if (found) memcpy(out, key + strlen(key) - 4, sizeof(out));
  memset(key, 0, sizeof(key));
  return found;
}

}  // namespace forkclaude

#endif
