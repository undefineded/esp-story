#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "app_context.h"
#include "app_page.h"
#include "app_services.h"
#include "app_theme.h"
#include "display.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "fonts.h"
#include "player_view.h"
#include "sd_volume.h"
#include "story_image.h"
#include "story_timeline.h"
#include "video_player.h"
#include "virtual_list.h"

namespace App {
namespace {

constexpr int kVisibleRows = UI::VirtualList::kVisibleRows;
constexpr int kListRowY = 36;
constexpr int kListRowHeight = 42;
// A video hands its teardown off to the control task; if the queued play request
// never reaches the decoder, the page must keep ticking instead of waiting forever.
constexpr uint32_t kAudioHandoffTimeoutMs = 3000;

bool s_story_page_active = false;

uint32_t nowMs() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

int wrap(int value, int count) {
    if (count <= 0) return 0;
    value %= count;
    return value < 0 ? value + count : value;
}

// The Arduino story pages drew the brand bar only; the path lived in the
// bottom breadcrumb, so that is what the list below does too.
void drawTopBar(lgfx::LGFXBase& g) {
    const auto& c = Theme::colors();
    Theme::setTopBarColor(c.coral);
    g.fillRect(0, 0, 320, 30, c.coral);
    g.fillRect(0, 30, 320, 2, c.coral_dark);
    Theme::drawSmileFace(g, 19, 15, 10);
    g.setFont(Fonts::body());
    g.setTextColor(TFT_WHITE, c.coral);
    g.drawString("小小故事盒", 36, 7);
    Theme::drawHallIcon(g, ctx().hall, c.coral);
    Theme::drawChildLockBadge(g, ctx().child_locked, c.coral);
}

void iconNote(lgfx::LGFXBase& g, int x, int y, uint16_t color) {
    const auto& c = Theme::colors();
    g.fillCircle(x + 6, y + 14, 5, color);
    g.drawCircle(x + 6, y + 14, 5, c.ink);
    g.fillRect(x + 10, y + 2, 3, 14, c.ink);
    g.fillRect(x + 13, y + 2, 7, 4, c.ink);
}

void iconFolder(lgfx::LGFXBase& g, int x, int y, uint16_t color) {
    const auto& c = Theme::colors();
    g.fillRect(x, y + 2, 10, 5, color);
    g.drawRect(x, y + 2, 10, 5, c.ink);
    g.fillRoundRect(x, y + 5, 22, 15, 3, color);
    g.drawRoundRect(x, y + 5, 22, 15, 3, c.ink);
}

void iconBook(lgfx::LGFXBase& g, int y, uint16_t color) {
    const auto& c = Theme::colors();
    g.fillRoundRect(22, y + 8, 20, 22, 3, color);
    g.drawRoundRect(22, y + 8, 20, 22, 3, c.ink);
    g.fillRect(25, y + 8, 3, 22, c.ink);
}

void drawRowCard(lgfx::LGFXBase& g, int y, bool selected) {
    const auto& c = Theme::colors();
    if (selected) g.fillRoundRect(13, y + 3, 300, 38, 6, c.ink);
    g.fillRoundRect(10, y, 300, 38, 6, selected ? c.ink : TFT_WHITE);
    g.fillRoundRect(12, y + 2, 296, 34, 5, selected ? c.yellow : TFT_WHITE);
    if (!selected) g.drawRoundRect(10, y, 300, 38, 6, c.track_border);
}

// Rows of one directory of the catalog's story tree. Every row borrows its
// label from the immutable snapshot, so a listing costs one indexed lookup per
// visible row: no per-directory copy, no sort, no label/path strings.
class StorySource final : public UI::ListSource {
public:
    StorySource(CatalogPtr catalog, uint32_t directory)
        : catalog_(std::move(catalog)), directory_(directory) {}

    UI::Index count() const noexcept override {
        const auto* node = catalog_ ? catalog_->directory(directory_) : nullptr;
        return node ? node->child_count : 0;
    }

    std::optional<UI::RowView> rowAt(UI::Index pos) const noexcept override {
        const auto* node = catalog_ ? catalog_->directory(directory_) : nullptr;
        if (!node || pos >= node->child_count) return std::nullopt;
        const auto& child = catalog_->children[node->first_child + pos];
        if (child.directory) {
            const auto* entry = catalog_->directory(child.node);
            if (!entry) return std::nullopt;
            const auto badge = entry->descendants > 0xFFFFu ? 0xFFFFu : entry->descendants;
            return UI::RowView{child.node, entry->name, true, static_cast<uint16_t>(badge)};
        }
        if (child.node >= catalog_->stories.size()) return std::nullopt;
        return UI::RowView{child.node, catalog_->stories[child.node].title, false, 0};
    }

private:
    CatalogPtr catalog_;
    uint32_t directory_ = 0;
};

class StoryListPage final : public Page {
public:
    const char* id() const override { return "story-list"; }

