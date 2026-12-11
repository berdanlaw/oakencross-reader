#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <I18nKeys.h>

#include "ClaudeStream.h"

namespace forkclaude {

// How a request ended, mapped to the messages of spec AC-31.
enum class SendOutcome : uint8_t {
  Ok,
  Cancelled,
  NoKey,
  NoWifi,
  ClockNotSet,
  SecureConnectionFailed,
  KeyRejected,
  RateLimited,
  Busy,
  ApiError,  // HTTP 400 or a stream error: show the API's message
  TimedOut,
  ConnectionLost,  // the answer began but the stream ended early
  OutOfMemory,
};

// Message to show for a failed request (spec AC-31).
StrId outcomeMessage(SendOutcome outcome);

struct SendResult {
  SendOutcome outcome = SendOutcome::Ok;
  int status = 0;
  std::string message;  // the API's error.message, when it sent one
};

// Sends Messages API requests over verified TLS (spec 3.6, 3.7). Blocking.
class ClaudeClient {
 public:
  // Checked about every CANCEL_CHECK_MS while connecting, waiting and
  // receiving, never more often, so it may read input. Return true to cancel.
  using CancelCheck = bool (*)(void* context);
  static constexpr uint32_t CANCEL_CHECK_MS = 25;
  // Called once the request body has gone out and the answer is awaited.
  using Waiting = void (*)(void* context);

  // Waits up to `timeoutMs` for a believable clock; certificates need it.
  static bool waitForClock(uint32_t timeoutMs, CancelCheck cancel, void* context);

  SendResult send(const char* body, size_t length, bool fallbackBeta, StreamParser& parser, CancelCheck cancel,
                  Waiting waiting, void* context);
};

}  // namespace forkclaude

#endif
