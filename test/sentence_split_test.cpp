#include "sentence_split.h"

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
    using namespace Ai;
    // Basic Chinese sentence terminators.
    SentenceSplitter splitter;
    std::vector<std::string> out;
    splitter.feed("你好呀！我是小安。今天想听什么呢？", out);
    check(out.size() == 3, "three sentences");
    check(out.size() >= 3 && out[0] == "你好呀！", "first sentence text");
    check(out.size() >= 3 && out[1] == "我是小安。", "second sentence text");
    check(out.size() >= 3 && out[2] == "今天想听什么呢？", "third sentence text");

    // Split across feed chunks and inside a UTF-8 sequence.
    splitter.reset();
    out.clear();
    const std::string text = "小兔子和小乌龟是好朋友。它们一起去森林里玩。";
    for (std::size_t i = 0; i < text.size(); i += 3) splitter.feed(text.substr(i, 3), out);
    check(out.size() == 2, "chunked split count");
    check(out.size() >= 2 && out[0] == "小兔子和小乌龟是好朋友。", "chunked first");
    check(out.size() >= 2 && out[1] == "它们一起去森林里玩。", "chunked second");

    // First sentence limit is shorter than later sentences and cuts at a soft delimiter.
    SentenceSplitterOptions opts{};
    opts.max_chars = 40;
    opts.first_max_chars = 10;
    SentenceSplitter short_first(opts);
    out.clear();
    short_first.feed("今天天气很好，我们一起", out);
    check(out.size() == 1, "soft cut produced one sentence");
    check(out.size() >= 1 && out[0] == "今天天气很好，", "cut at comma");
    short_first.feed("回家吃饭。", out);
    check(out.size() == 2 && out[1] == "我们一起回家吃饭。", "remainder flushed by terminator");

    // Hard cut without delimiter at code point boundary.
    SentenceSplitter hard(opts);
    out.clear();
    hard.feed("一二三四五六七八九十一二三四", out);
    check(out.size() == 1, "hard cut first");
    check(out.size() >= 1 && utf8Codepoints(out[0]) == 10, "hard cut at limit");
    hard.flush(out);
    check(out.size() == 2 && out[1] == "一二三四", "flush remainder");

    // Punctuation-only remainder is dropped, whitespace trimmed.
    SentenceSplitter drop;
    out.clear();
    drop.feed("  好的。   \n\n", out);
    check(out.size() == 1 && out[0] == "好的。", "trim and drop blank");
    drop.flush(out);
    check(out.size() == 1, "flush drops empty");
    return failures ? 1 : 0;
}