    void enter() override {
        if (!catalog_) catalog_ = App::catalog();
        directory_ = catalog_ ? catalog_->root_directory : 0;
        invalidate();
        if (!ctx().catalog_ready) requestScan();
        else reload(0);
    }

    void leave() override {
        // Let a rescan retire the old snapshot while this page is off-screen;
        // enter() picks the current one up again.
        list_.reset();
        catalog_.reset();
        directory_ = 0;
    }

    void handle(const Event& event) override {
        const auto total = list_.count();
        if (!total) {
            if (event.key == Key::SetLong || event.key == Key::OkDouble ||
                event.key == Key::Home || event.key == Key::HomeLong) goHome();
            return;
        }
        const int step = navStep(event);
        if (step) {
            list_.step(step);
            return;
        }
        switch (event.key) {
            case Key::Next: list_.step(1); break;  // legacy board
            case Key::Prev: list_.step(-1); break;
            case Key::Ok:
            case Key::Set:
                activate();
                break;
            case Key::OkLong:
            case Key::OkDouble:
                ascend();
                break;
            case Key::Home:
            case Key::HomeLong:
            case Key::SetLong:
                goHome();
                break;
            default: break;
        }
    }

    void tick(uint32_t) override {
        auto latest = App::catalog();
        if (latest == catalog_) return;
        // The catalog was republished: keep the folder we were browsing when it
        // still exists, otherwise fall back to the root.
        const auto* node = catalog_ ? catalog_->directory(directory_) : nullptr;
        const std::string path = node ? node->path : std::string();
        catalog_ = std::move(latest);
        directory_ = catalog_ ? catalog_->directoryForPath(path) : 0;
        reload(list_.selected());
    }

    void draw() override {
        auto& g = Display::canvas();
        const auto& c = Theme::colors();
        g.fillScreen(c.paper);
        drawTopBar(g);

        const auto total = list_.count();
        g.fillRect(8, kListRowY, 306, kListRowHeight * kVisibleRows, c.paper);
        for (int row = 0; row < kVisibleRows; ++row) {
            const auto index = static_cast<UI::Index>(row);
            const auto item = list_.visibleRow(index);
            if (!item) break;
            drawRow(g, kListRowY + row * kListRowHeight, *item, list_.highlighted(index));
        }

        g.setFont(Fonts::small());
        g.setTextColor(c.text, c.paper);
        char hint[256];
        if (!total) {
            std::snprintf(hint, sizeof(hint), "这个文件夹没有故事");
        } else {
            char trail[160];
            buildCrumb(trail, sizeof(trail));
            std::snprintf(hint, sizeof(hint), "%s · OK进入/播放 · 长按OK返回", trail);
        }
        char line[192];
        Theme::fitText(g, hint, 304, line, sizeof(line));
        g.drawCenterString(line, 160, 214);
    }

private:
    // "故事 / 分类 / 子目录", assembled from the node chain into a fixed buffer
    // so drawing never allocates.
    void buildCrumb(char* out, std::size_t size) const {
        if (!out || !size) return;
        out[0] = '\0';
        const auto* node = catalog_ ? catalog_->directory(directory_) : nullptr;
        if (!node || node->depth == 0) {
            std::snprintf(out, size, "故事");
            return;
        }
        const Media::DirectoryNode* chain[8] = {};
        int count = 0;
        for (auto* walk = node; walk && walk->depth > 0 && count < 8;
             walk = catalog_->directory(walk->parent)) {
            chain[count++] = walk;
        }
        std::size_t used = 0;
        for (int i = count - 1; i >= 0 && used + 1 < size; --i) {
            const int written = std::snprintf(out + used, size - used, "%s%s",
                                              used ? " / " : "", chain[i]->name.c_str());
            if (written < 0) { out[used] = '\0'; break; }
            const auto added = static_cast<std::size_t>(written);
            used = added >= size - used ? size - 1 : used + added;
        }
    }

    void reload(UI::Index preferred) {
        if (!catalog_) {
            list_.reset();
            invalidate();
            return;
        }
        // A rescan can drop the folder we were browsing.
        if (!catalog_->directory(directory_)) directory_ = catalog_->root_directory;
        list_.bind(std::make_shared<const StorySource>(catalog_, directory_), preferred);
        invalidate();
    }

