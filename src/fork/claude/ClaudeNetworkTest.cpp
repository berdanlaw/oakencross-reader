#include "ClaudeNetworkTest.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <ArduinoJson.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <SecureClient.h>
#include <SecureHttpClient.h>
#include <TrustedTime.h>
#include <WiFi.h>
#include <esp_random.h>
#include <esp_wifi.h>
#include <strings.h>
#include <wolfssl/error-ssl.h>
#include <wolfssl/ssl.h>
#include <wolfssl/wolfcrypt/error-crypt.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

#include "ClaudeKeyStore.h"
#include "ClaudeRootCandidates.h"
#include "network/WifiPowerSaveGuard.h"

namespace forkclaude {

namespace {

constexpr char HOST[] = "api.anthropic.com";
constexpr uint16_t HTTPS_PORT = 443;
constexpr char MESSAGES_URL[] = "https://api.anthropic.com/v1/messages";
constexpr char API_VERSION[] = "2026-10-21";
constexpr char FALLBACK_BETA[] = "server-side-fallback-2026-07-01";
constexpr char BODY_DIR[] = "/.crosspoint/claude";
constexpr char BODY_PATH[] = "/.crosspoint/claude/m1-body.tmp";

constexpr size_t FILLER_BYTES = 600 * 1024;
constexpr size_t NEEDLE_AT = FILLER_BYTES * 9 / 10;
constexpr uint32_t CLOCK_SYNC_TIMEOUT_MS = 20000;
// Certificate dates are checked against time(); a clock before this cannot be right.
constexpr time_t MIN_PLAUSIBLE_TIME = 1764547200;  // 2025-12-01 UTC
constexpr uint32_t PROBE_TIMEOUT_MS = 15000;
// Spec AC-31: give up after 90 seconds without data.
constexpr uint32_t REQUEST_TIMEOUT_MS = 90000;
// Longest SSE data line kept; signature deltas are the long ones.
constexpr size_t SSE_LINE_CAP = 16 * 1024;
constexpr size_t ERROR_BODY_CAP = 1024;
constexpr size_t WRITE_CHUNK = 4096;

constexpr char TINY_BODY[] =
    R"({"model":"claude-opus-5-5","max_tokens":1024,"stream":true,"output_config":{"effort":"low"},)"
    R"("fallbacks":"default","messages":[{"role":"user","content":)"
    R"("This is a connection test from an e-reader. Reply with the single word: ready"}]})";

// The filler text goes between HEAD and TAIL as one cached block.
constexpr char BIG_BODY_HEAD[] =
    R"({"model":"claude-opus-5-5","max_tokens":2048,"stream":true,"output_config":{"effort":"low"},)"
    R"("fallbacks":"default","system":[{"type":"text","text":"You are answering a connection test from an )"
    R"(e-reader. Answer in one short line."}],"messages":[{"role":"user","content":[{"type":"text","text":")";
constexpr char BIG_BODY_TAIL[] =
    R"(","cache_control":{"type":"ephemeral"}},{"type":"text","text":"What is the code word given in the note )"
    R"(near the end of the text above? Reply with only the code word."}]}]})";

// Plain ASCII words, so the filler needs no JSON escaping.
constexpr const char* FILLER_WORDS[] = {
    "the",     "river", "morning",  "quiet",  "house",  "road",    "window",  "garden", "letter", "evening", "small",
    "old",     "green", "light",    "stone",  "bridge", "village", "winter",  "summer", "walked", "found",   "watched",
    "carried", "said",  "across",   "under",  "before", "after",   "through", "near",   "along",  "slowly",  "again",
    "never",   "often", "children", "friend", "door",   "table",   "bread",   "candle", "field",  "hill",    "rain",
    "wind",    "boat",  "market",   "story",  "book",   "voice",   "sound",   "shadow", "path",   "tree",    "clock",
    "kitchen", "chair", "fire",     "coat",   "bell",   "wall",    "yard",    "sister", "brother"};
constexpr size_t FILLER_WORD_COUNT = sizeof(FILLER_WORDS) / sizeof(FILLER_WORDS[0]);

// None of these appear in FILLER_WORDS.
constexpr const char* NEEDLE_WORDS[] = {"lantern", "harbor",  "violet",  "copper",  "meadow",  "falcon",
                                        "juniper", "saffron", "glacier", "orchard", "thimble", "quartz"};
constexpr size_t NEEDLE_WORD_COUNT = sizeof(NEEDLE_WORDS) / sizeof(NEEDLE_WORDS[0]);

// Measurements for one request/response.
struct Exchange {
  const char* label = "";
  uint32_t startMs = 0;
  uint32_t connectMs = 0;
  uint32_t uploadStartMs = 0;
  uint32_t uploadEndMs = 0;
  uint32_t firstByteMs = 0;
  uint32_t firstTextMs = 0;
  uint32_t endMs = 0;
  int status = 0;
  bool complete = false;
  uint32_t inputTokens = 0;
  uint32_t cacheWriteTokens = 0;
  uint32_t cacheReadTokens = 0;
  uint32_t outputTokens = 0;
  uint16_t longLines = 0;
  uint16_t badLines = 0;
  char model[40] = {};
  char stopReason[24] = {};
  char blockTypes[64] = {};
  char answer[160] = {};
  size_t answerLength = 0;
  char error[160] = {};
};

