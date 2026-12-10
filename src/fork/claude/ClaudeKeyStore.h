#pragma once

#include <cstddef>

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

// Claude API key in NVS (internal flash), never on the SD card, so USB drive
// mode and the web file manager cannot reach it.
namespace forkclaude {

// Buffer size for a loaded key, including the terminator.
constexpr size_t API_KEY_CAP = 200;

// Letters, digits, '-' and '_' (the characters of Anthropic keys), 20 to
// API_KEY_CAP - 1 of them.
bool isValidApiKey(const char* key, size_t length);
bool saveApiKey(const char* key, size_t length);
// False when no key is stored. The caller wipes `out` after use.
bool loadApiKey(char* out, size_t capacity);
bool clearApiKey();
// Last four characters of the stored key, for status text. False when none.
bool apiKeySuffix(char (&out)[5]);

}  // namespace forkclaude

#endif
