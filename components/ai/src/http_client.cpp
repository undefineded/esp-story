#include "http_client.h"

#include <cstring>

#include "cJSON.h"
#include "deepseek_ca.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace Ai {
namespace {
constexpr const char* kTag = "ai-http";
constexpr int kSocketTimeoutMs = 5000;

uint32_t elapsedMs(int64_t since_us) {
    return static_cast<uint32_t>((esp_timer_get_time() - since_us) / 1000);
}

void sleepMs(uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms ? ms : 1)); }
}  // namespace

void HttpClient::parseErrorBody(const std::string& body, HttpOutcome& outcome) {
    cJSON* root = cJSON_Parse(body.c_str());
    if (!root) return;
    const cJSON* error = cJSON_GetObjectItemCaseSensitive(root, "error");
    if (cJSON_IsObject(error)) {
        const cJSON* code = cJSON_GetObjectItemCaseSensitive(error, "code");
        const cJSON* message = cJSON_GetObjectItemCaseSensitive(error, "message");
        if (cJSON_IsString(code) && code->valuestring) outcome.error_code = code->valuestring;
        if (cJSON_IsString(message) && message->valuestring) {
            // The server echoes only the masked last 4 characters of a bad key.
            // Keep the message short and never store credentials.
            outcome.error_message.assign(message->valuestring);
            if (outcome.error_message.size() > 200) outcome.error_message.resize(200);
        }
    }
    cJSON_Delete(root);
}

HttpOutcome HttpClient::perform(const HttpRequest& request, const BodySink& on_body) {
    HttpOutcome outcome{};
    const int64_t t_start = esp_timer_get_time();
    esp_http_client_config_t config{};
    config.url = request.url.c_str();
    config.method = (request.method && std::strcmp(request.method, "GET") == 0) ? HTTP_METHOD_GET
                                                                                  : HTTP_METHOD_POST;
    config.timeout_ms = kSocketTimeoutMs;
    config.buffer_size = 2048;
    config.buffer_size_tx = 1024;
    config.cert_pem = kDeepSeekRootCaPem;
    config.skip_cert_common_name_check = false;
    config.disable_auto_redirect = true;
    config.keep_alive_enable = false;
    config.user_agent = "storybox-ai/1.0";

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        outcome.status = Status::NoMemory;
        return outcome;
    }
    auto finish = [&](Status status) {
        outcome.status = status;
        outcome.total_ms = elapsedMs(t_start);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return outcome;
    };
    if (!request.content_type.empty()) {
        esp_http_client_set_header(client, "Content-Type", request.content_type.c_str());
    }
    if (!request.authorization.empty()) {
        esp_http_client_set_header(client, "Authorization", request.authorization.c_str());
    }
    if (!request.accept.empty()) {
        esp_http_client_set_header(client, "Accept", request.accept.c_str());
        }
    if (request.cancel && request.cancel->load()) return finish(Status::Aborted);

    esp_err_t err = esp_http_client_open(client, static_cast<int>(request.body_size));
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "open failed: %s", esp_err_to_name(err));
        return finish(Status::Network);
    }
    std::size_t sent = 0;
    while (sent < request.body_size) {
        if (request.cancel && request.cancel->load()) return finish(Status::Aborted);
        const std::size_t remaining = request.body_size - sent;
        const int chunk = remaining > 4096 ? 4096 : static_cast<int>(remaining);
        const int written = esp_http_client_write(client, request.body + sent, chunk);
        if (written <= 0) {
            ESP_LOGW(kTag, "write failed at %u/%u", static_cast<unsigned>(sent),
                     static_cast<unsigned>(request.body_size));
            return finish(Status::Network);
        }
        sent += static_cast<std::size_t>(written);
    }
    const int64_t content_length = esp_http_client_fetch_headers(client);
    outcome.headers_ms = elapsedMs(t_start);
    outcome.content_length = content_length > 0 ? static_cast<long>(content_length) : -1;
    const int http_status = esp_http_client_get_status_code(client);
    outcome.http_status = http_status;
    if (http_status <= 0) {
        if (request.cancel && request.cancel->load()) return finish(Status::Aborted);
        return finish(elapsedMs(t_start) >= static_cast<uint32_t>(request.first_byte_ms)
                          ? Status::Timeout
                          : Status::Network);
    }
    if (http_status != 200) {
        std::string error_body;
        char buffer[512];
        const int64_t err_start = esp_timer_get_time();
        while (error_body.size() < 2048 && elapsedMs(err_start) < 3000) {
            const int n = esp_http_client_read(client, buffer, sizeof(buffer));
            if (n > 0) {
                error_body.append(buffer, static_cast<std::size_t>(n));
                continue;
            }
            if (esp_http_client_is_complete_data_received(client)) break;
            sleepMs(5);
        }
        parseErrorBody(error_body, outcome);
        ESP_LOGW(kTag, "HTTP %d %s %s", http_status, outcome.error_code.c_str(),
                 outcome.error_message.c_str());
        return finish(statusFromHttp(http_status));
    }

    Status status = Status::Ok;
    bool first_byte = true;
    int64_t last_progress = esp_timer_get_time();
    char buffer[1024];
    while (true) {
        if (request.cancel && request.cancel->load()) {
            status = Status::Aborted;
            break;
        }
        const int n = esp_http_client_read(client, buffer, sizeof(buffer));
        const int64_t now = esp_timer_get_time();
        if (n > 0) {
            if (first_byte) {
                first_byte = false;
                outcome.first_byte_ms = elapsedMs(t_start);
            }
            last_progress = now;
            outcome.body_bytes += static_cast<std::size_t>(n);
            if (on_body && !on_body(buffer, static_cast<std::size_t>(n))) {
                status = (request.cancel && request.cancel->load()) ? Status::Aborted : Status::Aborted;
                break;
            }
            if (request.expect_exact_length && outcome.content_length > 0 &&
                outcome.body_bytes >= static_cast<std::size_t>(outcome.content_length)) {
                status = Status::Ok;
                break;
            }
            continue;
        }
        if (esp_http_client_is_complete_data_received(client)) {
            status = Status::Ok;
            break;
        }
        if (request.cancel && request.cancel->load()) {
            status = Status::Aborted;
            break;
        }
        const uint32_t whole = elapsedMs(t_start);
        const uint32_t idle = elapsedMs(last_progress);
        if (first_byte) {
            if (whole >= request.first_byte_ms) {
                status = Status::Timeout;
                break;
            }
        } else if (idle >= request.idle_ms) {
            status = Status::Timeout;
            break;
        }
        // n == 0 without completion is a socket timeout: retry until the deadline.
        // n < 0 is a transient read error on a connected socket: same policy.
        sleepMs(n < 0 ? 15 : 5);
    }
    if (request.expect_exact_length && outcome.content_length > 0 &&
        outcome.body_bytes < static_cast<std::size_t>(outcome.content_length)) {
        // The peer closed (or went silent) before delivering Content-Length bytes.
        if (status == Status::Ok || status == Status::Timeout) status = Status::Truncated;
    }
    if (status != Status::Ok) {
        ESP_LOGW(kTag, "body stream ended: %s (bytes=%u http=%d)", statusName(status),
                 static_cast<unsigned>(outcome.body_bytes), http_status);
    }
    return finish(status);
}

}  // namespace Ai
