#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

#include "ai_status.h"

namespace Ai {

struct HttpRequest {
    const char* method = "POST";
    std::string url;
    const char* body = nullptr;
    std::size_t body_size = 0;
    std::string content_type;
    std::string authorization;  // "Bearer <key>"
    std::string accept;
    uint32_t first_byte_ms = 10000;  // deadline until first response body byte
    uint32_t idle_ms = 15000;        // max silence after the first byte
    const std::atomic<bool>* cancel = nullptr;
    bool expect_exact_length = false;
};

struct HttpOutcome {
    Status status = Status::Internal;
    int http_status = 0;
    std::size_t body_bytes = 0;
    long content_length = -1;
    uint32_t headers_ms = 0;
    uint32_t first_byte_ms = 0;
    uint32_t total_ms = 0;
    std::string error_code;
    std::string error_message;
};

// HTTPS client pinned to the DigiCert Global Root G2 certificate (see
// deepseek_ca.cpp). Certificate verification is always on; hostname checks are
// never skipped and redirects are never followed. Runs synchronously on the
// caller task; cancellation is polled between reads.
class HttpClient {
public:
    using BodySink = std::function<bool(const char* data, std::size_t len)>;
    HttpOutcome perform(const HttpRequest& request, const BodySink& on_body = nullptr);
    // Parses a {"error":{...}} body into the outcome helper fields.
    static void parseErrorBody(const std::string& body, HttpOutcome& outcome);
};

}  // namespace Ai
