#include "local_intent.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unordered_map>

#include "sentence_split.h"

namespace Ai {
namespace {

// ---- small UTF-8 helpers -----------------------------------------------------
struct Cp {
    uint32_t value = 0;
    std::size_t size = 0;
};

std::vector<Cp> decodeUtf8(const std::string& text) {
    std::vector<Cp> out;
    out.reserve(text.size());
    std::size_t at = 0;
    while (at < text.size()) {
        const unsigned char lead = static_cast<unsigned char>(text[at]);
        std::size_t len = 1;
        uint32_t cp = lead;
        if ((lead & 0xE0) == 0xC0 && at + 2 <= text.size()) {
            len = 2;
            cp = lead & 0x1F;
        } else if ((lead & 0xF0) == 0xE0 && at + 3 <= text.size()) {
            len = 3;
            cp = lead & 0x0F;
        } else if ((lead & 0xF8) == 0xF0 && at + 4 <= text.size()) {
            len = 4;
            cp = lead & 0x07;
        }
        bool ok = true;
        for (std::size_t i = 1; i < len; ++i) {
            const unsigned char cont = static_cast<unsigned char>(text[at + i]);
            if ((cont & 0xC0) != 0x80) {
                ok = false;
                break;
            }
            cp = (cp << 6) | (cont & 0x3F);
        }
        if (!ok) {
            len = 1;
            cp = lead;
        }
        out.push_back(Cp{cp, len});
        at += len;
    }
    return out;
}

void appendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

bool isPunctOrSpace(uint32_t cp) {
    if (cp <= 0x20) return true;
    if (cp >= 0x7F && cp <= 0xBF) return false;
    switch (cp) {
        case 0x3000: case 0x3001: case 0x3002: case 0x300A: case 0x300B:
        case 0x300C: case 0x300D: case 0x300E: case 0x300F:
        case 0x2018: case 0x2019: case 0x201C: case 0x201D:
        case 0x2026: case 0x2014: case 0x2013: case 0x00B7: case 0x2022:
        case 0xFF01: case 0xFF02: case 0xFF03: case 0xFF04: case 0xFF05:
        case 0xFF06: case 0xFF07: case 0xFF08: case 0xFF09: case 0xFF0A:
        case 0xFF0B: case 0xFF0C: case 0xFF0D: case 0xFF0E: case 0xFF0F:
        case 0xFF1A: case 0xFF1B: case 0xFF1C: case 0xFF1D: case 0xFF1E:
        case 0xFF1F: case 0xFF20: case 0xFF3B: case 0xFF3C: case 0xFF3D:
        case 0xFF3E: case 0xFF3F: case 0xFF40: case 0xFF5B: case 0xFF5C:
        case 0xFF5D: case 0xFF5E:
            return true;
        default:
            break;
    }
    if (cp < 0x80) {
        const char c = static_cast<char>(cp);
        return !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'));
    }
    return false;
}

std::string codepointsToString(const std::vector<Cp>& cps) {
    std::string out;
    for (const auto& cp : cps) appendUtf8(out, cp.value);
    return out;
}

bool contains(const std::string& haystack, const std::string& needle) {
    return !needle.empty() && haystack.find(needle) != std::string::npos;
}

std::string removeAll(std::string text, const std::string& piece) {
    if (piece.empty()) return text;
    std::size_t pos = 0;
    while ((pos = text.find(piece, pos)) != std::string::npos) text.erase(pos, piece.size());
    return text;
}

// ---- pinyin initials (compact table for common children-content characters) --
const char* kPinyinPairs =
    "小x星x虫c儿e飞f猪z佩p奇q熊x猫m狗g兔t龟g乌w鸦y鸭y鹅e鸡j羊y马m牛n虎h狮s象x猴h狼l狐h鹿l"
    "鱼y鸟n花h草c树s木m山s水s火h土t天t地d日r月y风f雨y云y雪x电d雷l海h河h湖h江j春c夏x秋q冬d"
    "红h黄h蓝l绿l白b黑h大d中z多d少s高g矮a长c短d前q后h左z右y上s下x里l外w东d南n西x北b"
    "一y二e三s四s五w六l七q八b九j十s百b千q只z条t首s故g事s歌g曲q音y乐y视s频p画h动d片p"
    "宝b贝b好h坏h快k慢m新x老l美m丽l可k爱a家j园y国g王w公g主z子z帽m蓝l精j灵l底d总z员y"
    "奥a特t曼m赛s罗l布b维w尼n莎s玛m达d拉a米m鼠s唐t格g林g童t话h仙x女n魔m法f城c堡b"
    "雨y林l季j色s彩c蝶d蜜m蜂f蜻q蜓t蚂m蚁y螃p蟹x虾x鲸j豚t鲨s海h豚t企q鹅e牛n奶n糖t"
    "果g甜t酸s辣l咸x香x味w小x星x亮l晶j闪s烁s眨z眼y睛j梦m想x飞f翔x翅c膀b"
    "啦l呀y吧b啊a哦o呢n嘛m的d了l我w你n他t她t它t们m这z那n哪n谁s什s么m怎z样y"
    "请q帮b给g要y想x听t看k讲j说s来l去q回h到d停t放f播b开k关g始s继j续x大d声s点d"
    "第d几j集j部b本b册c页y张z个g首s朵d只z";

const std::unordered_map<uint32_t, char>& pinyinTable() {
    static const std::unordered_map<uint32_t, char> table = [] {
        std::unordered_map<uint32_t, char> map;
        const auto cps = decodeUtf8(kPinyinPairs);
        for (std::size_t i = 0; i + 1 < cps.size(); i += 2) {
            if (cps[i].value < 0x80) continue;
            const uint32_t ch = cps[i].value;
            const uint32_t initial = cps[i + 1].value;
            if (initial >= 'a' && initial <= 'z' && map.find(ch) == map.end()) {
                map.emplace(ch, static_cast<char>(initial));
            }
        }
        return map;
    }();
    return table;
}

// ---- normalization -----------------------------------------------------------
const char* kFillers[] = {"一下吧", "一下", "吧", "呀", "啊", "哦", "呢", "嘛", "啦", "哈",
                          "请帮我", "帮我", "给我", "麻烦", "我想", "我要", "想要", "能不能",
                          "可以", "然后", "那个", "这个", "就", "了"};

const char* kVerbs[] = {"播放一下", "播放", "放一首", "放首", "放个", "放一段", "放",
                        "听一下", "听一首", "听听", "听", "看一下", "看看", "看", "讲一个",
                        "讲个", "讲讲", "讲", "念一下", "念", "说一下", "说", "来一首", "来首",
                        "来一个", "来个", "来一段", "来", "打开", "开始播放", "开始", "点播",
                        "我要看", "我要听", "想听", "我想听", "想看看"};

const char* kTypeWords[] = {"动画片", "动画", "视频", "故事", "儿歌", "歌曲", "音乐", "歌",
                            "童谣", "绘本", "有声故事", "音频"};

const char* kQuantityWords[] = {"第一", "第二", "第三", "第四", "第五", "第六", "第七", "第八",
                                "第九", "第十", "一首", "一个", "一段", "一集", "一部", "一本",
                                "一些", "几个", "首", "个", "段", "集", "部", "本", "点", "些"};

bool onlyFillers(const std::string& text) {
    std::string rest = text;
    for (const char* filler : kFillers) rest = removeAll(std::move(rest), filler);
    for (const char* qty : kQuantityWords) rest = removeAll(std::move(rest), qty);
    return rest.empty();
}

enum class LibraryPref { Any, Music, Story, Video };

LibraryPref detectPref(const std::string& norm, std::string* type_word = nullptr) {
    LibraryPref pref = LibraryPref::Any;
    if (contains(norm, "动画片") || contains(norm, "动画") || contains(norm, "视频")) {
        pref = LibraryPref::Video;
        if (type_word) *type_word = "video";
    } else if (contains(norm, "故事")) {
        pref = LibraryPref::Story;
        if (type_word) *type_word = "story";
    } else if (contains(norm, "儿歌") || contains(norm, "歌曲") || contains(norm, "音乐") ||
               contains(norm, "歌") || contains(norm, "童谣")) {
        pref = LibraryPref::Music;
        if (type_word) *type_word = "music";
    } else if (contains(norm, "看")) {
        pref = LibraryPref::Video;
        if (type_word) *type_word = "video";
    } else if (contains(norm, "讲") || contains(norm, "说") || contains(norm, "念")) {
        pref = LibraryPref::Story;
        if (type_word) *type_word = "story";
    }
    return pref;
}

std::string extractKeyword(const std::string& norm) {
    std::string work = norm;
    // Strip leading fillers/verbs repeatedly ("我想听一首..." -> "小星星").
    bool changed = true;
    while (changed) {
        changed = false;
        for (const char* filler : kFillers) {
            const std::string f(filler);
            if (work.compare(0, f.size(), f) == 0) {
                work.erase(0, f.size());
                changed = true;
            }
        }
        for (const char* verb : kVerbs) {
            const std::string v(verb);
            if (work.compare(0, v.size(), v) == 0) {
                work.erase(0, v.size());
                changed = true;
            }
        }
    }
    for (const char* type : kTypeWords) work = removeAll(std::move(work), type);
    for (const char* qty : kQuantityWords) work = removeAll(std::move(work), qty);
    for (const char* filler : kFillers) work = removeAll(std::move(work), filler);
    return work;
}

// ---- scoring -----------------------------------------------------------------
double editSimilarity(const std::string& a, const std::string& b) {
    const auto ca = decodeUtf8(a);
    const auto cb = decodeUtf8(b);
    if (ca.empty() || cb.empty()) return 0.0;
    std::vector<std::size_t> prev(cb.size() + 1), cur(cb.size() + 1);
    for (std::size_t j = 0; j <= cb.size(); ++j) prev[j] = j;
    for (std::size_t i = 1; i <= ca.size(); ++i) {
        cur[0] = i;
        for (std::size_t j = 1; j <= cb.size(); ++j) {
            const std::size_t cost = ca[i - 1].value == cb[j - 1].value ? 0 : 1;
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
        }
        prev.swap(cur);
    }
    const std::size_t distance = prev[cb.size()];
    const std::size_t longest = std::max(ca.size(), cb.size());
    return 1.0 - static_cast<double>(distance) / static_cast<double>(longest);
}

int scoreText(const std::string& rawTitle, const std::string& keyword) {
    const std::string title = normalizeUtf8(rawTitle);
    if (title.empty() || keyword.empty()) return 0;
    if (title == keyword) return 100;
    const std::size_t title_cp = utf8Codepoints(title);
    const std::size_t key_cp = utf8Codepoints(keyword);
    if (key_cp >= 2 && title.find(keyword) != std::string::npos) {
        const double ratio = std::min(1.0, static_cast<double>(key_cp) / title_cp);
        return static_cast<int>(70 + 25 * ratio);  // 70..95
    }
    if (title_cp >= 2 && keyword.find(title) != std::string::npos) {
        const double ratio = static_cast<double>(title_cp) / key_cp;
        return static_cast<int>(50 + 15 * ratio);  // 50..65
    }
    // Fuzzy character match: catches one or two ASR mis-recognised characters.
    if (key_cp >= 3 && title_cp >= 2) {
        const double similarity = editSimilarity(title, keyword);
        if (similarity >= 0.7) return static_cast<int>(40 + 22 * similarity);  // 55..62
    }
    // Pinyin initials: "小猪佩旗" vs "小猪佩奇" or ASCII initials "xx x".
    if (key_cp >= 2 && title_cp >= 2) {
        const std::string title_init = pinyinInitials(title);
        bool ascii_keyword = true;
        for (char c : keyword) {
            if (c < 'a' || c > 'z') {
                ascii_keyword = false;
                break;
            }
        }
        if (ascii_keyword) {
            if (keyword.size() >= 2 && title_init.find(keyword) != std::string::npos) return 78;
        } else {
            const std::string key_init = pinyinInitials(keyword);
            if (key_init.size() >= 2 && key_init == title_init) return 58;
        }
    }
    return 0;
}

struct Hit {
    IntentType type = IntentType::None;
    int index = -1;
    int category = -1;
    int score = 0;
    bool allowed = true;
    bool category_hit = false;
    std::string title;
};

int libraryBias(IntentType type, LibraryPref pref) {
    if (pref == LibraryPref::Any) return 0;
    if ((pref == LibraryPref::Music && type == IntentType::PlayMusic) ||
        (pref == LibraryPref::Story && type == IntentType::PlayStory) ||
        (pref == LibraryPref::Video && type == IntentType::PlayVideo)) {
        return 14;
    }
    return -6;
}

void consider(std::vector<Hit>& hits, IntentType type, int index, int category,
              const char* title, bool allowed, const std::string& keyword,
              LibraryPref pref, int floor = 1) {
    const int raw = scoreText(title ? title : "", keyword);
    if (raw < floor) return;
    Hit hit;
    hit.type = type;
    hit.index = index;
    hit.category = category;
    hit.score = raw + libraryBias(type, pref);
    hit.allowed = allowed;
    hit.title = title ? title : "";
    hits.push_back(hit);
}

int findMusicCategoryForTrack(const CatalogView& view, int track_index) {
    if (track_index < 0 || static_cast<std::size_t>(track_index) >= view.trackCount()) return 0;
    return view.trackCategory(static_cast<std::size_t>(track_index));
}

int parseOrdinal(const std::string& norm, std::size_t* consumed = nullptr) {
    // "第一首" / "第2集" / "第十集": returns 1-based number, 0 when absent.
    const std::size_t pos = norm.find("第");
    if (pos == std::string::npos) return 0;
    static const char* digits[] = {"零", "一", "二", "两", "三", "四", "五", "六", "七", "八", "九"};
    std::size_t at = pos + 3;  // "第" is 3 bytes
    int value = 0;
    if (at < norm.size() && norm[at] >= '0' && norm[at] <= '9') {
        value = norm[at] - '0';
        ++at;
        if (at < norm.size() && norm[at] >= '0' && norm[at] <= '9') {
            value = value * 10 + (norm[at] - '0');
            ++at;
        }
    } else {
        if (norm.compare(at, 3, "å") == 0) {
            value = 10;
            at += 3;
            for (int i = 1; i <= 9; ++i) {
                if (norm.compare(at, std::strlen(digits[i]), digits[i]) == 0) {
                    value = 10 + i;
                    at += std::strlen(digits[i]);
                    break;
                }
            }
        } else {
            for (int i = 1; i <= 9; ++i) {
                if (norm.compare(at, std::strlen(digits[i]), digits[i]) == 0) {
                    value = i;
                    at += std::strlen(digits[i]);
                    break;
                }
            }
        }
    }
    if (consumed) *consumed = at;
    return value;
}

void copyMatched(Intent& intent, const std::string& text) {
    const std::string truncated = utf8Truncate(text, sizeof(intent.matched) - 1);
    std::memcpy(intent.matched, truncated.data(), truncated.size());
    intent.matched[truncated.size()] = '\0';
}

// ---- control intents ---------------------------------------------------------
struct ControlSpec {
    IntentType type;
    const char* phrases[10];
};

const ControlSpec kControls[] = {
    {IntentType::Home, {"回主页", "回到主页", "回首页", "回到首页", "返回主页", "返回首页", "回主界面", "回首页面"}},
    {IntentType::Next, {"下一首", "下一个", "下首", "下一集", "下个"}},
    {IntentType::Prev, {"上一首", "上一个", "上首", "上一集", "上个"}},
    {IntentType::Resume, {"继续播放", "继续", "接着播放", "接着放", "接着播", "接着讲", "接着听"}},
    {IntentType::Pause, {"暂停播放", "暂停", "停一下", "先停一下", "先暂停"}},
    {IntentType::Stop, {"停止播放", "停止", "停下", "别放了", "不要放了", "关掉音乐", "关掉故事", "关掉"}},
    {IntentType::VolumeUp, {"大声点", "大声一点", "大点声", "声音大点", "声音大一点", "音量大点", "音量大一点", "调大音量", "大声些"}},
    {IntentType::VolumeDown, {"小声点", "小声一点", "小点声", "声音小点", "声音小一点", "音量小点", "音量小一点", "调小音量", "小声些"}},
};

bool tryControl(const std::string& norm, Intent& intent) {
    std::string compact = norm;
    for (const char* filler : kFillers) compact = removeAll(std::move(compact), filler);
    // "播放下一首" / "给我暂停" -> strip one leading verb, then re-check.
    static const char* leadingVerbs[] = {"请", "播放", "放", "来", "给我", "把", "把音乐", "把声音"};
    for (const char* verb : leadingVerbs) {
        const std::string v(verb);
        if (compact.compare(0, v.size(), v) == 0) compact.erase(0, v.size());
    }
    compact = removeAll(std::move(compact), "播放");
    if (compact.empty()) return false;
    for (const auto& spec : kControls) {
        for (const char* phrase : spec.phrases) {
            if (!phrase) break;  // partial initializer: remaining slots are null
            const std::string p(phrase);
            if (compact == p || (compact.compare(0, p.size(), p) == 0 &&
                                 onlyFillers(compact.substr(p.size())))) {
                intent = Intent{};
                intent.type = spec.type;
                if (spec.type == IntentType::VolumeUp) intent.value = 1;
                if (spec.type == IntentType::VolumeDown) intent.value = 1;
                intent.score = 100;
                copyMatched(intent, phrase);
                return true;
            }
        }
    }
    return false;
}

}  // namespace

const char* intentName(IntentType type) {
    switch (type) {
        case IntentType::None: return "none";
        case IntentType::PlayMusic: return "play_music";
        case IntentType::PlayStory: return "play_story";
        case IntentType::PlayVideo: return "play_video";
        case IntentType::Pause: return "pause";
        case IntentType::Resume: return "resume";
        case IntentType::Stop: return "stop";
        case IntentType::Next: return "next";
        case IntentType::Prev: return "prev";
        case IntentType::VolumeUp: return "volume_up";
        case IntentType::VolumeDown: return "volume_down";
        case IntentType::VolumeSet: return "volume_set";
        case IntentType::Home: return "home";
        case IntentType::Blocked: return "blocked";
        default: return "unknown";
    }
}

std::string normalizeUtf8(const std::string& text) {
    std::vector<Cp> out;
    for (const auto& cp : decodeUtf8(text)) {
        uint32_t value = cp.value;
        // Full-width ASCII -> half-width, lower-case ASCII; drop punctuation.
        if (value >= 0xFF01 && value <= 0xFF5E) value -= 0xFEE0;
        if (isPunctOrSpace(value)) continue;
        if (value >= 'A' && value <= 'Z') value = value - 'A' + 'a';
        out.push_back(Cp{value, 0});
    }
    return codepointsToString(out);
}

std::string pinyinInitials(const std::string& text) {
    const auto& table = pinyinTable();
    std::string out;
    for (const auto& cp : decodeUtf8(text)) {
        if (cp.value < 0x80) {
            if (cp.value >= 'A' && cp.value <= 'Z') out.push_back(static_cast<char>(cp.value - 'A' + 'a'));
            else if (cp.value >= 'a' && cp.value <= 'z') out.push_back(static_cast<char>(cp.value));
            else if (cp.value >= '0' && cp.value <= '9') out.push_back(static_cast<char>(cp.value));
            continue;
        }
        const auto it = table.find(cp.value);
        if (it != table.end()) out.push_back(it->second);
    }
    return out;
}

Intent parseIntent(const std::string& text, const CatalogView& view, const ParseOptions& options) {
    Intent intent;
    const std::string norm = normalizeUtf8(text);
    if (norm.empty()) return intent;

    // 1) Playback control phrases.
    if (tryControl(norm, intent)) return intent;

    // 2) Playback request detection.
    std::string type_word;
    const LibraryPref pref = detectPref(norm, &type_word);
    bool has_verb = false;
    for (const char* verb : kVerbs) {
        if (contains(norm, verb)) {
            has_verb = true;
            break;
        }
        // "我要看"/"我想听" already handled by kVerbs; also accept bare "要"/"想".
    }
    if (!has_verb && (norm.find("要") != std::string::npos || norm.find("想") != std::string::npos)) {
        has_verb = true;
    }
    const std::string keyword = extractKeyword(norm);
    if (!has_verb && pref == LibraryPref::Any && keyword.empty()) return intent;
    // A short bare keyword without any verb/type ("小星星") is accepted as a
    // music request only when it matches a title confidently; handled below.

    std::vector<Hit> hits;
    hits.reserve(64);

    // --- exact/fuzzy title matches in all three libraries ---------------------
    if (!keyword.empty()) {
        for (std::size_t i = 0; i < view.trackCount(); ++i) {
            const int category = view.trackCategory(i);
            consider(hits, IntentType::PlayMusic, static_cast<int>(i), category,
                     view.trackName(i), view.trackAllowed(category), keyword, pref);
        }
        for (std::size_t i = 0; i < view.storyCount(); ++i) {
            consider(hits, IntentType::PlayStory, static_cast<int>(i), -1, view.storyTitle(i),
                     view.storyAllowed(i), keyword, pref);
        }
        for (std::size_t i = 0; i < view.videoCount(); ++i) {
            consider(hits, IntentType::PlayVideo, static_cast<int>(i), -1, view.videoTitle(i),
                     view.videoAllowed(i), keyword, pref);
        }
    }

    // --- category / group matches --------------------------------------------
    if (!keyword.empty()) {
        for (std::size_t c = 0; c < view.categoryCount(); ++c) {
            const char* name = view.categoryName(c);
            const int category_score = scoreText(name ? name : "", keyword);
            if (category_score < 70) continue;
            const int category_id = static_cast<int>(c) + 1;  // 0 is loose music
            // First allowed track of that category, and first blocked track.
            for (std::size_t i = 0; i < view.trackCount(); ++i) {
                if (view.trackCategory(i) != category_id) continue;
                const bool allowed = view.trackAllowed(category_id);
                Hit hit;
                hit.type = IntentType::PlayMusic;
                hit.index = static_cast<int>(i);
                hit.category = category_id;
                hit.score = std::max(category_score, 82) + libraryBias(IntentType::PlayMusic, pref);
                hit.allowed = allowed;
                hit.title = name ? name : "";
                hits.push_back(hit);
                break;
            }
        }
        for (std::size_t i = 0; i < view.storyCount(); ++i) {
            const char* group = view.storyCategory(i);
            const int score = scoreText(group ? group : "", keyword);
            if (score >= 70) {
                Hit hit;
                hit.type = IntentType::PlayStory;
                hit.index = static_cast<int>(i);
                hit.score = std::max(score, 80) + libraryBias(IntentType::PlayStory, pref);
                hit.allowed = view.storyAllowed(i);
                hit.title = group ? group : "";
                hits.push_back(hit);
            }
        }
        for (std::size_t i = 0; i < view.videoCount(); ++i) {
            const char* group = view.videoGroup(i);
            const int score = scoreText(group ? group : "", keyword);
            if (score >= 70) {
                Hit hit;
                hit.type = IntentType::PlayVideo;
                hit.index = static_cast<int>(i);
                hit.score = std::max(score, 80) + libraryBias(IntentType::PlayVideo, pref);
                hit.allowed = view.videoAllowed(i);
                hit.title = group ? group : "";
                hits.push_back(hit);
            }
        }
    }

    // --- ordinal request ("第二首"/"第三集") -----------------------------------
    if (const int ordinal = parseOrdinal(norm); ordinal > 0) {
        auto addOrdinal = [&](IntentType type, std::size_t count, auto allowedAt) {
            if (static_cast<std::size_t>(ordinal) > count) return;
            const std::size_t index = static_cast<std::size_t>(ordinal - 1);
            Hit hit;
            hit.type = type;
            hit.index = static_cast<int>(index);
            hit.score = 96 + libraryBias(type, pref);
            hit.allowed = allowedAt(index);
            hit.title = "";
            hits.push_back(hit);
        };
        if (pref == LibraryPref::Story || pref == LibraryPref::Any) {
            addOrdinal(IntentType::PlayStory, view.storyCount(),
                       [&](std::size_t i) { return view.storyAllowed(i); });
        }
        if (pref == LibraryPref::Music || pref == LibraryPref::Any) {
            addOrdinal(IntentType::PlayMusic, view.trackCount(), [&](std::size_t i) {
                return view.trackAllowed(view.trackCategory(i));
            });
            // Fill category for the ordinal music hit later.
        }
    }

    // --- type-only request ("讲个故事"/"放儿歌"/"我要看动画片") ------------------
    if (keyword.empty() && pref != LibraryPref::Any) {
        auto addFirst = [&](IntentType type, std::size_t count, auto allowedAt) {
            for (std::size_t i = 0; i < count; ++i) {
                if (!allowedAt(i)) continue;
                Hit hit;
                hit.type = type;
                hit.index = static_cast<int>(i);
                hit.score = 88;
                hit.allowed = true;
                hits.push_back(hit);
                return;
            }
        };
        if (pref == LibraryPref::Story) {
            addFirst(IntentType::PlayStory, view.storyCount(),
                     [&](std::size_t i) { return view.storyAllowed(i); });
        } else if (pref == LibraryPref::Video) {
            addFirst(IntentType::PlayVideo, view.videoCount(),
                     [&](std::size_t i) { return view.videoAllowed(i); });
        } else if (pref == LibraryPref::Music) {
            // "儿歌" prefers the category with that word in its name.
            int chosen = -1;
            if (contains(norm, "儿歌") || contains(norm, "童谣")) {
                for (std::size_t c = 0; c < view.categoryCount(); ++c) {
                    const std::string name = normalizeUtf8(view.categoryName(c) ? view.categoryName(c) : "");
                    if (name.find("儿歌") != std::string::npos || name.find("童谣") != std::string::npos) {
                        chosen = static_cast<int>(c) + 1;  // track.category ids are 1-based
                        break;
                    }
                }
            }
            std::size_t start_index = 0;
            for (std::size_t i = 0; i < view.trackCount(); ++i) {
                const int category = view.trackCategory(i);
                if (chosen >= 0 && category != chosen) continue;
                if (!view.trackAllowed(category)) continue;
                start_index = i;
                Hit hit;
                hit.type = IntentType::PlayMusic;
                hit.index = static_cast<int>(i);
                hit.category = category;
                hit.score = 86;
                hit.allowed = true;
                hit.category_hit = true;
                hits.push_back(hit);
                break;
            }
            (void)start_index;
        }
    }

    // Fill music category/category_hit for ordinal and title hits.
    for (auto& hit : hits) {
        if (hit.type == IntentType::PlayMusic && hit.category < 0) {
            hit.category = findMusicCategoryForTrack(view, hit.index);
        }
    }

    // --- allowlist filtering + ranking ----------------------------------------
    std::vector<Hit> allowed_hits;
    std::vector<Hit> blocked_hits;
    for (const auto& hit : hits) {
        if (hit.allowed) allowed_hits.push_back(hit);
        else blocked_hits.push_back(hit);
    }
    auto by_score = [](const Hit& a, const Hit& b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.type != b.type) return static_cast<int>(a.type) < static_cast<int>(b.type);
        return a.index < b.index;
    };
    std::sort(allowed_hits.begin(), allowed_hits.end(), by_score);
    std::sort(blocked_hits.begin(), blocked_hits.end(), by_score);

