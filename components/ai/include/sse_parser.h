#pragma once
#include <cstddef>
#include <functional>
#include <string>

namespace Ai {

// Incremental Server-Sent-Events parser. Feed raw TCP bytes in arbitrary
// chunks: lines are assembled before they are interpreted, so a multi-byte
// UTF-8 code point or a JSON event split across reads is never corrupted.
// Only `data:` payloads are surfaced; `[DONE]` flips done(). Comment lines (:)
// and other SSE fields are ignored.
class SseParser {
public:
    // Returns true once [DONE] has been seen. onData receives each payload
    // except [DONE].
    bool feed(const char* data, std::size_t size,
              const std::function<void(const std::string&)>& onData);
    void reset();
    bool done() const { return done_; }

private:
    std::string line_;
    bool done_ = false;
};

}  // namespace Ai
