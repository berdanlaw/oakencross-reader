#include "LockCore.h"

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include <CredentialIntegrity.h>

#include <cstring>
#include <string_view>

namespace forklock {

namespace {

constexpr uint8_t MAGIC_0 = 'R';
constexpr uint8_t MAGIC_1 = 'L';
constexpr uint8_t RECORD_VERSION = 1;
constexpr uint64_t CODE_SPACE = 10000000000ULL;  // 10^10
constexpr uint64_t CODE_DRAW_MASK = (1ULL << 34) - 1;
constexpr char PHRASE[] = "END MY READING LOCK";

void putU32(uint8_t* out, const uint32_t value) {
  for (int i = 0; i < 4; i++) out[i] = static_cast<uint8_t>(value >> (8 * i));
}

void putI64(uint8_t* out, const int64_t value) {
  const auto bits = static_cast<uint64_t>(value);
  for (int i = 0; i < 8; i++) out[i] = static_cast<uint8_t>(bits >> (8 * i));
}

uint32_t getU32(const uint8_t* in) {
  uint32_t value = 0;
  for (int i = 0; i < 4; i++) value |= static_cast<uint32_t>(in[i]) << (8 * i);
  return value;
}

int64_t getI64(const uint8_t* in) {
  uint64_t bits = 0;
  for (int i = 0; i < 8; i++) bits |= static_cast<uint64_t>(in[i]) << (8 * i);
  return static_cast<int64_t>(bits);
}

// Fixed-width text field: the string, then zero padding.
void putText(uint8_t* out, const char* text, const size_t width) {
  memset(out, 0, width);
  const size_t length = strnlen(text, width - 1);
  memcpy(out, text, length);
}

void getText(const uint8_t* in, char* out, const size_t width) {
  memcpy(out, in, width);
  out[width - 1] = '\0';
}

uint32_t checksum(const uint8_t* data, const size_t length) {
  return credential_integrity::crc32(std::string_view(reinterpret_cast<const char*>(data), length));
}

bool isSpace(const char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

char upper(const char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; }

}  // namespace

EndReason releaseDue(const LockRecord& record, const int64_t now, const int64_t coolOffEnd) {
  if (record.untilFinished && record.slotCount > 0) {
    bool allFinished = true;
    for (uint8_t i = 0; i < record.slotCount && i < MAX_SLOTS; i++)
      allFinished = allFinished && record.slots[i].finished;
    if (allFinished) return EndReason::Finished;
  }
  if (now <= 0) return EndReason::None;
  if (record.deadline > 0 && now >= record.deadline) return EndReason::Timer;
  if (coolOffEnd > 0 && now >= coolOffEnd) return EndReason::Emergency;
  return EndReason::None;
}

uint32_t waitAfterFailures(const uint32_t failures) {
  if (failures < FREE_ATTEMPTS) return 0;
  const uint32_t doublings = failures - FREE_ATTEMPTS;
  // 60 s << 6 already passes the cap; stop before the shift can overflow.
  if (doublings >= 6) return MAX_WAIT_SECONDS;
  const uint32_t wait = 60U << doublings;
  return wait < MAX_WAIT_SECONDS ? wait : MAX_WAIT_SECONDS;
}

AttemptStatus attemptStatus(const uint32_t failures, const int64_t nextAllowed, const int64_t now,
                            uint32_t& waitSeconds, int64_t& startWaitAt) {
  waitSeconds = 0;
  startWaitAt = 0;
  if (failures < FREE_ATTEMPTS) return AttemptStatus::Ready;
  if (now <= 0) return AttemptStatus::NoClock;
  int64_t allowedAt = nextAllowed;
  if (allowedAt == 0) {
    allowedAt = now + waitAfterFailures(failures);
    startWaitAt = allowedAt;
  }
  if (now >= allowedAt) return AttemptStatus::Ready;
  waitSeconds = static_cast<uint32_t>(allowedAt - now);
  return AttemptStatus::Wait;
}

int64_t nextAllowedAfter(const uint32_t failures, const int64_t now) {
  const uint32_t wait = waitAfterFailures(failures);
  return wait > 0 && now > 0 ? now + wait : 0;
}

bool extendAllowed(const LockRecord& record, const int64_t newDeadline) {
  return record.deadline > 0 && newDeadline > record.deadline;
}

ReplaceCheck replaceCheck(const LockRecord& record, const int slot, const char* newDocId) {
  if (slot < 0 || slot >= record.slotCount || slot >= MAX_SLOTS) return ReplaceCheck::BadSlot;
  if (!record.slots[slot].finished) return ReplaceCheck::NotFinished;
  for (uint8_t i = 0; i < record.slotCount && i < MAX_SLOTS; i++) {
    if (strcmp(record.slots[i].docId, newDocId) == 0) return ReplaceCheck::SameBook;
  }
  return ReplaceCheck::Allowed;
}

void encodeRecord(const LockRecord& record, uint8_t (&out)[RECORD_BYTES]) {
  memset(out, 0, sizeof(out));
  uint8_t* p = out;
  *p++ = MAGIC_0;
  *p++ = MAGIC_1;
  *p++ = RECORD_VERSION;
  *p++ = record.slotCount;
  *p++ = record.untilFinished ? 1 : 0;
  *p++ = 0;  // reserved
  putI64(p, record.deadline);
  p += 8;
  putI64(p, record.createdAt);
  p += 8;
  for (const LockSlot& slot : record.slots) {
    memcpy(p, slot.docId, DOC_ID_CHARS);  // exactly 32 characters; no terminator is stored
    p += DOC_ID_CHARS;
    putU32(p, slot.fileSize);
    p += 4;
    *p++ = slot.finished ? 1 : 0;
    putText(p, slot.path, PATH_CAP);
    p += PATH_CAP;
    putText(p, slot.title, TITLE_CAP);
    p += TITLE_CAP;
    putText(p, slot.author, AUTHOR_CAP);
    p += AUTHOR_CAP;
  }
  putU32(p, checksum(out, RECORD_BYTES - 4));
}

bool decodeRecord(const uint8_t* data, const size_t size, LockRecord& out) {
  if (!data || size != RECORD_BYTES) return false;
  if (data[0] != MAGIC_0 || data[1] != MAGIC_1 || data[2] != RECORD_VERSION) return false;
  if (getU32(data + RECORD_BYTES - 4) != checksum(data, RECORD_BYTES - 4)) return false;

  // Decoded straight into `out` to keep a second 1 KB record off the stack.
  LockRecord& record = out;
  record.slotCount = data[3];
  if (record.slotCount < 1 || record.slotCount > MAX_SLOTS || data[4] > 1) return false;
  record.untilFinished = data[4] == 1;
  record.deadline = getI64(data + 6);
  record.createdAt = getI64(data + 14);
  if (record.deadline < 0) return false;
  const uint8_t* p = data + 22;
  for (uint8_t i = 0; i < MAX_SLOTS; i++) {
    LockSlot& slot = record.slots[i];
    memcpy(slot.docId, p, DOC_ID_CHARS);
    slot.docId[DOC_ID_CHARS] = '\0';
    p += DOC_ID_CHARS;
    slot.fileSize = getU32(p);
    p += 4;
    if (*p > 1) return false;
    slot.finished = *p++ == 1;
    getText(p, slot.path, PATH_CAP);
    p += PATH_CAP;
    getText(p, slot.title, TITLE_CAP);
    p += TITLE_CAP;
    getText(p, slot.author, AUTHOR_CAP);
    p += AUTHOR_CAP;
    if (i < record.slotCount && !isDocId(slot.docId)) return false;
  }
  return true;
}

bool isDocId(const char* text) {
  if (!text) return false;
  for (size_t i = 0; i < DOC_ID_CHARS; i++) {
    const char c = text[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return text[DOC_ID_CHARS] == '\0';
}

void generateCode(const RandomSource random, void* context, char (&out)[CODE_DIGITS + 1]) {
  uint64_t value = 0;
  do {
    const uint64_t high = random(context);
    const uint64_t low = random(context);
    value = ((high << 32) | low) & CODE_DRAW_MASK;
  } while (value >= CODE_SPACE);
  for (size_t i = CODE_DIGITS; i > 0; i--) {
    out[i - 1] = static_cast<char>('0' + value % 10);
    value /= 10;
  }
  out[CODE_DIGITS] = '\0';
}

void groupCode(const char* code, char (&out)[CODE_DIGITS + 3]) {
  size_t o = 0;
  for (size_t i = 0; i < CODE_DIGITS && code[i]; i++) {
    if (i == 3 || i == 6) out[o++] = ' ';
    out[o++] = code[i];
  }
  out[o] = '\0';
}

bool parseCode(const char* input, char (&out)[CODE_DIGITS + 1]) {
  size_t count = 0;
  for (const char* c = input; c && *c; c++) {
    if (*c == ' ' || *c == '-') continue;
    if (*c < '0' || *c > '9' || count == CODE_DIGITS) return false;
    out[count++] = *c;
  }
  out[count] = '\0';
  return count == CODE_DIGITS;
}

bool equalConstantTime(const uint8_t* a, const uint8_t* b, const size_t length) {
  uint8_t diff = 0;
  for (size_t i = 0; i < length; i++) diff |= static_cast<uint8_t>(a[i] ^ b[i]);
  return diff == 0;
}

bool unlockPhraseMatches(const char* text, size_t length) {
  if (!text) return false;
  if (length >= 3 && static_cast<uint8_t>(text[0]) == 0xEF && static_cast<uint8_t>(text[1]) == 0xBB &&
      static_cast<uint8_t>(text[2]) == 0xBF) {
    text += 3;
    length -= 3;
  }
  while (length > 0 && isSpace(text[0])) {
    text++;
    length--;
  }
  while (length > 0 && isSpace(text[length - 1])) length--;
  if (length != sizeof(PHRASE) - 1) return false;
  for (size_t i = 0; i < length; i++) {
    if (upper(text[i]) != PHRASE[i]) return false;
  }
  return true;
}

}  // namespace forklock

#endif