float seconds(const uint32_t ms) { return static_cast<float>(ms) / 1000.0f; }

uint32_t since(const uint32_t start, const uint32_t end) { return (start && end >= start) ? end - start : 0; }

void appendText(char* out, const size_t capacity, size_t& length, const char* text) {
  for (; *text && length + 1 < capacity; ++text) out[length++] = *text;
  out[length] = '\0';
}

bool containsIgnoringCase(const char* text, const char* word) {
  const size_t length = strlen(word);
  for (; *text; ++text) {
    if (strncasecmp(text, word, length) == 0) return true;
  }
  return false;
}

// Diagnosis of one handshake-only connection to HOST.
struct ProbeResult {
  bool tcpConnected = false;
  bool handshakeOk = false;
  int loadResult = 0;    // wolfSSL_CTX_load_verify_buffer(); 1 means the root loaded
  int error = 0;         // wolfSSL_get_error(), or SOCKET_ERROR_E / MEMORY_E set here
  int verifyError = 0;   // first certificate error the verify callback saw
  int verifyDepth = -1;  // that certificate's position in the server's list; 0 is its own
  uint32_t ms = 0;
};

// Errors that WOLFSSL_ALT_CERT_CHAINS clears never reach this callback.
int onVerify(const int preverify, WOLFSSL_X509_STORE_CTX* store) {
  auto* result = store ? static_cast<ProbeResult*>(store->userCtx) : nullptr;
  if (!preverify && result && result->verifyError == 0) {
    result->verifyError = store->error;
    result->verifyDepth = store->error_depth;
  }
  return preverify;
}

// Same transport bridge as the SDK's SecureClient (wcSend/wcRecv).
int probeSend(WOLFSSL*, char* buf, const int size, void* context) {
  auto* transport = static_cast<WiFiClient*>(context);
  const int n = transport->write(reinterpret_cast<const uint8_t*>(buf), size);
  if (n > 0) return n;
  return transport->connected() ? WOLFSSL_CBIO_ERR_WANT_WRITE : WOLFSSL_CBIO_ERR_CONN_CLOSE;
}

int probeRecv(WOLFSSL*, char* buf, const int size, void* context) {
  auto* transport = static_cast<WiFiClient*>(context);
  if (transport->available() == 0) {
    return transport->connected() ? WOLFSSL_CBIO_ERR_WANT_READ : WOLFSSL_CBIO_ERR_CONN_CLOSE;
  }
  const int n = transport->read(reinterpret_cast<uint8_t*>(buf), size);
  return n > 0 ? n : WOLFSSL_CBIO_ERR_WANT_READ;
}

// Handshake-only connection through the SDK client the requests use, trusting
// only `pem` (nullptr: no verification). This decides whether a root is trusted.
bool sdkHandshake(const char* pem, uint32_t& elapsedMs) {
  auto client = makeUniqueNoThrow<freeink::SecureClient>();
  if (!client) {
    LOG_ERR("CLAUDE", "OOM: SecureClient (%u bytes)", static_cast<unsigned>(sizeof(freeink::SecureClient)));
    return false;
  }
  if (pem) {
    client->setCACert(pem);
  } else {
    client->setInsecure();
  }
  client->setTimeout(PROBE_TIMEOUT_MS);
  const uint32_t start = millis();
  const bool ok = client->connect(HOST, HTTPS_PORT) == 1;
  elapsedMs = millis() - start;
  client->stop();
  return ok;
}

