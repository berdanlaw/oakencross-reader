#include "LockStore.h"

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include <CredentialIntegrity.h>
#include <Logging.h>
#include <mbedtls/platform_util.h>
#include <nvs.h>

#include <cstring>
#include <string_view>

namespace forklock {

namespace {

constexpr char NAMESPACE[] = "rlock";
constexpr char KEY_ACTIVE[] = "active";
constexpr char KEY_RECORD[] = "rec";
constexpr char KEY_MAC[] = "mac";
constexpr char KEY_FAILURES[] = "fails";
constexpr char KEY_NEXT[] = "next";
constexpr char KEY_COOL_OFF[] = "cool";
constexpr char KEY_DELAY[] = "delay";
constexpr char KEY_NOTICE[] = "notice";

constexpr size_t MAC_BLOB_BYTES = MAC_BYTES + 4;  // MAC, then its CRC-32

uint32_t crcOf(const uint8_t* data, const size_t length) {
  return credential_integrity::crc32(std::string_view(reinterpret_cast<const char*>(data), length));
}

// The record blob for every load and save; all callers run on the main task.
// Static: 932 bytes kept off the stack.
uint8_t recordBlob[RECORD_BYTES];

// NVS handle, closed on scope exit.
class Handle {
 public:
  explicit Handle(const nvs_open_mode_t mode) { status = nvs_open(NAMESPACE, mode, &handle); }
  ~Handle() {
    if (status == ESP_OK) nvs_close(handle);
  }
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;

  esp_err_t status;
  nvs_handle_t handle = 0;
};

bool commit(const Handle& h) { return nvs_commit(h.handle) == ESP_OK; }

void eraseIfPresent(const Handle& h, const char* key) {
  const esp_err_t err = nvs_erase_key(h.handle, key);
  if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) LOG_ERR("LOCK", "erase %s failed: %d", key, err);
}

}  // namespace

StoredState loadLock(LockRecord& record) {
  Handle h(NVS_READONLY);
  // No namespace yet: no lock was ever started.
  if (h.status == ESP_ERR_NVS_NOT_FOUND) return StoredState::Unlocked;
  if (h.status != ESP_OK) {
    LOG_ERR("LOCK", "open failed: %d", h.status);
    return StoredState::Damaged;
  }
  uint8_t active = 0;
  const esp_err_t activeErr = nvs_get_u8(h.handle, KEY_ACTIVE, &active);
  if (activeErr == ESP_ERR_NVS_NOT_FOUND || (activeErr == ESP_OK && active == 0)) return StoredState::Unlocked;
  if (activeErr != ESP_OK || active != 1) {
    LOG_ERR("LOCK", "active flag unreadable: %d/%u", activeErr, active);
    return StoredState::Damaged;
  }

  size_t size = sizeof(recordBlob);
  if (nvs_get_blob(h.handle, KEY_RECORD, recordBlob, &size) != ESP_OK || !decodeRecord(recordBlob, size, record)) {
    LOG_ERR("LOCK", "lock record damaged");
    return StoredState::Damaged;
  }
  return StoredState::Active;
}

bool loadMac(uint8_t (&mac)[MAC_BYTES]) {
  Handle h(NVS_READONLY);
  if (h.status != ESP_OK) return false;
  uint8_t blob[MAC_BLOB_BYTES];
  size_t size = sizeof(blob);
  if (nvs_get_blob(h.handle, KEY_MAC, blob, &size) != ESP_OK || size != sizeof(blob)) return false;
  uint32_t stored = 0;
  memcpy(&stored, blob + MAC_BYTES, sizeof(stored));
  if (stored != crcOf(blob, MAC_BYTES)) return false;
  memcpy(mac, blob, MAC_BYTES);
  return true;
}

bool startLock(const LockRecord& record, const uint8_t (&mac)[MAC_BYTES]) {
  Handle h(NVS_READWRITE);
  if (h.status != ESP_OK) return false;
  encodeRecord(record, recordBlob);
  uint8_t macBlob[MAC_BLOB_BYTES];
  memcpy(macBlob, mac, MAC_BYTES);
  const uint32_t crc = crcOf(mac, MAC_BYTES);
  memcpy(macBlob + MAC_BYTES, &crc, sizeof(crc));

  eraseIfPresent(h, KEY_NOTICE);
  bool ok = nvs_set_blob(h.handle, KEY_RECORD, recordBlob, sizeof(recordBlob)) == ESP_OK;
  ok = ok && nvs_set_blob(h.handle, KEY_MAC, macBlob, sizeof(macBlob)) == ESP_OK;
  ok = ok && nvs_set_u32(h.handle, KEY_FAILURES, 0) == ESP_OK;
  ok = ok && nvs_set_i64(h.handle, KEY_NEXT, 0) == ESP_OK;
  ok = ok && nvs_set_i64(h.handle, KEY_COOL_OFF, 0) == ESP_OK;
  ok = ok && commit(h);
  // The flag goes last: until it is set, nothing above makes a lock.
  ok = ok && nvs_set_u8(h.handle, KEY_ACTIVE, 1) == ESP_OK && commit(h);
  mbedtls_platform_zeroize(macBlob, sizeof(macBlob));
  if (!ok) LOG_ERR("LOCK", "start failed");
  return ok;
}

