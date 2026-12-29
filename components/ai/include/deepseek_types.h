#pragma once
#include <cstdint>
#include <string>

#include "ai_config.h"

namespace Ai {

// Snapshot of the active configuration needed by the HTTP clients. Built by the
// app from AiConfig so no client holds a reference into config storage.
struct DeepSeekConfig {
    std::string base_url = kDefaultBaseUrl;
    std::string api_key;
    std::string model = kDefaultModel;
    std::string voice = kDefaultVoice;
    uint8_t flags = kDefaultFlags;
};

inline std::string joinUrl(const std::string& base, const char* path) {
    std::string url = base;
    while (!url.empty() && url.back() == '/') url.pop_back();
    if (path && path[0] == '/') url += path;
    else {
        url += '/';
        if (path) url += path;
    }
    return url;
}

inline std::string bearer(const std::string& key) { return "Bearer " + key; }

}  // namespace Ai