// Explains a failed SecureClient handshake: repeats it with HOST trusting only
// `pem` (nullptr: no verification) and records wolfSSL's error codes, which
// SecureClient logs only to Serial. Nothing is sent after the handshake.
// M1 diagnostic only; delete with this test at M5.
void diagnoseHandshake(const char* pem, ProbeResult& result) {
  result = ProbeResult();
  const uint32_t start = millis();
  WiFiClient transport;
  transport.setConnectionTimeout(PROBE_TIMEOUT_MS);
  if (!transport.connect(HOST, HTTPS_PORT)) {
    result.error = SOCKET_ERROR_E;
    result.ms = millis() - start;
    return;
  }
  result.tcpConnected = true;
  WOLFSSL_CTX* ctx = wolfSSL_CTX_new(wolfSSLv23_client_method());
  WOLFSSL* ssl = nullptr;
  if (!ctx) {
    LOG_ERR("CLAUDE", "wolfSSL_CTX_new failed");
    result.error = MEMORY_E;
  } else {
    if (pem) {
      result.loadResult = wolfSSL_CTX_load_verify_buffer(ctx, reinterpret_cast<const unsigned char*>(pem),
                                                         static_cast<long>(strlen(pem)), WOLFSSL_FILETYPE_PEM);
      wolfSSL_CTX_set_verify(ctx, WOLFSSL_VERIFY_PEER, onVerify);
    } else {
      result.loadResult = WOLFSSL_SUCCESS;
      wolfSSL_CTX_set_verify(ctx, WOLFSSL_VERIFY_NONE, nullptr);
    }
    wolfSSL_SetIORecv(ctx, probeRecv);
    wolfSSL_SetIOSend(ctx, probeSend);
    ssl = wolfSSL_new(ctx);
    if (!ssl) {
      LOG_ERR("CLAUDE", "wolfSSL_new failed");
      result.error = MEMORY_E;
    }
  }
  if (ssl) {
    wolfSSL_SetIOReadCtx(ssl, &transport);
    wolfSSL_SetIOWriteCtx(ssl, &transport);
    wolfSSL_SetCertCbCtx(ssl, &result);
    wolfSSL_UseSNI(ssl, WOLFSSL_SNI_HOST_NAME, HOST, static_cast<unsigned short>(strlen(HOST)));
    if (pem) wolfSSL_check_domain_name(ssl, HOST);
    // Same ClientHello options as SecureClient.
#if defined(WOLFSSL_TLS13) && defined(HAVE_CURVE25519)
    wolfSSL_UseKeyShare(ssl, WOLFSSL_ECC_X25519);
#endif
#ifdef HAVE_MAX_FRAGMENT
    wolfSSL_UseMaxFragment(ssl, WOLFSSL_MFL_2_11);
#endif
    int ret;
    while ((ret = wolfSSL_connect(ssl)) != WOLFSSL_SUCCESS) {
      const int error = wolfSSL_get_error(ssl, ret);
      if (error != WOLFSSL_ERROR_WANT_READ && error != WOLFSSL_ERROR_WANT_WRITE) {
        result.error = error;
        break;
      }
      if (millis() - start >= PROBE_TIMEOUT_MS) {
        result.error = SOCKET_ERROR_E;
        break;
      }
      delay(5);
    }
    result.handshakeOk = ret == WOLFSSL_SUCCESS;
    wolfSSL_free(ssl);
  }
  if (ctx) wolfSSL_CTX_free(ctx);
  transport.stop();
  result.ms = millis() - start;
}

// Names for the wolfSSL codes a certificate check is likely to hit.
const char* errorName(const int code) {
  switch (code) {
    case 0:
      return "";
    case MEMORY_E:
      return "(MEMORY_E, out of memory)";
    case ASN_PARSE_E:
      return "(ASN_PARSE_E, certificate could not be parsed)";
    case ASN_BEFORE_DATE_E:
      return "(ASN_BEFORE_DATE_E, certificate not valid yet: clock?)";
    case ASN_AFTER_DATE_E:
      return "(ASN_AFTER_DATE_E, certificate expired: clock?)";
    case ASN_SIG_OID_E:
      return "(ASN_SIG_OID_E, signature type mismatch)";
    case ASN_SIG_CONFIRM_E:
      return "(ASN_SIG_CONFIRM_E, signature check failed)";
    case ASN_SIG_HASH_E:
      return "(ASN_SIG_HASH_E, signature hash not supported)";
    case ECC_CURVE_OID_E:
      return "(ECC_CURVE_OID_E, curve not supported)";
    case NOT_COMPILED_IN:
      return "(NOT_COMPILED_IN)";
    case ASN_NO_SIGNER_E:
      return "(ASN_NO_SIGNER_E, chain does not lead to this root)";
    case HASH_TYPE_E:
      return "(HASH_TYPE_E, hash not compiled in)";
    case SOCKET_ERROR_E:
      return "(SOCKET_ERROR_E, connection failed or timed out)";
    case SOCKET_PEER_CLOSED_E:
      return "(SOCKET_PEER_CLOSED_E, server closed the connection)";
    case FATAL_ERROR:
      return "(FATAL_ERROR, server sent an alert)";
    case DOMAIN_NAME_MISMATCH:
      return "(DOMAIN_NAME_MISMATCH)";
    case VERIFY_CERT_ERROR:
      return "(VERIFY_CERT_ERROR)";
    default:
      return "";
  }
}

const char* statusMeaning(const int status) {
  if (status <= 0) return "no response (connection failed or timed out)";
  if (status == 401 || status == 403) return "API key rejected";
  if (status == 429) return "too many requests, try again in a minute";
  if (status == 400) return "request rejected";
  if (status >= 500) return "Claude is busy or unavailable";
  return "unexpected status";
}

class NetworkTest {
 public:
  NetworkTest(const NetworkTestReport report, void* context) : report(report), context(context) {}
  ~NetworkTest() {
    http.reset();
    memset(apiKey, 0, sizeof(apiKey));
    if (bodyFile) bodyFile.close();
    Storage.remove(BODY_PATH);
    if (resultsFile) resultsFile.close();
  }

  bool run();
  void finish(const bool passed) {
    say(true, "Result: %s", passed ? "PASS" : "FAIL");
    if (resultsFile) {
      say(true, "Results saved to SD card: %s", resultsPath);
    } else {
      say(true, "Results file could not be created.");
    }
  }

