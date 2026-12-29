#include "sentence_split.h"

#include <algorithm>
#include <cstdint>

namespace Ai {
namespace {

bool isContinuation(unsigned char byte) { return (byte & 0xC0) == 0x80; }

std::size_t sequenceLength(unsigned char lead) {
    if (lead < 0x80) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    if ((lead & 0xF8) == 0xF0) return 4;
    return 1;
}

uint32_t decodeAt(const std::string& text, std::size_t at, std::size_t* length) {
    const auto lead = static_cast<unsigned char>(text[at]);
    std::size_t len = sequenceLength(lead);
    if (at + len > text.size()) len = 1;
    if (length) *length = len;
    if (len == 1) return lead;
    uint32_t cp = lead & (0xFF >> (len + 1));
    for (std::size_t i = 1; i < len; ++i) {
        if (!isContinuation(static_cast<unsigned char>(text[at + i]))) return lead;
        cp = (cp << 6) | (static_cast<unsigned char>(text[at + i]) & 0x3F);
    }
    return cp;
}

bool isTerminator(uint32_t cp) {
    return cp == 0x3002 ||  // 。
           cp == 0xFF01 ||  // ！
           cp == 0xFF1F ||  // ？
           cp == '!' || cp == '?' || cp == 0xFF1B || cp == ';' || cp == 0x2026 ||  // …
           cp == '\n';
}

bool isSoftDelimiter(uint32_t cp) {
    return cp == 0xFF0C || cp == ',' || cp == 0x3001 || cp == 0xFF1A || cp == ':' ||
           cp == ' ' || cp == 0x2014 || cp == 0x2013;
}

bool isWhitespace(uint32_t cp) {
    return cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n' || cp == 0x3000;
}

bool isPunctuationOnly(uint32_t cp) {
    return isWhitespace(cp) || isTerminator(cp) || isSoftDelimiter(cp) || cp == 0x201C ||
           cp == 0x201D || cp == 0xFF08 || cp == 0xFF09 || cp == '(' || cp == ')' ||
           cp == 0x300A || cp == 0x300B || cp == 0x2026 || cp == '~' || cp == 0xFF5E ||
           cp == '"' || cp == '\'' || cp == 0x2018 || cp == 0x2019 || cp == '*' ||
           cp == '-' || cp == '_' || cp == '#';
}

std::string trimWhitespace(const std::string& text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end) {
        std::size_t len = 0;
        const uint32_t cp = decodeAt(text, begin, &len);
        if (!isWhitespace(cp)) break;
        begin += len;
    }
    while (end > begin) {
        std::size_t at = end - 1;
        while (at > begin && isContinuation(static_cast<unsigned char>(text[at]))) --at;
        std::size_t len = 0;
        const uint32_t cp = decodeAt(text, at, &len);
        if (!isWhitespace(cp)) break;
        end = at;
    }
    return text.substr(begin, end - begin);
}

}  // namespace

std::size_t utf8Codepoints(const std::string& text) {
    std::size_t count = 0;
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t len = 0;
        decodeAt(text, at, &len);
        at += len;
        ++count;
    }
    return count;
}

std::string utf8Truncate(const std::string& text, std::size_t max_bytes) {
    if (text.size() <= max_bytes) return text;
    std::size_t at = 0;
    std::size_t end = 0;
    while (at < text.size()) {
        std::size_t len = 0;
        decodeAt(text, at, &len);
        if (at + len > max_bytes) break;
        at += len;
        end = at;
    }
    return text.substr(0, end);
}

SentenceSplitter::SentenceSplitter(SentenceSplitterOptions options) : options_(options) {
    if (options_.max_chars < 8) options_.max_chars = 8;
    if (options_.first_max_chars < 4) options_.first_max_chars = 4;
    if (options_.first_max_chars > options_.max_chars) options_.first_max_chars = options_.max_chars;
}

void SentenceSplitter::reset() {
    buffer_.clear();
    first_ = true;
}

std::size_t SentenceSplitter::pendingCodepoints() const { return utf8Codepoints(buffer_); }

bool SentenceSplitter::hasVisibleChar(const std::string& text) const {
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t len = 0;
        const uint32_t cp = decodeAt(text, at, &len);
        if (!isPunctuationOnly(cp)) return true;
        at += len;
    }
    return false;
}

void SentenceSplitter::appendSentence(std::string sentence, std::vector<std::string>& out) {
    std::string trimmed = trimWhitespace(sentence);
    if (trimmed.empty() || !hasVisibleChar(trimmed)) return;
    out.push_back(std::move(trimmed));
    first_ = false;
}

void SentenceSplitter::emit(std::string sentence, std::vector<std::string>& out) {
    buffer_.clear();
    appendSentence(std::move(sentence), out);
}

void SentenceSplitter::feed(const std::string& delta, std::vector<std::string>& out) {
    std::size_t at = 0;
    while (at < delta.size()) {
        std::size_t len = 0;
        const uint32_t cp = decodeAt(delta, at, &len);
        buffer_.append(delta, at, len);
        at += len;
        if (isTerminator(cp)) {
            // Keep consecutive terminators with the sentence ("！！" / "？！").
            std::size_t next = at;
            if (next < delta.size()) {
                std::size_t next_len = 0;
                const uint32_t next_cp = decodeAt(delta, next, &next_len);
                if (isTerminator(next_cp) && next_cp != '\n') continue;
            }
            emit(std::move(buffer_), out);
            continue;
        }
        const std::size_t pending = utf8Codepoints(buffer_);
        const std::size_t limit = first_ ? options_.first_max_chars : options_.max_chars;
        if (pending >= limit) {
            // Cut at the last soft delimiter in the second half, if any.
            std::size_t cursor = 0;
            std::size_t cut = 0;
            std::size_t count = 0;
            while (cursor < buffer_.size()) {
                std::size_t clen = 0;
                const uint32_t c = decodeAt(buffer_, cursor, &clen);
                ++count;
                if (isSoftDelimiter(c) && count >= pending / 2) cut = cursor + clen;
                cursor += clen;
            }
            if (cut > 0 && cut < buffer_.size()) {
                // Keep the tail in buffer_ for the next sentence.
                std::string sentence = buffer_.substr(0, cut);
                buffer_.erase(0, cut);
                appendSentence(std::move(sentence), out);
            } else {
                std::string sentence = std::move(buffer_);
                buffer_.clear();
                appendSentence(std::move(sentence), out);
            }
            // Any leftover accumulated past the limit stays for the next round.
        }
    }
}

void SentenceSplitter::flush(std::vector<std::string>& out) {
    if (!buffer_.empty()) emit(std::move(buffer_), out);
}

}  // namespace Ai
