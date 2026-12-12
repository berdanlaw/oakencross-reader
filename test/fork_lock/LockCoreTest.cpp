#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include "src/fork/lock/LockCore.h"

namespace {

using forklock::EndReason;
using forklock::LockRecord;
using forklock::LockSlot;

constexpr char DOC_A[] = "0123456789abcdef0123456789abcdef";
constexpr char DOC_B[] = "fedcba9876543210fedcba9876543210";
constexpr char DOC_C[] = "00000000000000000000000000000000";

LockSlot slot(const char* docId, const char* title) {
  LockSlot s;
  snprintf(s.docId, sizeof(s.docId), "%s", docId);
  snprintf(s.path, sizeof(s.path), "/Books/%s.epub", title);
  snprintf(s.title, sizeof(s.title), "%s", title);
  snprintf(s.author, sizeof(s.author), "Author of %s", title);
  s.fileSize = 123456;
  return s;
}

LockRecord twoBooks(const bool untilFinished, const int64_t deadline) {
  LockRecord r;
  r.slotCount = 2;
  r.untilFinished = untilFinished;
  r.deadline = deadline;
  r.createdAt = 1'800'000'000;
  r.slots[0] = slot(DOC_A, "A");
  r.slots[1] = slot(DOC_B, "B");
  return r;
}

// Replays a fixed list of 32-bit draws.
struct Script {
  std::vector<uint32_t> values;
  size_t next = 0;
};
uint32_t scripted(void* context) {
  auto* script = static_cast<Script*>(context);
  return script->values[script->next++ % script->values.size()];
}

// xorshift32: deterministic, good enough to check uniformity.
uint32_t xorshift(void* context) {
  auto* state = static_cast<uint32_t*>(context);
  uint32_t x = *state;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  *state = x;
  return x;
}

TEST(LockRelease, TimerNeedsATrustedClock) {
  const LockRecord r = twoBooks(false, 2'000'000'000);
  EXPECT_EQ(forklock::releaseDue(r, 1'999'999'999, 0), EndReason::None);
  EXPECT_EQ(forklock::releaseDue(r, 2'000'000'000, 0), EndReason::Timer);
  EXPECT_EQ(forklock::releaseDue(r, 2'100'000'000, 0), EndReason::Timer);
  // No trusted clock: fail closed.
  EXPECT_EQ(forklock::releaseDue(r, 0, 0), EndReason::None);
}

TEST(LockRelease, UntilFinishedNeedsEverySlot) {
  LockRecord r = twoBooks(true, 0);
  EXPECT_EQ(forklock::releaseDue(r, 1'900'000'000, 0), EndReason::None);
  r.slots[0].finished = true;
  EXPECT_EQ(forklock::releaseDue(r, 1'900'000'000, 0), EndReason::None);
  r.slots[1].finished = true;
  EXPECT_EQ(forklock::releaseDue(r, 0, 0), EndReason::Finished);  // no clock needed
}

// Spec RL-21's example: replacing finished A with C means B and C must finish.
TEST(LockRelease, ReplacedBookMustFinishToo) {
  LockRecord r = twoBooks(true, 0);
  r.slots[0].finished = true;
  r.slots[0] = slot(DOC_C, "C");  // replaced: unfinished
  r.slots[1].finished = true;
  EXPECT_EQ(forklock::releaseDue(r, 1'900'000'000, 0), EndReason::None);
  r.slots[0].finished = true;
  EXPECT_EQ(forklock::releaseDue(r, 1'900'000'000, 0), EndReason::Finished);
}

TEST(LockRelease, FinishedBookIsNotNeededWithoutUntilFinished) {
  LockRecord r = twoBooks(false, 0);
  r.slots[0].finished = true;
  r.slots[1].finished = true;
  EXPECT_EQ(forklock::releaseDue(r, 1'900'000'000, 0), EndReason::None);
}

TEST(LockRelease, CodeOnlyLockNeverEndsByItself) {
  const LockRecord r = twoBooks(false, 0);
  EXPECT_EQ(forklock::releaseDue(r, 4'000'000'000, 0), EndReason::None);
}

TEST(LockRelease, EmergencyCoolingOff) {
  const LockRecord r = twoBooks(false, 0);
  EXPECT_EQ(forklock::releaseDue(r, 1'000, 2'000), EndReason::None);
  EXPECT_EQ(forklock::releaseDue(r, 2'000, 2'000), EndReason::Emergency);
  EXPECT_EQ(forklock::releaseDue(r, 0, 2'000), EndReason::None);
}

TEST(LockRateLimit, FiveFreeThenDoublingToAnHour) {
  for (uint32_t failures = 0; failures < 5; failures++) EXPECT_EQ(forklock::waitAfterFailures(failures), 0u);
  EXPECT_EQ(forklock::waitAfterFailures(5), 60u);
  EXPECT_EQ(forklock::waitAfterFailures(6), 120u);
  EXPECT_EQ(forklock::waitAfterFailures(7), 240u);
  EXPECT_EQ(forklock::waitAfterFailures(10), 1920u);
  EXPECT_EQ(forklock::waitAfterFailures(11), 3600u);
  EXPECT_EQ(forklock::waitAfterFailures(40), 3600u);
  EXPECT_EQ(forklock::waitAfterFailures(UINT32_MAX), 3600u);
}

TEST(LockRateLimit, AttemptGate) {
  uint32_t wait = 0;
  int64_t startAt = 0;
  // Four failures: no wait, clock or not.
  EXPECT_EQ(forklock::attemptStatus(4, 0, 0, wait, startAt), forklock::AttemptStatus::Ready);
  // Five failures: the wait is enforced on the trusted clock.
  EXPECT_EQ(forklock::attemptStatus(5, 1'000'060, 1'000'000, wait, startAt), forklock::AttemptStatus::Wait);
  EXPECT_EQ(wait, 60u);
  EXPECT_EQ(startAt, 0);
  EXPECT_EQ(forklock::attemptStatus(5, 1'000'060, 1'000'060, wait, startAt), forklock::AttemptStatus::Ready);
  // No trusted clock once a wait applies: fail closed.
  EXPECT_EQ(forklock::attemptStatus(5, 1'000'060, 0, wait, startAt), forklock::AttemptStatus::NoClock);
  // A wait earned without a clock starts when the clock is back.
  EXPECT_EQ(forklock::attemptStatus(6, 0, 2'000'000, wait, startAt), forklock::AttemptStatus::Wait);
  EXPECT_EQ(wait, 120u);
  EXPECT_EQ(startAt, 2'000'120);
}

TEST(LockRateLimit, NextAllowedAfterFailure) {
  EXPECT_EQ(forklock::nextAllowedAfter(4, 1'000'000), 0);
  EXPECT_EQ(forklock::nextAllowedAfter(5, 1'000'000), 1'000'060);
  EXPECT_EQ(forklock::nextAllowedAfter(11, 1'000'000), 1'003'600);
  EXPECT_EQ(forklock::nextAllowedAfter(5, 0), 0);  // untrusted: the gate starts the wait later
}

// Spec RL-33: only stricter changes.
TEST(LockChanges, ExtendOnlyLater) {
  const LockRecord timed = twoBooks(false, 2'000'000'000);
  EXPECT_TRUE(forklock::extendAllowed(timed, 2'000'003'600));
  EXPECT_FALSE(forklock::extendAllowed(timed, 2'000'000'000));
  EXPECT_FALSE(forklock::extendAllowed(timed, 1'999'999'999));
  const LockRecord untimed = twoBooks(true, 0);
  EXPECT_FALSE(forklock::extendAllowed(untimed, 2'000'000'000));
}

// Spec RL-30 to RL-32: only a finished book, and not by a locked one.
TEST(LockChanges, ReplaceRules) {
  LockRecord r = twoBooks(true, 0);
  EXPECT_EQ(forklock::replaceCheck(r, 0, DOC_C), forklock::ReplaceCheck::NotFinished);
  r.slots[0].finished = true;
  EXPECT_EQ(forklock::replaceCheck(r, 0, DOC_C), forklock::ReplaceCheck::Allowed);
  EXPECT_EQ(forklock::replaceCheck(r, 0, DOC_B), forklock::ReplaceCheck::SameBook);
  EXPECT_EQ(forklock::replaceCheck(r, 0, DOC_A), forklock::ReplaceCheck::SameBook);
  EXPECT_EQ(forklock::replaceCheck(r, 2, DOC_C), forklock::ReplaceCheck::BadSlot);
  EXPECT_EQ(forklock::replaceCheck(r, -1, DOC_C), forklock::ReplaceCheck::BadSlot);
  r.slotCount = 1;
  EXPECT_EQ(forklock::replaceCheck(r, 1, DOC_C), forklock::ReplaceCheck::BadSlot);
}

TEST(LockRecordCodec, RoundTrip) {
  LockRecord r = twoBooks(true, 2'000'000'000);
  r.slots[1].finished = true;
  uint8_t blob[forklock::RECORD_BYTES];
  forklock::encodeRecord(r, blob);
  LockRecord out;
  ASSERT_TRUE(forklock::decodeRecord(blob, sizeof(blob), out));
  EXPECT_EQ(out.slotCount, 2);
  EXPECT_TRUE(out.untilFinished);
  EXPECT_EQ(out.deadline, 2'000'000'000);
  EXPECT_EQ(out.createdAt, 1'800'000'000);
  EXPECT_STREQ(out.slots[0].docId, DOC_A);
  EXPECT_STREQ(out.slots[1].title, "B");
  EXPECT_STREQ(out.slots[1].author, "Author of B");
  EXPECT_STREQ(out.slots[0].path, "/Books/A.epub");
  EXPECT_EQ(out.slots[0].fileSize, 123456u);
  EXPECT_FALSE(out.slots[0].finished);
  EXPECT_TRUE(out.slots[1].finished);
}

TEST(LockRecordCodec, LongTextIsCutNotOverrun) {
  LockRecord r = twoBooks(false, 0);
  std::string longPath(400, 'x');
  snprintf(r.slots[0].path, sizeof(r.slots[0].path), "%s", longPath.c_str());
  uint8_t blob[forklock::RECORD_BYTES];
  forklock::encodeRecord(r, blob);
  LockRecord out;
  ASSERT_TRUE(forklock::decodeRecord(blob, sizeof(blob), out));
  EXPECT_EQ(strlen(out.slots[0].path), forklock::PATH_CAP - 1);
}

// Spec RL-41: anything damaged reads as damaged, never as a valid record.
TEST(LockRecordCodec, RejectsDamage) {
  const LockRecord r = twoBooks(false, 0);
  uint8_t blob[forklock::RECORD_BYTES];
  forklock::encodeRecord(r, blob);
  LockRecord out;
  for (size_t i = 0; i < sizeof(blob); i += 37) {
    uint8_t copy[forklock::RECORD_BYTES];
    memcpy(copy, blob, sizeof(copy));
    copy[i] ^= 0x01;
    EXPECT_FALSE(forklock::decodeRecord(copy, sizeof(copy), out)) << "flipped byte " << i;
  }
  EXPECT_FALSE(forklock::decodeRecord(blob, sizeof(blob) - 1, out));
  EXPECT_FALSE(forklock::decodeRecord(nullptr, sizeof(blob), out));
}

TEST(LockRecordCodec, RejectsRuleBreaks) {
  uint8_t blob[forklock::RECORD_BYTES];
  LockRecord out;

  LockRecord empty = twoBooks(false, 0);
  empty.slotCount = 0;
  forklock::encodeRecord(empty, blob);
  EXPECT_FALSE(forklock::decodeRecord(blob, sizeof(blob), out));

  LockRecord three = twoBooks(false, 0);
  three.slotCount = 3;
  forklock::encodeRecord(three, blob);
  EXPECT_FALSE(forklock::decodeRecord(blob, sizeof(blob), out));

  LockRecord badId = twoBooks(false, 0);
  snprintf(badId.slots[1].docId, sizeof(badId.slots[1].docId), "%s", "NOT-A-DOCUMENT-ID-NOT-A-DOCUMENT");
  forklock::encodeRecord(badId, blob);
  EXPECT_FALSE(forklock::decodeRecord(blob, sizeof(blob), out));

  // One slot: the unused slot's empty ID is fine.
  LockRecord one = twoBooks(false, 0);
  one.slotCount = 1;
  one.slots[1] = LockSlot{};
  forklock::encodeRecord(one, blob);
  EXPECT_TRUE(forklock::decodeRecord(blob, sizeof(blob), out));
  EXPECT_EQ(out.slotCount, 1);
}

TEST(LockDocId, Format) {
  EXPECT_TRUE(forklock::isDocId(DOC_A));
  EXPECT_FALSE(forklock::isDocId("0123456789ABCDEF0123456789ABCDEF"));   // uppercase
  EXPECT_FALSE(forklock::isDocId("0123456789abcdef0123456789abcde"));    // 31
  EXPECT_FALSE(forklock::isDocId("0123456789abcdef0123456789abcdef0"));  // 33
  EXPECT_FALSE(forklock::isDocId(""));
  EXPECT_FALSE(forklock::isDocId(nullptr));
}

TEST(LockCode, RejectionSamplingSkipsOutOfRangeDraws) {
  // First pair: 0x3_FFFFFFFF (> 10^10), rejected. Second pair: 0x0_0000002A = 42.
  Script script{{0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u, 42u}};
  char code[forklock::CODE_DIGITS + 1];
  forklock::generateCode(&scripted, &script, code);
  EXPECT_STREQ(code, "0000000042");
  EXPECT_EQ(script.next, 4u);
}

TEST(LockCode, HighBitsAboveTheDrawAreIgnored) {
  // Only 34 bits are used: 0xFFFFFFFC in the high word adds nothing.
  Script script{{0xFFFFFFFCu, 9999999u}};
  char code[forklock::CODE_DIGITS + 1];
  forklock::generateCode(&scripted, &script, code);
  EXPECT_STREQ(code, "0009999999");
}

TEST(LockCode, DigitsAreRoughlyUniform) {
  uint32_t state = 0x12345678u;
  constexpr int CODES = 20000;
  int counts[forklock::CODE_DIGITS][10] = {};
  char code[forklock::CODE_DIGITS + 1];
  for (int i = 0; i < CODES; i++) {
    forklock::generateCode(&xorshift, &state, code);
    ASSERT_EQ(strlen(code), forklock::CODE_DIGITS);
    for (size_t p = 0; p < forklock::CODE_DIGITS; p++) counts[p][code[p] - '0']++;
  }
  // Each digit at each position: 2000 expected; allow +/- 10% (about 4.7 sigma).
  for (size_t p = 0; p < forklock::CODE_DIGITS; p++) {
    for (int d = 0; d < 10; d++) {
      EXPECT_GT(counts[p][d], 1800) << "position " << p << " digit " << d;
      EXPECT_LT(counts[p][d], 2200) << "position " << p << " digit " << d;
    }
  }
}

TEST(LockCode, GroupAndParse) {
  char grouped[forklock::CODE_DIGITS + 3];
  forklock::groupCode("1234567890", grouped);
  EXPECT_STREQ(grouped, "123 456 7890");

  char code[forklock::CODE_DIGITS + 1];
  EXPECT_TRUE(forklock::parseCode("123 456 7890", code));
  EXPECT_STREQ(code, "1234567890");
  EXPECT_TRUE(forklock::parseCode("123-456-7890", code));
  EXPECT_TRUE(forklock::parseCode("0000000000", code));
  EXPECT_FALSE(forklock::parseCode("123456789", code));
  EXPECT_FALSE(forklock::parseCode("12345678901", code));
  EXPECT_FALSE(forklock::parseCode("12345678o0", code));
  EXPECT_FALSE(forklock::parseCode("", code));
}

TEST(LockCode, ConstantTimeEqual) {
  const uint8_t a[4] = {1, 2, 3, 4};
  const uint8_t b[4] = {1, 2, 3, 4};
  const uint8_t c[4] = {1, 2, 3, 5};
  EXPECT_TRUE(forklock::equalConstantTime(a, b, 4));
  EXPECT_FALSE(forklock::equalConstantTime(a, c, 4));
}

TEST(LockUnlockFile, Phrase) {
  const auto matches = [](const std::string& text) { return forklock::unlockPhraseMatches(text.data(), text.size()); };
  EXPECT_TRUE(matches("END MY READING LOCK"));
  EXPECT_TRUE(matches("end my reading lock"));
  EXPECT_TRUE(matches("  End My Reading Lock\r\n"));
  EXPECT_TRUE(
      matches("\xEF\xBB\xBF"
              "END MY READING LOCK\n"));  // Notepad's byte order mark
  EXPECT_FALSE(matches("END MY READING LOCK NOW"));
  EXPECT_FALSE(matches("END MY  READING LOCK"));
  EXPECT_FALSE(matches("END MY READING"));
  EXPECT_FALSE(matches(""));
}

}  // namespace