 private:
  NetworkTestReport report;
  void* context;
  char apiKey[API_KEY_CAP] = {};
  char lineOut[256] = {};
  HalFile resultsFile;
  char resultsPath[64] = {};
  HalFile bodyFile;
  size_t bodySize = 0;
  size_t bodyPosition = 0;
  char needle[16] = {};
  std::string trustedRoots;
  std::unique_ptr<freeink::SecureHttpClient> http;
  std::unique_ptr<char[]> sseLine;
  size_t sseLength = 0;
  bool sseOverflow = false;
  char errorBody[ERROR_BODY_CAP] = {};
  size_t errorLength = 0;
  Exchange* current = nullptr;
  uint32_t lastPollMs = 0;
  uint32_t longestGapMs = 0;
  uint32_t longestGapEndMs = 0;
  Exchange tiny;
  Exchange cold;
  Exchange warmFile;
  Exchange warmRam;

  void say(bool summary, const char* format, ...) __attribute__((format(printf, 3, 4)));
  void openResultsFile();
  bool probeRoots();
  bool clockReady();
  void explainFailure(const char* label, const char* pem);
  bool writeBodyFile();
  bool flushChunk(char* chunk, size_t& used);
  bool exchange(Exchange& ex, const uint8_t* payload, size_t length, bool streamFromFile);
  bool onBody(const uint8_t* data, size_t length);
  void handleSseLine();
  void notePoll();
  static size_t readBodyThunk(void* context, size_t offset, uint8_t* data, size_t length);
  size_t readBodyAt(size_t offset, uint8_t* data, size_t length);
  bool reportExchange(const Exchange& ex, bool big, size_t uploadBytes);
};

void NetworkTest::say(const bool summary, const char* format, ...) {
  va_list args;
  va_start(args, format);
  vsnprintf(lineOut, sizeof(lineOut), format, args);
  va_end(args);
  LOG_INF("CLAUDE", "%s", lineOut);
  if (resultsFile) {
    resultsFile.write(lineOut, strlen(lineOut));
    resultsFile.write("\n", 1);
    // Keeps the record if the reader resets or loses power mid-test.
    resultsFile.flush();
  }
  if (report) report(context, lineOut, summary);
}

void NetworkTest::openResultsFile() {
  char path[64] = "/oakencross-m1-results.txt";
  const int64_t now = trustedtime::trustedNow();
  if (now > 0) {
    const time_t t = static_cast<time_t>(now);
    struct tm utc;
    gmtime_r(&t, &utc);
    strftime(path, sizeof(path), "/%Y.%m.%d_oakencross-m1-results.txt", &utc);
  }
  resultsFile = Storage.open(path, O_RDWR | O_CREAT | O_AT_END);
  if (!resultsFile) LOG_ERR("CLAUDE", "Could not open results file %s", path);
  snprintf(resultsPath, sizeof(resultsPath), "%s", path);
}

bool NetworkTest::clockReady() {
  const time_t now = time(nullptr);
  struct tm utc;
  gmtime_r(&now, &utc);
  char stamp[32];
  strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S UTC", &utc);
  say(true, "Clock: %s (certificate dates are checked against this)", stamp);
  if (now < MIN_PLAUSIBLE_TIME) {
    say(true, "The clock is not set. Stopped before certificate checks.");
    say(true, "Sync it in Settings > System > Clock > Sync Clock Now, then try again.");
    return false;
  }
  return true;
}

void NetworkTest::explainFailure(const char* label, const char* pem) {
  ProbeResult result;
  diagnoseHandshake(pem, result);
  if (!result.tcpConnected) {
    say(false, "  %s: TCP connection failed", label);
    return;
  }
  if (pem && result.loadResult != WOLFSSL_SUCCESS) {
    say(false, "  %s: root did not load, code %d %s", label, result.loadResult, errorName(result.loadResult));
  }
  if (result.handshakeOk) {
    say(false, "  %s: repeat handshake connected (the failure did not repeat)", label);
    return;
  }
  say(false, "  %s: handshake error %d %s", label, result.error, errorName(result.error));
  if (result.verifyError == result.error) {
    say(false, "  %s: certificate error %d at depth %d", label, result.verifyError, result.verifyDepth);
  } else if (result.verifyError != 0) {
    say(false, "  %s: certificate error %d %s at depth %d", label, result.verifyError, errorName(result.verifyError),
        result.verifyDepth);
  }
}