    const int allowed_top = allowed_hits.empty() ? 0 : allowed_hits.front().score;
    const int blocked_top = blocked_hits.empty() ? 0 : blocked_hits.front().score;

    if (blocked_top >= options.min_score && blocked_top >= allowed_top + options.min_gap) {
        // Only blocked matches: never surface a blocked title; report Blocked so
        // the caller plays the local "不能听哦" prompt.
        intent.type = IntentType::Blocked;
        intent.score = blocked_top;
        if (!blocked_hits.empty()) copyMatched(intent, blocked_hits.front().title);
        return intent;
    }
    if (allowed_hits.empty() || allowed_top < options.min_score) {
        // A bare title without verb/type is only accepted when the match is
        // confident (exact/contained), not from fuzzy noise.
        return intent;
    }

    Hit top = allowed_hits.front();
    const int second = allowed_hits.size() > 1 ? allowed_hits[1].score : 0;
    // Two different titles from different libraries with similar scores are
    // ambiguous unless the type preference separates them.
    const bool confident = (allowed_top - second) >= options.min_gap;
    if (confident) {
        intent.type = top.type;
        intent.index = top.index;
        intent.category = top.category;
        intent.score = top.score;
        intent.second_score = second;
        intent.category_hit = top.category_hit;
        copyMatched(intent, top.title);
        return intent;
    }
    // Ambiguous: report top candidate type and the list for on-screen choice.
    intent.type = top.type;
    intent.index = top.index;
    intent.category = top.category;
    intent.score = top.score;
    intent.second_score = second;
    intent.ambiguous = true;
    intent.category_hit = top.category_hit;
    copyMatched(intent, top.title);
    for (const auto& hit : allowed_hits) {
        if (hit.type != top.type) continue;
        intent.candidates.push_back(hit.index);
        if (intent.candidates.size() >= options.max_candidates) break;
    }
    return intent;
}

}  // namespace Ai