    void ascend() {
        const auto* node = catalog_ ? catalog_->directory(directory_) : nullptr;
        if (!node || node->depth == 0) {
            goHome();
            return;
        }
        directory_ = node->parent;
        reload(0);
    }

    void activate() {
        const auto item = list_.current();
        if (!item) return;
        if (item->directory) {
            directory_ = item->node;
            reload(0);
        } else {
            openStory(item->node);
        }
    }

    void drawRow(lgfx::LGFXBase& g, int y, const UI::RowView& item, bool selected) {
        const auto& c = Theme::colors();
        const uint16_t background = selected ? c.yellow : TFT_WHITE;
        drawRowCard(g, y, selected);

        const bool playing = !item.directory && currentStory() == static_cast<int>(item.node);
        const Media::StoryKind kind =
            (!item.directory && catalog_ && item.node < catalog_->stories.size())
                ? catalog_->stories[item.node].kind
                : Media::StoryKind::Audio;

        if (item.directory) {
            iconFolder(g, 24, y + 10, selected ? c.coral : c.aqua);
        } else if (kind == Media::StoryKind::Audio) {
            iconNote(g, 24, y + 8, playing ? c.coral : (selected ? c.coral : c.aqua));
        } else {
            iconBook(g, y, playing ? c.coral : (selected ? c.coral : c.aqua));
        }

        char title[96];
        Theme::fitText(g, item.title, 178, title, sizeof(title));
        g.setFont(Fonts::title());
        g.setTextColor(playing ? c.coral : c.text, background);
        g.drawString(title, 52, y + 9);

        g.setFont(Fonts::small());
        if (item.directory) {
            char suffix[20];
            std::snprintf(suffix, sizeof(suffix), "%u个", static_cast<unsigned>(item.count));
            g.setTextColor(c.text, background);
            g.drawRightString(suffix, 296, y + 14);
        } else if (playing) {
            g.setTextColor(c.coral, background);
            g.drawRightString("播放中", 296, y + 14);
        }
    }

    void requestScan() {
        auto& g = Display::canvas();
        const auto& c = Theme::colors();
        g.fillScreen(c.paper);
        drawTopBar(g);
        Theme::drawSmileFace(g, 160, 96, 16);
        g.setFont(Fonts::title());
        g.setTextColor(c.text, c.paper);
        g.drawCenterString("正在整理故事", 160, 132);
        g.setFont(Fonts::small());
        g.drawCenterString("请勿拔出 TF 卡", 160, 160);
        Display::present(true);
        const bool ok = refreshCatalog();
        ctx().catalog_ready = ok;
        catalog_ = App::catalog();
        directory_ = catalog_ ? catalog_->root_directory : 0;
        reload(0);
        if (!ok) notify("扫描失败，请检查 TF 卡");
    }

    CatalogPtr catalog_;
    uint32_t directory_ = 0;
    UI::VirtualList list_;
};

class StoryPlayerPage final : public Page {
public:
    const char* id() const override { return "story-player"; }

    void setStory(std::size_t index) { index_ = index; }

    void enter() override {
        s_story_page_active = true;
        catalog_ = App::catalog();
        shown_panel_ = -2;
        image_ok_ = true;
        started_ = false;
        last_generation_ = 0;
        timeline_ = Media::Timeline{};
        view_.reset(nowMs());
        start();
        invalidate();
    }

    void leave() override {
        s_story_page_active = false;
        if (started_) {
            stopPlayback();
            started_ = false;
        }
        setCurrentStory(-1);
        setNowPlaying("idle", "");
        // Release the story table, its timeline and the player's own buffers:
        // nothing here is needed until the next open.
        catalog_.reset();
        timeline_ = Media::Timeline{};
    }

    void handle(const Event& event) override {
        // Encoder board: rotation is volume. 8-key board: MINUS/ADD are handled
        // globally in app.cpp and delta is always zero.
        if (event.delta) {
            stepVolume(event.delta);
            return;
        }
        switch (event.key) {
            case Key::Ok:
            case Key::Set: {
                const auto snapshot = playback().snapshot();
                pausePlayback(snapshot.state == Audio::PlaybackState::Playing);
                break;
            }
            case Key::Right:
            case Key::Left:
            case Key::Next:  // legacy board
            case Key::Prev: {
                if (!catalog_ || catalog_->stories.empty()) break;
                if ((event.key == Key::Right || event.key == Key::Left) && event.repeat) break;
                const int count = static_cast<int>(catalog_->stories.size());
                const int direction = (event.key == Key::Right || event.key == Key::Next) ? 1 : -1;
                index_ = static_cast<std::size_t>(
                    wrap(static_cast<int>(index_) + direction, count));
                shown_panel_ = -2;
                start();
                invalidate();
                break;
            }
            case Key::OkLong:
            case Key::NextLong:
            case Key::PrevLong:
                stopPlayback();
                started_ = false;
                setCurrentStory(-1);
                popPage();
                break;
            case Key::Home:
            case Key::HomeLong:
            case Key::SetLong:
                goHome();
                break;
            default: break;
        }
    }

