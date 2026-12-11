#include "ClaudeClient.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <ArduinoJson.h>
#include <Logging.h>
#include <Memory.h>
#include <SecureHttpClient.h>
#include <TrustedTime.h>
#include <WiFi.h>

#include <cstring>
#include <ctime>

#include "ClaudeKeyStore.h"
#include "ClaudeRoots.h"
#include "network/WifiPowerSaveGuard.h"
#include "util/TaskWatchdog.h"

namespace forkclaude {

namespace {

constexpr char MESSAGES_URL[] = "https://api.anthropic.com/v1/messages";
constexpr char API_VERSION[] = "2026-10-21";
constexpr char FALLBACK_BETA[] = "server-side-fallback-2026-07-01";
// Spec AC-31: give up after 90 seconds without data.
constexpr uint32_t REQUEST_TIMEOUT_MS = 90000;
constexpr uint32_t RETRY_DELAY_MS = 3000;
constexpr size_t ERROR_BODY_CAP = 2048;
// Certificate dates are checked against time(); a clock before this cannot be right.
constexpr time_t MIN_PLAUSIBLE_TIME = 1764547200;  // 2025-12-01 UTC

bool clockPlausible() { return time(nullptr) >= MIN_PLAUSIBLE_TIME; }

// Waits `ms`, checking for cancel. False when cancelled.
bool pause(const uint32_t ms, const ClaudeClient::CancelCheck cancel, void* context) {
  const uint32_t start = millis();
  while (millis() - start < ms) {
    if (cancel && cancel(context)) return false;
    resetTaskWatchdogIfSubscribed();
    delay(ClaudeClient::CANCEL_CHECK_MS);
  }
  return true;
}

}  // namespace

StrId outcomeMessage(const SendOutcome outcome) {
  switch (outcome) {
    case SendOutcome::NoKey:
      return StrId::STR_CLAUDE_NO_KEY;
    case SendOutcome::NoWifi:
      return StrId::STR_CLAUDE_NO_WIFI;
    case SendOutcome::ClockNotSet:
      return StrId::STR_CLAUDE_CLOCK;
    case SendOutcome::SecureConnectionFailed:
      return StrId::STR_CLAUDE_TLS_FAILED;
    case SendOutcome::KeyRejected:
      return StrId::STR_CLAUDE_KEY_REJECTED;
    case SendOutcome::RateLimited:
      return StrId::STR_CLAUDE_RATE_LIMITED;
    case SendOutcome::Busy:
      return StrId::STR_CLAUDE_BUSY;
    case SendOutcome::TimedOut:
      return StrId::STR_CLAUDE_TIMED_OUT;
    case SendOutcome::ConnectionLost:
      return StrId::STR_CLAUDE_CONNECTION_LOST;
    case SendOutcome::OutOfMemory:
      return StrId::STR_MEMORY_ERROR;
    default:
      return StrId::STR_CLAUDE_API_ERROR;
  }
}

bool ClaudeClient::waitForClock(const uint32_t timeoutMs, const CancelCheck cancel, void* context) {
  if (clockPlausible()) return true;
  trustedtime::startSync();
  const uint32_t start = millis();
  while (!clockPlausible()) {
    if (millis() - start >= timeoutMs || (cancel && cancel(context))) return false;
    resetTaskWatchdogIfSubscribed();
    delay(ClaudeClient::CANCEL_CHECK_MS);
  }
  return true;
}

SendResult ClaudeClient::send(const char* body, const size_t length, const bool fallbackBeta, StreamParser& parser,
                              const CancelCheck cancel, const Waiting waiting, void* context) {
  SendResult result;
  if (WiFi.status() != WL_CONNECTED) {
    result.outcome = SendOutcome::NoWifi;
    return result;
  }
  if (!clockPlausible()) {
    result.outcome = SendOutcome::ClockNotSet;
    return result;
  }
  char apiKey[API_KEY_CAP] = {};
  if (!loadApiKey(apiKey, sizeof(apiKey))) {
    result.outcome = SendOutcome::NoKey;
    return result;
  }
  auto errorBody = makeUniqueNoThrow<char[]>(ERROR_BODY_CAP);
  if (!errorBody) {
    memset(apiKey, 0, sizeof(apiKey));
    result.outcome = SendOutcome::OutOfMemory;
    return result;
  }

  // Modem sleep stalls large uploads.
  WifiPowerSaveGuard powerSaveOff;
  bool cancelled = false;
  bool sending = false;
  uint32_t lastCancelCheckMs = 0;
  const freeink::SecureHttpClient::AbortCallback onPoll = [&]() {
    resetTaskWatchdogIfSubscribed();
    if (sending) {
      // The SDK polls only after the in-memory body is written.
      sending = false;
      if (waiting) waiting(context);
    }
    // The SDK polls once per response-header byte; reading input that often
    // stalled a request for most of a minute on the Picco. Touch needs a
    // sample every few tens of milliseconds to see taps and edge swipes.
    if (!cancelled && cancel && millis() - lastCancelCheckMs >= CANCEL_CHECK_MS) {
      cancelled = cancel(context);
      lastCancelCheckMs = millis();  // after the check: a slow read must not repeat at once
    }
    return cancelled;
  };

  for (int attempt = 0; attempt < 2; ++attempt) {
    auto http = makeUniqueNoThrow<freeink::SecureHttpClient>();
    if (!http) {
      result.outcome = SendOutcome::OutOfMemory;
      break;
    }
    http->setCACert(CLAUDE_ROOT_CAS);
    http->setTimeout(REQUEST_TIMEOUT_MS);
    // A fresh connection per request: on a reused one the SDK resends the
    // whole body once when no status line arrives, which bills twice (AC-32).
    http->setReuse(false);
    http->setUserAgent("CrossPoint-Oakencross/" CROSSPOINT_VERSION);
    if (!http->begin(MESSAGES_URL)) {
      result.outcome = SendOutcome::SecureConnectionFailed;
      break;
    }

    const uint32_t startMs = millis();
    if (!http->connect(onPoll)) {
      if (cancelled) {
        result.outcome = SendOutcome::Cancelled;
      } else if (WiFi.status() != WL_CONNECTED) {
        result.outcome = SendOutcome::NoWifi;
      } else {
        LOG_ERR("CLAUDE", "TLS connection to api.anthropic.com failed after %u ms",
                static_cast<unsigned>(millis() - startMs));
        result.outcome = SendOutcome::SecureConnectionFailed;
      }
      break;
    }
    http->addHeader("Content-Type", "application/json");
    http->addHeader("x-api-key", apiKey);
    http->addHeader("anthropic-version", API_VERSION);
    if (fallbackBeta) http->addHeader("anthropic-beta", FALLBACK_BETA);

    size_t errorLength = 0;
    errorBody[0] = '\0';
    uint32_t firstByteMs = 0;
    uint32_t lastByteMs = 0;
    const freeink::SecureHttpClient::DataCallback onData = [&](const uint8_t* data, const size_t n) {
      if (!firstByteMs) firstByteMs = millis();
      lastByteMs = millis();
      if (http->getStatus() == 200) {
        parser.feed(reinterpret_cast<const char*>(data), n);
      } else {
        for (size_t i = 0; i < n && errorLength + 1 < ERROR_BODY_CAP; i++) errorBody[errorLength++] = data[i];
        errorBody[errorLength] = '\0';
      }
      return true;
    };

    sending = true;
    const int status = http->sendRequest("POST", reinterpret_cast<const uint8_t*>(body), length, onData, onPoll);
    sending = false;
    const bool complete = http->responseComplete();
    http.reset();
    result.status = status;
    if (status == 200) parser.finish();

    const Usage& usage = parser.usage();
    LOG_INF("CLAUDE",
            "Request %u bytes: HTTP %d, first byte %u ms, total %u ms; model %s, stop %s; input %u, cache write %u, "
            "cache read %u, output %u",
            static_cast<unsigned>(length), status, static_cast<unsigned>(firstByteMs ? firstByteMs - startMs : 0),
            static_cast<unsigned>(millis() - startMs), parser.model().c_str(), parser.stopReason().c_str(),
            static_cast<unsigned>(usage.input), static_cast<unsigned>(usage.cacheWrite),
            static_cast<unsigned>(usage.cacheRead), static_cast<unsigned>(usage.output));

    if (cancelled) {
      result.outcome = SendOutcome::Cancelled;
      break;
    }
    if (status == 200) {
      if (!parser.errorType().empty()) {
        result.message = parser.errorMessage();
        result.outcome = parser.errorType() == "overloaded_error" ? SendOutcome::Busy : SendOutcome::ApiError;
      } else if (!parser.stopped() && !complete) {
        // The answer started but the stream ended early: a 90-second silence
        // is a timeout (AC-31), anything else a dropped connection.
        if (WiFi.status() != WL_CONNECTED) {
          result.outcome = SendOutcome::NoWifi;
        } else if (millis() - lastByteMs + 1000 >= REQUEST_TIMEOUT_MS) {
          result.outcome = SendOutcome::TimedOut;
        } else {
          result.outcome = SendOutcome::ConnectionLost;
        }
      } else {
        result.outcome = SendOutcome::Ok;
      }
      break;
    }
    if (status <= 0) {
      result.outcome = WiFi.status() == WL_CONNECTED ? SendOutcome::TimedOut : SendOutcome::NoWifi;
      break;
    }
    if (errorLength) {
      JsonDocument doc;
      if (!deserializeJson(doc, errorBody.get())) result.message = doc["error"]["message"] | "";
      LOG_ERR("CLAUDE", "HTTP %d: %s", status, errorBody.get());
    }
    if (status == 401 || status == 403) {
      result.outcome = SendOutcome::KeyRejected;
      break;
    }
    if (status == 429) {
      result.outcome = SendOutcome::RateLimited;
      break;
    }
    if (status >= 500) {
      result.outcome = SendOutcome::Busy;
      // Spec AC-31: one retry after 3 seconds.
      if (attempt == 0 && pause(RETRY_DELAY_MS, cancel, context)) continue;
      if (attempt == 0) result.outcome = SendOutcome::Cancelled;
      break;
    }
    result.outcome = SendOutcome::ApiError;
    break;
  }
  memset(apiKey, 0, sizeof(apiKey));
  return result;
}

}  // namespace forkclaude

#endif
