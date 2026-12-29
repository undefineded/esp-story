#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Ai {

enum class IntentType : uint8_t {
    None = 0,
    PlayMusic,
    PlayStory,
    PlayVideo,
    Pause,
    Resume,
    Stop,
    Next,
    Prev,
    VolumeUp,
    VolumeDown,
    VolumeSet,
    Home,
    Blocked,  // matched but filtered by the parental allowlist
};

const char* intentName(IntentType type);

struct Intent {
    IntentType type = IntentType::None;
    int index = -1;    // track/story/video index (music: catalog track index)
    int category = -1; // music category (for PlayMusic)
    int value = 0;     // volume delta or absolute value
    int score = 0;
    int second_score = 0;
    bool ambiguous = false;
    bool category_hit = false;
    char matched[72]{};              // best matching title/category (UTF-8)
    std::vector<int> candidates;     // up to 3 allowed catalog indices for 歧义

    bool hit() const {
        return type != IntentType::None && !ambiguous;
    }
};

// Read-only view over the app's catalog snapshot / video cache, plus the
// parental allowlist query. The app implements this adapter; tests implement a
// small fake. All indices are catalog indices.
class CatalogView {
public:
    virtual ~CatalogView() = default;
    virtual std::size_t trackCount() const = 0;
    virtual const char* trackName(std::size_t index) const = 0;
    virtual int trackCategory(std::size_t index) const = 0;  // 0 = loose music
    virtual std::size_t storyCount() const = 0;
    virtual const char* storyTitle(std::size_t index) const = 0;
    virtual const char* storyCategory(std::size_t index) const = 0;
    virtual std::size_t videoCount() const = 0;
    virtual const char* videoTitle(std::size_t index) const = 0;
    virtual const char* videoGroup(std::size_t index) const = 0;
    virtual std::size_t categoryCount() const = 0;  // music categories (1-based in trackCategory)
    virtual const char* categoryName(std::size_t index) const = 0;

    virtual bool trackAllowed(int category) const { (void)category; return true; }
    virtual bool storyAllowed(std::size_t index) const { (void)index; return true; }
    virtual bool videoAllowed(std::size_t index) const { (void)index; return true; }
};

struct ParseOptions {
    int min_score = 55;     // minimum score for a direct hit or candidate list
    int min_gap = 8;        // top1 - top2 margin for a confident direct hit
    std::size_t max_candidates = 3;
};

// Pure local intent parser (no IO, no allocations beyond small vectors).
// Normalizes the ASR text, detects playback control phrases, extracts a
// playback query, scores music/story/video titles, categories and groups,
// applies the parental allowlist and returns either a confident play/control
// intent, an ambiguous candidate list, Blocked, or None (let the LLM answer).
Intent parseIntent(const std::string& text, const CatalogView& view,
                   const ParseOptions& options = {});

// Exposed for tests/tools.
std::string normalizeUtf8(const std::string& text);
std::string pinyinInitials(const std::string& text);

}  // namespace Ai