    void tick(uint32_t now) override {
        if (!started_ || !catalog_ || index_ >= catalog_->stories.size()) return;
        if (Video::busy()) return;
        const auto snapshot = playback().snapshot();
        if (waiting_audio_) {
            if (!waiting_since_) waiting_since_ = now;
            // The decoder raises the generation once the queued play request is
            // executed. If that never happens (the request was coalesced away),
            // stop blocking the page; a late start still lands as a generation
            // change and repaints through the normal path below.
            const bool queued = snapshot.generation == awaiting_generation_ &&
                                snapshot.state != Audio::PlaybackState::Failed;
            if (queued && now - waiting_since_ < kAudioHandoffTimeoutMs) return;
            waiting_audio_ = false;
            waiting_since_ = 0;
            if (queued) notify("音频启动超时，可重新选择故事");
        }
        if (snapshot.generation != last_generation_) {
            last_generation_ = snapshot.generation;
            invalidate();
        }
        const uint32_t seconds = snapshot.sample_rate ? snapshot.submitted_frames / snapshot.sample_rate : 0;
        if (seconds != drawn_second_) invalidate();
        if (snapshot.state == Audio::PlaybackState::Ended && snapshot.generation != ended_generation_ &&
            snapshot.generation > 0) {
            ended_generation_ = snapshot.generation;
            stopPlayback();
            started_ = false;
            setCurrentStory(-1);
            popPage();
            return;
        }
        if (catalog_->stories[index_].kind == Media::StoryKind::Audio) {
            view_.tick(audioModel(), now);
            if (view_.dirty()) {
                view_.clearDirty();
                invalidate();
            }
        }
        drawn_second_ = seconds;
    }

    void draw() override {
        auto& g = Display::canvas();
        const auto& c = Theme::colors();
        const Media::Story* story = (catalog_ && index_ < catalog_->stories.size())
                                        ? &catalog_->stories[index_]
                                        : nullptr;

        if (!story) {
            g.fillScreen(c.paper);
            drawTopBar(g);
            g.setFont(Fonts::title());
            g.setTextColor(c.text, c.paper);
            g.drawCenterString("没有故事", 160, 110);
            return;
        }

        if (story->kind == Media::StoryKind::Audio) {
            // The Arduino audio-story page reused the full music player layout;
            // only the cover label and category badge changed.
            view_.draw(g, audioModel());
            return;
        }

        const auto snapshot = playback().snapshot();
        const uint32_t seconds = snapshot.sample_rate ? snapshot.submitted_frames / snapshot.sample_rate : 0;
        int panel = -1;
        if (!timeline_.panels().empty()) panel = timeline_.atSeconds(seconds);

        if (panel >= 0 && panel != shown_panel_) {
            g.fillScreen(TFT_BLACK);
            image_ok_ = Display::drawStoryImage(storageGate(), Storage::SdVolume::root,
                                                timeline_.panels()[panel].path);
            if (!image_ok_) {
                g.fillScreen(TFT_BLACK);
                g.setFont(Fonts::body());
                g.setTextColor(TFT_WHITE, TFT_BLACK);
                g.drawCenterString("插画读取失败", 160, 110);
            }
            shown_panel_ = panel;
        } else if (panel < 0) {
            if (shown_panel_ != -3) {
                g.fillScreen(c.paper);
                Theme::setTopBarColor(c.coral);
                drawTopBar(g);
                Theme::drawSmileFace(g, 160, 92, 18);
                char title[96];
                Theme::fitText(g, story->title.c_str(), 280, title, sizeof(title));
                g.setFont(Fonts::title());
                g.setTextColor(c.text, c.paper);
                g.drawCenterString(title, 160, 138);
                shown_panel_ = -3;
            }
        }

        // Control bar: same geometry as the Arduino story bar.
        g.fillRect(0, 202, 320, 38, c.ink);
        g.fillRect(0, 202, 320, 3, c.yellow);
        g.fillRoundRect(6, 207, 26, 26, 8, c.button_border);

        const bool playing = snapshot.state == Audio::PlaybackState::Playing;
        g.fillRoundRect(8, 209, 22, 22, 6, c.yellow);
        if (playing) {
            g.fillRect(15, 214, 3, 12, c.ink);
            g.fillRect(21, 214, 3, 12, c.ink);
        } else {
            g.fillTriangle(15, 214, 15, 226, 24, 220, c.ink);
        }

        char title[96];
        Theme::fitText(g, story->title.c_str(), 190, title, sizeof(title));
        g.setFont(Fonts::story());
        g.setTextColor(TFT_WHITE, c.ink);
        g.drawString(title, 38, 207);

        char page[32];
        if (!timeline_.panels().empty()) {
            std::snprintf(page, sizeof(page), "%02d/%02d", panel + 1,
                          static_cast<int>(timeline_.panels().size()));
        } else {
            std::snprintf(page, sizeof(page), "%02u:%02u",
                          static_cast<unsigned>(seconds / 60), static_cast<unsigned>(seconds % 60));
        }
        g.setFont(Fonts::small());
        g.setTextColor(c.yellow, c.ink);
        g.drawRightString(page, 312, 208);

        drawn_second_ = seconds;
    }

private:
    void start() {
        if (!catalog_ || index_ >= catalog_->stories.size()) return;
        if (!playbackAllowed() || !storyAllowed(index_)) {
            notify("该故事已被家长限制");
            return;
        }
        const auto& story = catalog_->stories[index_];
        timeline_ = Media::Timeline{};
        if (story.kind == Media::StoryKind::Illustrated && !story.timeline.empty()) {
            if (!timeline_.load(storageGate(), Storage::SdVolume::root, story.timeline)) {
                timeline_ = Media::Timeline{};
                notify("时间轴读取失败");
            }
        }
        uint64_t request = 0;
        awaiting_generation_ = playback().snapshot().generation;
        waiting_audio_ = Video::busy();
        waiting_since_ = 0;
        if (Video::playAudio(playback(), story.audio.c_str(), true, request) == ESP_OK) {
            started_ = true;
            ended_generation_ = 0;
            last_generation_ = 0;
            drawn_second_ = 0xFFFFFFFF;
            setCurrentStory(static_cast<int>(index_));
            setNowPlaying("story", story.title.c_str());
        } else {
            started_ = false;
            setCurrentStory(-1);
            setNowPlaying("idle", "");
            notify("故事音频加载失败");
        }
    }