bool NetworkTest::probeRoots() {
  uint32_t ms = 0;
  const bool baseline = sdkHandshake(nullptr, ms);
  say(true, "TLS without verification: %s %.2f s", baseline ? "OK" : "FAILED", seconds(ms));
  if (!baseline) {
    explainFailure("No verification", nullptr);
    say(true, "Stopped: no TLS connection to %s.", HOST);
    return false;
  }

  size_t total = 0;
  for (size_t i = 0; i < ROOT_CANDIDATE_COUNT; i++) total += strlen(ROOT_CANDIDATES[i].pem);
  trustedRoots.reserve(total);
  char passed[160] = {};
  size_t passedLength = 0;
  for (size_t i = 0; i < ROOT_CANDIDATE_COUNT; i++) {
    const RootCandidate& root = ROOT_CANDIDATES[i];
    const bool ok = sdkHandshake(root.pem, ms);
    say(false, "Root %s: %s %.2f s", root.name, ok ? "verified" : "not verified", seconds(ms));
    if (!ok) {
      // A timeout means the network stalled; repeating it would only wait again.
      if (ms < PROBE_TIMEOUT_MS) explainFailure(root.name, root.pem);
      continue;
    }
    trustedRoots += root.pem;
    if (passedLength) appendText(passed, sizeof(passed), passedLength, ", ");
    appendText(passed, sizeof(passed), passedLength, root.name);
  }
  if (trustedRoots.empty()) {
    say(true, "No candidate root verified the server.");
    if (resultsFile) say(true, "Per-root error codes are in the results file.");
    say(true, "Stopped before sending the API key.");
    return false;
  }
  say(true, "Verified by: %s", passed);
  return true;
}

bool NetworkTest::flushChunk(char* chunk, size_t& used) {
  if (used == 0) return true;
  const bool ok = bodyFile.write(chunk, used) == used;
  bodySize += used;
  used = 0;
  return ok;
}

bool NetworkTest::writeBodyFile() {
  auto chunk = makeUniqueNoThrow<char[]>(WRITE_CHUNK);
  if (!chunk) {
    LOG_ERR("CLAUDE", "OOM: body write chunk (%u bytes)", static_cast<unsigned>(WRITE_CHUNK));
    return false;
  }
  Storage.ensureDirectoryExists(BODY_DIR);
  bodyFile = Storage.open(BODY_PATH, O_WRITE | O_CREAT | O_TRUNC);
  if (!bodyFile) {
    LOG_ERR("CLAUDE", "Could not create %s", BODY_PATH);
    return false;
  }
  bodySize = 0;
  size_t used = 0;
  bool ok = true;
  const auto put = [&](const char* text, const size_t length) {
    for (size_t i = 0; i < length && ok; i++) {
      chunk[used++] = text[i];
      if (used == WRITE_CHUNK) ok = flushChunk(chunk.get(), used);
    }
  };

  put(BIG_BODY_HEAD, sizeof(BIG_BODY_HEAD) - 1);
  uint32_t state = esp_random() | 1u;
  const auto next = [&state]() {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
  };
  size_t filler = 0;
  bool needlePlaced = false;
  while (ok && filler < FILLER_BYTES) {
    if (!needlePlaced && filler >= NEEDLE_AT) {
      char note[96];
      const int n = snprintf(note, sizeof(note), "Note for the test: the code word is %s.\\n\\n", needle);
      put(note, static_cast<size_t>(n));
      filler += static_cast<size_t>(n);
      needlePlaced = true;
      continue;
    }
    const uint32_t sentences = 4 + next() % 5;
    for (uint32_t s = 0; s < sentences && ok; s++) {
      const uint32_t words = 8 + next() % 8;
      for (uint32_t w = 0; w < words && ok; w++) {
        const char* word = FILLER_WORDS[next() % FILLER_WORD_COUNT];
        const size_t length = strlen(word);
        if (w == 0) {
          const char first = static_cast<char>(word[0] - 'a' + 'A');
          put(&first, 1);
          put(word + 1, length - 1);
        } else {
          put(word, length);
        }
        const char* gap = (w + 1 < words) ? " " : ". ";
        put(gap, strlen(gap));
        filler += length + strlen(gap);
      }
    }
    put("\\n\\n", 4);
    filler += 4;
  }
  put(BIG_BODY_TAIL, sizeof(BIG_BODY_TAIL) - 1);
  if (ok) ok = flushChunk(chunk.get(), used);
  bodyFile.close();
  if (!ok) LOG_ERR("CLAUDE", "Writing %s failed", BODY_PATH);
  return ok;
}

size_t NetworkTest::readBodyThunk(void* context, const size_t offset, uint8_t* data, const size_t length) {
  return static_cast<NetworkTest*>(context)->readBodyAt(offset, data, length);
}

size_t NetworkTest::readBodyAt(const size_t offset, uint8_t* data, const size_t length) {
  if (offset == 0 && current) current->uploadStartMs = millis();
  if (offset != bodyPosition) {
    if (!bodyFile.seek(offset)) return 0;
    bodyPosition = offset;
  }
  const int n = bodyFile.read(data, length);
  if (n <= 0) return 0;
  bodyPosition += static_cast<size_t>(n);
  if (bodyPosition >= bodySize && current) current->uploadEndMs = millis();
  return static_cast<size_t>(n);
}

