#include "sse_parser.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {
int failures = 0;
void check(bool condition, const char* what) {
    if (!condition) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}
}

int main() {
    Ai::SseParser parser;
    std::vector<std::string> events;
    auto onData = [&](const std::string& data) { events.push_back(data); };

    const std::string stream =
        "data: {\"a\":1}\n\n"
        ": keep-alive comment\n"
        "event: delta\n"
        "data: {\"b\":\"\xE4\xBD\xA0\xE5\xA5\xBD\"}\r\n\r\n"
        "data: [DONE]\n\n";
    // Feed byte-by-byte: multi-byte UTF-8 and lines split across chunks.
    bool done = false;
    for (char c : stream) done = parser.feed(&c, 1, onData) || done;
    check(done, "DONE seen");
    check(parser.done(), "parser done state");
    check(events.size() == 2, "two data events");
    check(events.size() >= 1 && events[0] == "{\"a\":1}", "first payload");
    check(events.size() >= 2 && events[1] == "{\"b\":\"\xE4\xBD\xA0\xE5\xA5\xBD\"}",
          "utf8 payload intact");

    // No trailing [DONE]: complete lines still emitted, done stays false.
    parser.reset();
    events.clear();
    const std::string partial = "data: one\ndata: two\n";
    check(!parser.feed(partial.data(), partial.size(), onData), "no done yet");
    check(events.size() == 2 && events[0] == "one" && events[1] == "two", "two lines");
    // Incomplete last line is kept until newline arrives.
    parser.feed("data: th", 8, onData);
    check(events.size() == 2, "incomplete line not emitted");
    const std::string rest = "ree" + std::string(1, '\n');
    check(parser.feed(rest.data(), rest.size(), onData) == false, "completion no done");
    check(events.size() == 3 && events[2] == "three", "completed line emitted");
    return failures ? 1 : 0;
}
