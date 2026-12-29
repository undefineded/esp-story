#pragma once
#include <cstdint>
#include <string>

namespace Ai {

// User-facing Chinese short messages for each failure class. Pages show these
// directly; no key or raw server message ever passes through here.
enum class Status : uint8_t {
    Ok = 0,
    NoKey,
    Network,
    Timeout,
    Auth,
    Balance,
    BadRequest,
    NotFound,
    RateLimit,
    Busy,
    Server,
    Aborted,
    Truncated,
    Protocol,
    NoMemory,
    Internal,
};

const char* statusName(Status status);
const char* statusUserText(Status status);
Status statusFromHttp(int http_status);
bool statusRetryable(Status status);

}  // namespace Ai