bool saveRecord(const LockRecord& record) {
  Handle h(NVS_READWRITE);
  if (h.status != ESP_OK) return false;
  encodeRecord(record, recordBlob);
  const bool ok = nvs_set_blob(h.handle, KEY_RECORD, recordBlob, sizeof(recordBlob)) == ESP_OK && commit(h);
  if (!ok) LOG_ERR("LOCK", "record save failed");
  return ok;
}

Attempts loadAttempts() {
  Attempts attempts;
  Handle h(NVS_READONLY);
  if (h.status != ESP_OK) return attempts;
  nvs_get_u32(h.handle, KEY_FAILURES, &attempts.failures);
  nvs_get_i64(h.handle, KEY_NEXT, &attempts.nextAllowed);
  return attempts;
}

bool saveAttempts(const Attempts& attempts) {
  Handle h(NVS_READWRITE);
  if (h.status != ESP_OK) return false;
  return nvs_set_u32(h.handle, KEY_FAILURES, attempts.failures) == ESP_OK &&
         nvs_set_i64(h.handle, KEY_NEXT, attempts.nextAllowed) == ESP_OK && commit(h);
}

int64_t loadCoolOff() {
  int64_t endTime = 0;
  Handle h(NVS_READONLY);
  if (h.status == ESP_OK) nvs_get_i64(h.handle, KEY_COOL_OFF, &endTime);
  return endTime;
}

bool saveCoolOff(const int64_t endTime) {
  Handle h(NVS_READWRITE);
  return h.status == ESP_OK && nvs_set_i64(h.handle, KEY_COOL_OFF, endTime) == ESP_OK && commit(h);
}

EmergencyDelay loadDelay() {
  uint8_t value = 0;
  Handle h(NVS_READONLY);
  if (h.status == ESP_OK) nvs_get_u8(h.handle, KEY_DELAY, &value);
  switch (static_cast<EmergencyDelay>(value)) {
    case EmergencyDelay::None:
    case EmergencyDelay::OneHour:
    case EmergencyDelay::OneDay:
      return static_cast<EmergencyDelay>(value);
  }
  return EmergencyDelay::None;
}

bool saveDelay(const EmergencyDelay delay) {
  Handle h(NVS_READWRITE);
  return h.status == ESP_OK && nvs_set_u8(h.handle, KEY_DELAY, static_cast<uint8_t>(delay)) == ESP_OK && commit(h);
}

bool endLock(const EndReason reason) {
  Handle h(NVS_READWRITE);
  if (h.status != ESP_OK) return false;
  const bool ok = nvs_set_u8(h.handle, KEY_NOTICE, static_cast<uint8_t>(reason)) == ESP_OK &&
                  nvs_set_u8(h.handle, KEY_ACTIVE, 0) == ESP_OK && commit(h);
  if (!ok) {
    LOG_ERR("LOCK", "end failed");
    return false;
  }
  for (const char* key : {KEY_RECORD, KEY_MAC, KEY_FAILURES, KEY_NEXT, KEY_COOL_OFF}) eraseIfPresent(h, key);
  commit(h);
  return true;
}

bool hasEndNotice() {
  Handle h(NVS_READONLY);
  uint8_t value = 0;
  return h.status == ESP_OK && nvs_get_u8(h.handle, KEY_NOTICE, &value) == ESP_OK;
}

EndReason takeEndNotice() {
  Handle h(NVS_READWRITE);
  if (h.status != ESP_OK) return EndReason::None;
  uint8_t value = 0;
  if (nvs_get_u8(h.handle, KEY_NOTICE, &value) != ESP_OK) return EndReason::None;
  eraseIfPresent(h, KEY_NOTICE);
  commit(h);
  switch (static_cast<EndReason>(value)) {
    case EndReason::Timer:
    case EndReason::Finished:
    case EndReason::Code:
    case EndReason::Emergency:
      return static_cast<EndReason>(value);
    case EndReason::None:
      break;
  }
  return EndReason::None;
}

}  // namespace forklock

#endif