// Once connected, the SDK polls the abort callback while waiting for the
// response but not while writing an in-memory body, so the longest silence
// after connect() is the upload.
void NetworkTest::notePoll() {
  const uint32_t now = millis();
  if (now - lastPollMs > longestGapMs) {
    longestGapMs = now - lastPollMs;
    longestGapEndMs = now;
  }
  lastPollMs = now;
}

bool NetworkTest::onBody(const uint8_t* data, const size_t length) {
  Exchange& ex = *current;
  if (!ex.firstByteMs) ex.firstByteMs = millis();
  if (http->getStatus() != 200) {
    for (size_t i = 0; i < length && errorLength + 1 < sizeof(errorBody); i++) errorBody[errorLength++] = data[i];
    errorBody[errorLength] = '\0';
    return true;
  }
  for (size_t i = 0; i < length; i++) {
    const char c = static_cast<char>(data[i]);
    if (c == '\n') {
      handleSseLine();
      sseLength = 0;
      sseOverflow = false;
    } else if (sseLength + 1 < SSE_LINE_CAP) {
      sseLine[sseLength++] = c;
    } else {
      sseOverflow = true;
    }
  }
  return true;
}

void NetworkTest::handleSseLine() {
  Exchange& ex = *current;
  if (sseLength && sseLine[sseLength - 1] == '\r') sseLength--;
  if (sseOverflow) {
    ex.longLines++;
    return;
  }
  if (sseLength < 5 || strncmp(sseLine.get(), "data:", 5) != 0) return;
  sseLine[sseLength] = '\0';
  const char* json = sseLine.get() + 5;
  if (*json == ' ') json++;

  JsonDocument doc;
  if (deserializeJson(doc, json)) {
    ex.badLines++;
    return;
  }
  const char* type = doc["type"] | "";
  if (strcmp(type, "message_start") == 0) {
    JsonObjectConst message = doc["message"];
    snprintf(ex.model, sizeof(ex.model), "%s", message["model"] | "");
    JsonObjectConst usage = message["usage"];
    ex.inputTokens = usage["input_tokens"] | 0u;
    ex.cacheWriteTokens = usage["cache_creation_input_tokens"] | 0u;
    ex.cacheReadTokens = usage["cache_read_input_tokens"] | 0u;
  } else if (strcmp(type, "content_block_start") == 0) {
    size_t length = strlen(ex.blockTypes);
    if (length) appendText(ex.blockTypes, sizeof(ex.blockTypes), length, ",");
    appendText(ex.blockTypes, sizeof(ex.blockTypes), length, doc["content_block"]["type"] | "?");
  } else if (strcmp(type, "content_block_delta") == 0) {
    JsonObjectConst delta = doc["delta"];
    if (strcmp(delta["type"] | "", "text_delta") == 0) {
      if (!ex.firstTextMs) ex.firstTextMs = millis();
      appendText(ex.answer, sizeof(ex.answer), ex.answerLength, delta["text"] | "");
    }
  } else if (strcmp(type, "message_delta") == 0) {
    snprintf(ex.stopReason, sizeof(ex.stopReason), "%s", doc["delta"]["stop_reason"] | "");
    JsonObjectConst usage = doc["usage"];
    ex.outputTokens = usage["output_tokens"] | ex.outputTokens;
    ex.inputTokens = usage["input_tokens"] | ex.inputTokens;
    ex.cacheWriteTokens = usage["cache_creation_input_tokens"] | ex.cacheWriteTokens;
    ex.cacheReadTokens = usage["cache_read_input_tokens"] | ex.cacheReadTokens;
  } else if (strcmp(type, "error") == 0) {
    snprintf(ex.error, sizeof(ex.error), "%s: %s", doc["error"]["type"] | "error", doc["error"]["message"] | "");
  }
}

bool NetworkTest::exchange(Exchange& ex, const uint8_t* payload, const size_t length, const bool streamFromFile) {
  if (!http->begin(MESSAGES_URL)) {
    LOG_ERR("CLAUDE", "Bad URL %s", MESSAGES_URL);
    return false;
  }
  const freeink::SecureHttpClient::DataCallback onData = [this](const uint8_t* data, const size_t n) {
    return onBody(data, n);
  };
  const freeink::SecureHttpClient::AbortCallback onPoll = [this]() {
    notePoll();
    return false;
  };

  // Handshake before the request, so the upload timing below excludes it.
  ex.startMs = millis();
  const bool connected = http->connect(onPoll);
  ex.connectMs = millis() - ex.startMs;
  if (!connected) {
    ex.endMs = millis();
    LOG_ERR("CLAUDE", "TLS connect to %s failed", HOST);
    return false;
  }
  http->addHeader("Content-Type", "application/json");
  http->addHeader("x-api-key", apiKey);
  http->addHeader("anthropic-version", API_VERSION);
  http->addHeader("anthropic-beta", FALLBACK_BETA);

  current = &ex;
  sseLength = 0;
  sseOverflow = false;
  errorLength = 0;
  errorBody[0] = '\0';
  // Forces readBodyAt() to seek: the previous upload left the file at its end.
  bodyPosition = SIZE_MAX;
  lastPollMs = millis();
  longestGapMs = 0;
  longestGapEndMs = 0;
  ex.status = streamFromFile ? http->sendRequestStream("POST", length, &readBodyThunk, this, onData, onPoll)
                             : http->sendRequest("POST", payload, length, onData, onPoll);
  ex.endMs = millis();
  ex.complete = http->responseComplete();
  if (!streamFromFile) {
    ex.uploadEndMs = longestGapEndMs;
    ex.uploadStartMs = longestGapEndMs - longestGapMs;
  }
  if (ex.status != 200 && errorLength) {
    JsonDocument doc;
    if (!deserializeJson(doc, errorBody)) {
      snprintf(ex.error, sizeof(ex.error), "%s: %s", doc["error"]["type"] | "error", doc["error"]["message"] | "");
    } else {
      snprintf(ex.error, sizeof(ex.error), "%s", errorBody);
    }
  }
  current = nullptr;
  return ex.status == 200 && ex.complete && ex.error[0] == '\0';
}

