#pragma once
#include <cstddef>
#include <string>
#include <vector>

namespace Ai {

struct SentenceSplitterOptions {
    std::size_t max_chars = 48;        // codepoints for later sentences
    std::size_t first_max_chars = 24;  // shorter first sentence -> faster first audio
};

// Splits streamed LLM text into speakable sentences. Terminators are
// 。！？!?；;… and newline; a sentence longer than the threshold is cut at the
// last soft delimiter (，,、：:) or hard-cut on a UTF-8 code point boundary.
// Pure logic, no IDF dependencies.
class SentenceSplitter {
public:
    explicit SentenceSplitter(SentenceSplitterOptions options = {});
    void feed(const std::string& delta, std::vector<std::string>& out);
    void flush(std::vector<std::string>& out);
    void reset();
    std::size_t pendingCodepoints() const;

private:
    void emit(std::string sentence, std::vector<std::string>& out);
    void appendSentence(std::string sentence, std::vector<std::string>& out);
    bool hasVisibleChar(const std::string& text) const;
    SentenceSplitterOptions options_;
    std::string buffer_;
    bool first_ = true;
};

std::size_t utf8Codepoints(const std::string& text);
// Truncates to at most `max_bytes` without cutting inside a UTF-8 sequence.
std::string utf8Truncate(const std::string& text, std::size_t max_bytes);

}  // namespace Ai