    PlayerViewData audioModel() const {
        const auto snapshot = playback().snapshot();
        const Media::Story* story = (catalog_ && index_ < catalog_->stories.size())
                                        ? &catalog_->stories[index_]
                                        : nullptr;
        PlayerViewData model{};
        model.title = story ? story->title.c_str() : "";
        model.category = (story && !story->category.empty()) ? story->category.c_str() : "音频故事";
        model.cover_label = "音频故事";
        model.has_track = story != nullptr;
        model.playing = snapshot.state == Audio::PlaybackState::Playing ||
                        snapshot.state == Audio::PlaybackState::Draining;
        model.paused = snapshot.state == Audio::PlaybackState::Paused;
        model.seconds = snapshot.sample_rate ? snapshot.submitted_frames / snapshot.sample_rate : 0;
        model.duration = snapshot.duration;
        model.bitrate = snapshot.bitrate;
        model.index = static_cast<int>(index_);
        model.count = catalog_ ? static_cast<int>(catalog_->stories.size()) : 0;
        model.volume = ctx().volume;
        return model;
    }

    std::size_t index_ = 0;
    CatalogPtr catalog_;
    Media::Timeline timeline_;
    int shown_panel_ = -2;
    bool image_ok_ = true;
    bool started_ = false;
    bool waiting_audio_ = false;
    uint32_t waiting_since_ = 0;
    uint64_t awaiting_generation_ = 0;
    uint64_t last_generation_ = 0;
    uint64_t ended_generation_ = 0;
    uint32_t drawn_second_ = 0xFFFFFFFF;
    PlayerView view_;
};

StoryListPage& storyListInstance() { static StoryListPage instance; return instance; }
StoryPlayerPage& storyPlayerInstance() { static StoryPlayerPage instance; return instance; }

}  // namespace

void openStory(std::size_t index) {
    auto& page = storyPlayerInstance();
    page.setStory(index);
    // BLE "ctrl story" can arrive while the story page is already open. Pushing
    // the singleton again would put the same object on the stack twice, so
    // restart the open page in place instead.
    if (s_story_page_active) {
        page.enter();
        return;
    }
    pushPage(createStoryPlayerPage());
}

Page* createStoryListPage() { return &storyListInstance(); }
Page* createStoryPlayerPage() { return &storyPlayerInstance(); }

}  // namespace App
