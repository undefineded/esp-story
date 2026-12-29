#include "local_intent.h"

#include <cstdio>
#include <cstring>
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
void checkType(Ai::IntentType actual, Ai::IntentType expected, const char* what) {
    if (actual != expected) {
        ++failures;
        std::printf("FAIL: %s (got %s)\n", what, Ai::intentName(actual));
    }
}
}  // namespace

struct Track {
    const char* name;
    int category;
};
struct Story {
    const char* title;
    const char* category;
};
struct Video {
    const char* title;
    const char* group;
};

class FakeView : public Ai::CatalogView {
public:
    std::vector<Track> tracks;
    std::vector<Story> stories;
    std::vector<Video> videos;
    std::vector<const char*> categories;
    std::vector<int> blocked_tracks_categories;
    std::vector<int> blocked_story_indices;
    bool trackBlocked(int category) const {
        for (int c : blocked_tracks_categories) if (c == category) return true;
        return false;
    }
    bool trackAllowed(int category) const override { return !trackBlocked(category); }
    bool storyAllowed(std::size_t index) const override {
        for (int i : blocked_story_indices) if (static_cast<std::size_t>(i) == index) return false;
        return true;
    }
    std::size_t trackCount() const override { return tracks.size(); }
    const char* trackName(std::size_t i) const override { return tracks[i].name; }
    int trackCategory(std::size_t i) const override { return tracks[i].category; }
    std::size_t storyCount() const override { return stories.size(); }
    const char* storyTitle(std::size_t i) const override { return stories[i].title; }
    const char* storyCategory(std::size_t i) const override { return stories[i].category; }
    std::size_t videoCount() const override { return videos.size(); }
    const char* videoTitle(std::size_t i) const override { return videos[i].title; }
    const char* videoGroup(std::size_t i) const override { return videos[i].group; }
    std::size_t categoryCount() const override { return categories.size(); }
    const char* categoryName(std::size_t i) const override { return categories[i]; }
};

FakeView makeView() {
    FakeView v;
    v.categories = {"儿歌", "故事音乐", "英文儿歌"};
    v.tracks = {
        {"小星星", 1},
        {"虫儿飞", 1},
        {"两只老虎", 1},
        {"ABC Song", 3},
        {"摇篮曲", 2},
    };
    v.stories = {
        {"小猪佩奇", "睡前故事"},
        {"小熊的冬天", "睡前故事"},
        {"小熊的冬天2", "睡前故事"},
        {"海的女儿", "经典童话"},
    };
    v.videos = {
        {"小猪佩奇 第一季", "动画城"},
        {"恐龙世界", "科普"},
    };
    return v;
}

int main() {
    using namespace Ai;
    auto view = makeView();

    // Exact music request.
    Intent r = parseIntent("播放小星星", view);
    checkType(r.type, IntentType::PlayMusic, "play 小星星");
    check(r.index == 0 && r.category == 1 && !r.ambiguous, "music index/category");

    // "我想听虫儿飞" with prefix stripping.
    r = parseIntent("我想听虫儿飞", view);
    checkType(r.type, IntentType::PlayMusic, "listen 虫儿飞");
    check(r.index == 1, "虫儿飞 index");

    // Type word selects story even if a track title matched.
    r = parseIntent("讲一个小猪佩奇的故事", view);
    checkType(r.type, IntentType::PlayStory, "story 小猪佩奇");
    check(r.index == 0, "story index");

    // "我要看小猪佩奇" prefers video via 看.
    r = parseIntent("我要看小猪佩奇", view);
    checkType(r.type, IntentType::PlayVideo, "video 小猪佩奇");
    check(r.index == 0, "video index");

    // Category request "播放儿歌" picks first track of 儿歌 category.
    r = parseIntent("播放儿歌", view);
    checkType(r.type, IntentType::PlayMusic, "category 儿歌");
    check(r.index == 0 && r.category == 1 && r.category_hit, "儿歌 first track");

    // Type-only story request picks first allowed story.
    r = parseIntent("讲个故事吧", view);
    checkType(r.type, IntentType::PlayStory, "generic story");
    check(r.index == 0, "generic story index");

    // Controls.
    checkType(parseIntent("暂停", view).type, IntentType::Pause, "pause");
    checkType(parseIntent("暂停一下吧", view).type, IntentType::Pause, "pause filler");
    checkType(parseIntent("继续播放", view).type, IntentType::Resume, "resume");
    checkType(parseIntent("停止", view).type, IntentType::Stop, "stop");
    checkType(parseIntent("下一首", view).type, IntentType::Next, "next");
    checkType(parseIntent("上一首", view).type, IntentType::Prev, "prev");
    checkType(parseIntent("大声点", view).type, IntentType::VolumeUp, "volume up");
    checkType(parseIntent("声音小一点", view).type, IntentType::VolumeDown, "volume down");
    checkType(parseIntent("回主页", view).type, IntentType::Home, "home");
    checkType(parseIntent("播放下一首", view).type, IntentType::Next, "verb + next");

    // Fuzzy character match (one wrong char).
    r = parseIntent("播放小熊的冬夭", view);
    checkType(r.type, IntentType::PlayStory, "fuzzy story");
    check(!r.ambiguous || r.index == 1, "fuzzy best is 小熊的冬天");

    // Pinyin initials fallback: 小猪佩旗 -> 小猪佩奇.
    r = parseIntent("播放小猪佩旗", view);
    check(r.type == IntentType::PlayMusic || r.type == IntentType::PlayStory ||
              r.type == IntentType::PlayVideo,
          "pinyin initials matches something");
    check(r.score >= 55, "pinyin initials score");

    // Ambiguous: 小熊 matches two stories with equal score.
    r = parseIntent("讲个小熊的故事", view);
    checkType(r.type, IntentType::PlayStory, "ambiguous type");
    check(r.ambiguous, "ambiguous flagged");
    check(r.candidates.size() >= 2, "two candidates");

    // Blocked: the only match is in a blocked story index.
    view.blocked_story_indices = {0};
    r = parseIntent("讲个小猪佩奇的故事", view);
    checkType(r.type, IntentType::Blocked, "blocked story");
    r = parseIntent("我要看小猪佩奇", view);
    checkType(r.type, IntentType::PlayVideo, "video still allowed");
    view.blocked_story_indices.clear();

    // Blocked music category.
    view.blocked_tracks_categories = {1};
    r = parseIntent("播放小星星", view);
    checkType(r.type, IntentType::Blocked, "blocked track");
    view.blocked_tracks_categories.clear();

    // Ordinal request.
    r = parseIntent("播放第二首", view);
    checkType(r.type, IntentType::PlayMusic, "ordinal music");
    check(r.index == 1, "ordinal second track");

    // No match -> None (goes to LLM).
    r = parseIntent("为什么天空是蓝色的", view);
    checkType(r.type, IntentType::None, "question -> none");

    // Normalization helpers.
    check(normalizeUtf8(" 小星星！") == "小星星", "normalize punctuation");
    check(pinyinInitials("小星星") == "xxx", "pinyin initials");
    check(pinyinInitials("小猪佩奇") == "xzpq", "pinyin initials 小猪佩奇");
    return failures ? 1 : 0;
}
