#include "LockCode.h"

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include <DeviceSecret.h>
#include <Logging.h>
#include <esp_random.h>
#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>

#include <cstring>

namespace forklock {

namespace {

constexpr char KEY_CONTEXT[] = "reading-lock-v1";

uint32_t hardwareRandom(void*) { return esp_random(); }

bool hmac(const uint8_t* key, const size_t keyLength, const uint8_t* input, const size_t inputLength,
          uint8_t (&out)[MAC_BYTES]) {
  const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  return info && mbedtls_md_hmac(info, key, keyLength, input, inputLength, out) == 0;
}

}  // namespace

void newCode(char (&code)[CODE_DIGITS + 1]) { generateCode(&hardwareRandom, nullptr, code); }

bool codeMac(const char* code, uint8_t (&mac)[MAC_BYTES]) {
  uint8_t secret[32];
  if (!deviceSecret(secret)) return false;
  uint8_t key[MAC_BYTES];
  const bool ok =
      hmac(secret, sizeof(secret), reinterpret_cast<const uint8_t*>(KEY_CONTEXT), strlen(KEY_CONTEXT), key) &&
      hmac(key, sizeof(key), reinterpret_cast<const uint8_t*>(code), CODE_DIGITS, mac);
  mbedtls_platform_zeroize(secret, sizeof(secret));
  mbedtls_platform_zeroize(key, sizeof(key));
  if (!ok) LOG_ERR("LOCK", "code MAC failed");
  return ok;
}

}  // namespace forklock

#endif
