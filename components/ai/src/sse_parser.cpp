#include "sse_parser.h"

namespace Ai {

void SseParser::reset() {
    line_.clear();
    done_ = false;
}

bool SseParser::feed(const char* data, std::size_t size,
                     const std::function<void(const std::string&)>& onData) {
    if (!data || !size) return done_;
    line_.append(data, size);
    std::size_t start = 0;
    while (true) {
        const std::size_t newline = line_.find('\n', start);
        if (newline == std::string::npos) break;
        std::string line = line_.substr(start, newline - start);
        start = newline + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (line[0] == ':') continue;
        if (line.compare(0, 5, "data:") != 0) continue;
        std::string payload = line.substr(5);
        if (!payload.empty() && payload[0] == ' ') payload.erase(0, 1);
        if (payload == "[DONE]") {
            done_ = true;
            if (start < line_.size()) line_.erase(0, start);
            else line_.clear();
            return true;
        }
        if (onData && !payload.empty()) onData(payload);
    }
    if (start) line_.erase(0, start);
    // Bound the partial-line buffer against a peer that never sends '\n'.
    if (line_.size() > 256 * 1024) {
        line_.clear();
        done_ = true;
        return true;
    }
    return done_;
}

}  // namespace Ai