bool NetworkTest::reportExchange(const Exchange& ex, const bool big, const size_t uploadBytes) {
  const uint32_t uploadMs = since(ex.uploadStartMs, ex.uploadEndMs);
  const uint32_t afterUpload = ex.uploadEndMs ? ex.uploadEndMs : ex.startMs;
  const HalMemory::HeapStats heap = HalMemory::getInternalHeap();
  say(false,
      "%s: TLS handshake %.2f s; internal heap free %u KB, lowest %u KB, largest block %u KB; loop stack spare %u B",
      ex.label, seconds(ex.connectMs), static_cast<unsigned>(heap.freeBytes / 1024),
      static_cast<unsigned>(heap.minFreeBytes / 1024), static_cast<unsigned>(heap.largestBlockBytes / 1024),
      static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
  if (ex.status != 200) {
    say(true, "%s: HTTP %d after %.1f s, %s", ex.label, ex.status, seconds(since(ex.startMs, ex.endMs)),
        statusMeaning(ex.status));
    if (ex.error[0]) say(true, "  %s", ex.error);
    return false;
  }
  if (ex.error[0]) {
    say(true, "%s: error during reply after %.1f s", ex.label, seconds(since(ex.startMs, ex.endMs)));
    say(true, "  %s", ex.error);
    return false;
  }
  if (big) {
    const float rate = uploadMs ? (static_cast<float>(uploadBytes) / 1024.0f) / seconds(uploadMs) : 0.0f;
    say(true, "%s: upload %.1f s (%.0f KB/s), first text +%.1f s", ex.label, seconds(uploadMs), rate,
        seconds(since(afterUpload, ex.firstTextMs)));
    say(true, "  tokens in %u, cache write %u, cache read %u", static_cast<unsigned>(ex.inputTokens),
        static_cast<unsigned>(ex.cacheWriteTokens), static_cast<unsigned>(ex.cacheReadTokens));
  } else {
    say(true, "%s: HTTP 200, first text %.2f s, total %.2f s", ex.label, seconds(since(ex.startMs, ex.firstTextMs)),
        seconds(since(ex.startMs, ex.endMs)));
  }
  say(false, "  model %s, stop %s, blocks %s, output tokens %u, first byte +%.2f s, total %.1f s", ex.model,
      ex.stopReason, ex.blockTypes, static_cast<unsigned>(ex.outputTokens), seconds(since(afterUpload, ex.firstByteMs)),
      seconds(since(ex.startMs, ex.endMs)));
  if (ex.longLines || ex.badLines) {
    say(false, "  SSE lines over cap %u, unparsed %u", static_cast<unsigned>(ex.longLines),
        static_cast<unsigned>(ex.badLines));
  }
  const char* expected = big ? needle : "ready";
  const bool correct = containsIgnoringCase(ex.answer, expected);
  say(true, "  answer \"%s\" %s", ex.answer, correct ? "(correct)" : "(WRONG)");
  if (!ex.complete) say(true, "  Reply cut off: no data for 90 s, or the connection dropped.");
  return correct && ex.complete;
}

bool NetworkTest::run() {
  // syncNow() can return false after a successful sync (ESP-IDF resets the
  // status on first read), so only the resulting clock is reported.
  trustedtime::syncNow(CLOCK_SYNC_TIMEOUT_MS);
  openResultsFile();
  say(true, "Oakencross M1 network test, firmware %s", CROSSPOINT_VERSION);

  wifi_ps_type_t powerSave = WIFI_PS_NONE;
  esp_wifi_get_ps(&powerSave);
  say(true, "Wi-Fi signal %d dBm, power save %s", static_cast<int>(WiFi.RSSI()),
      powerSave == WIFI_PS_NONE ? "off" : "ON");
  say(true, "Free memory: internal %u KB, PSRAM %u KB",
      static_cast<unsigned>(HalMemory::getInternalHeap().freeBytes / 1024),
      static_cast<unsigned>(HalMemory::getPsramHeap().freeBytes / 1024));

  uint32_t start = millis();
  const bool resolved = freeink::hostResolves(HOST);
  say(true, "DNS %s: %s %u ms", HOST, resolved ? "OK" : "FAILED", static_cast<unsigned>(millis() - start));
  if (!resolved) return false;

  if (!clockReady() || !probeRoots()) return false;

  if (!loadApiKey(apiKey, sizeof(apiKey))) {
    say(true, "No API key saved. Start File Transfer and add /claude to the web address it shows.");
    return false;
  }
  char suffix[5];
  if (apiKeySuffix(suffix)) say(true, "API key ends in %s", suffix);

  http = makeUniqueNoThrow<freeink::SecureHttpClient>();
  sseLine = makeUniqueNoThrow<char[]>(SSE_LINE_CAP);
  if (!http || !sseLine) {
    LOG_ERR("CLAUDE", "OOM: HTTP client or SSE line buffer (%u bytes)", static_cast<unsigned>(SSE_LINE_CAP));
    say(true, "Out of memory.");
    return false;
  }
  // The SDK documents one root, but SecureClient hands the whole buffer to
  // wolfSSL_CTX_load_verify_buffer, which loads every PEM certificate in it.
  http->setCACert(trustedRoots.c_str());
  http->setTimeout(REQUEST_TIMEOUT_MS);
  // A fresh connection per request: on a reused one the SDK resends the whole
  // body once when no status line arrives, which would bill the request twice.
  http->setReuse(false);
  http->setUserAgent("CrossPoint-Oakencross/" CROSSPOINT_VERSION);

  tiny.label = "Tiny request";
  exchange(tiny, reinterpret_cast<const uint8_t*>(TINY_BODY), sizeof(TINY_BODY) - 1, false);
  if (!reportExchange(tiny, false, 0)) return false;

  snprintf(needle, sizeof(needle), "%s", NEEDLE_WORDS[esp_random() % NEEDLE_WORD_COUNT]);
  start = millis();
  if (!writeBodyFile()) {
    say(true, "Could not write the request body to the SD card.");
    return false;
  }
  say(true, "Request body: %u KB written to SD in %.1f s", static_cast<unsigned>(bodySize / 1024),
      seconds(millis() - start));

  bodyFile = Storage.open(BODY_PATH, O_RDONLY);
  if (!bodyFile) {
    LOG_ERR("CLAUDE", "Could not reopen %s", BODY_PATH);
    say(true, "Could not reopen the request body on the SD card.");
    return false;
  }

  cold.label = "Cold, from SD";
  exchange(cold, nullptr, bodySize, true);
  bool passed = reportExchange(cold, true, bodySize);
  if (!passed) return false;

  warmFile.label = "Cached, from SD";
  exchange(warmFile, nullptr, bodySize, true);
  passed = reportExchange(warmFile, true, bodySize) && passed;

  // Same body sent from RAM in one write, to compare with the SDK's 256-byte
  // streamed writes. PSRAM holds it only for this request.
  bool ramSent = false;
  {
    auto copy = HalMemory::allocatePsram(bodySize);
    if (!copy) {
      LOG_ERR("CLAUDE", "OOM: PSRAM body copy (%u bytes)", static_cast<unsigned>(bodySize));
      say(true, "Cached, from RAM: skipped, out of PSRAM");
    } else {
      bodyFile.seek(0);
      const bool loaded = bodyFile.read(copy.get(), bodySize) == static_cast<int>(bodySize);
      if (!loaded) {
        LOG_ERR("CLAUDE", "Reading %s into PSRAM failed", BODY_PATH);
        say(true, "Cached, from RAM: skipped, read failed");
      } else {
        warmRam.label = "Cached, from RAM";
        exchange(warmRam, copy.get(), bodySize, false);
        passed = reportExchange(warmRam, true, bodySize) && passed;
        ramSent = true;
      }
    }
  }

  const bool cacheWorked = cold.cacheWriteTokens + cold.cacheReadTokens > 0 && warmFile.cacheReadTokens > 0;
  say(true, "Cache: %s", cacheWorked ? "working" : "NOT working");
  say(true, "Wi-Fi signal %d dBm, internal heap %u KB at end", static_cast<int>(WiFi.RSSI()),
      static_cast<unsigned>(HalMemory::getInternalHeap().freeBytes / 1024));
  return passed && ramSent && cacheWorked;
}

}  // namespace

bool runNetworkTest(const NetworkTestReport report, void* context) {
  auto test = makeUniqueNoThrow<NetworkTest>(report, context);
  if (!test) {
    LOG_ERR("CLAUDE", "OOM: NetworkTest (%u bytes)", static_cast<unsigned>(sizeof(NetworkTest)));
    return false;
  }
  bool passed = false;
  {
    // Modem sleep adds latency to handshakes and stalls transfers, which
    // would skew every timing this test reports.
    WifiPowerSaveGuard powerSaveOff;
    passed = test->run();
  }
  test->finish(passed);
  LOG_INF("CLAUDE", "M1 network test %s", passed ? "passed" : "failed");
  return passed;
}

}  // namespace forkclaude

#endif
