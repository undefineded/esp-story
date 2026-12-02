#include "app_context.h"
#include "app_page.h"
#include "app_services.h"
#include "app_theme.h"
#include "bird_player.h"
#include "display.h"
#include "fonts.h"

#include <cstdio>

namespace App {
namespace {

int wrapSlot(int value, int count) {
    value %= count;
    return value < 0 ? value + count : value;
}

class BirdPage final : public Page {
public:
    const char* id() const override { return "bird"; }

    void enter() override {
        Bird::player().stop();
        volume_ = Bird::player().volume();
        slot_ = 0;
        last_ms_ = 0;
        invalidate();
    }

    void leave() override { Bird::player().stop(); }

    void handle(const Event& event) override {
        if (event.delta) {
            select(slot_ + (event.delta > 0 ? 1 : -1));
            return;
        }
        if (event.volume) {
            int next = static_cast<int>(volume_) + event.volume * 5;
            if (next < 0) next = 0;
            if (next > 100) next = 100;
            volume_ = static_cast<uint8_t>(next);
            Bird::player().setVolume(volume_);
            invalidate();
            return;
        }
        switch (event.key) {
            case Key::Next:
                select(slot_ + 10);
                break;
            case Key::Prev:
                select(slot_ - 10);
                break;
            case Key::Ok:
                toggle();
                break;
            case Key::OkLong:
                Bird::player().stop();
                popPage();
                break;
            case Key::Set:
                popPage();
                break;
            case Key::SetLong:
                goHome();
                break;
            default:
                break;
        }
    }

    void tick(uint32_t now) override {
        if (now - last_ms_ < 1000) return;
        last_ms_ = now;
        if (Bird::player().running()) invalidate();
    }

    void draw() override {
        auto& g = Display::canvas();
        const auto& c = Theme::colors();
        Theme::setTopBarColor(c.coral);
        g.fillScreen(c.paper);
        g.fillRect(0, 0, 320, 30, c.coral);
        g.fillRect(0, 30, 320, 2, c.coral_dark);
        Theme::drawSmileFace(g, 19, 15, 10);
        g.setFont(Fonts::body());
        g.setTextColor(TFT_WHITE, c.coral);
        g.drawString("鸟叫合成", 36, 7);
        g.drawRightString("2423 种", 310, 7);

        const int count = Bird::player().slotCount();
        char line[64];
        g.setFont(Fonts::title());
        g.setTextColor(c.text, c.paper);
        g.drawCenterString(Bird::player().slotName(slot_), 160, 48);

        // The efont subset may miss a rare bird character; the English common
        // name keeps the entry identifiable when that happens.
        g.setFont(Fonts::small());
        g.setTextColor(Theme::rgb(0x647b79), c.paper);
        g.drawCenterString(Bird::player().englishName(slot_), 160, 72);

        if (slot_ == 0) {
            std::snprintf(line, sizeof(line), "群鸟合唱 · 不是一个位置一种鸟");
        } else {
            std::snprintf(line, sizeof(line), "第 %d / %d 种", slot_, count - 1);
        }
        g.drawCenterString(line, 160, 94);

        if (Bird::player().running()) {
            std::snprintf(line, sizeof(line), "播放中 · 音量 %u%% · CPU %u%%", volume_,
                          static_cast<unsigned>(Bird::player().load() * 100.0f));
        } else {
            std::snprintf(line, sizeof(line), "按 OK 播放 · 音量 %u%%", volume_);
        }
        g.setFont(Fonts::body());
        g.setTextColor(c.text, c.paper);
        g.drawCenterString(line, 160, 116);

        g.setFont(Fonts::small());
        g.setTextColor(Theme::rgb(0x647b79), c.paper);
        g.drawCenterString("上下选择 · 左右跳 10 种", 160, 170);
        g.drawCenterString("OK 播放/停止 · HOME 返回", 160, 196);
        g.drawCenterString("MINUS / ADD 调音量", 160, 218);
    }

private:
    void select(int slot) {
        slot_ = wrapSlot(slot, Bird::player().slotCount());
        if (Bird::player().running()) startPlayer();
        invalidate();
    }

    void toggle() {
        if (Bird::player().running()) {
            Bird::player().stop();
        } else {
            startPlayer();
        }
        invalidate();
    }

    void startPlayer() {
        // Best effort: stop music/video so I2S is free. If something still holds
        // the channel, start() reports it and the page stays usable.
        stopPlayback();
        Bird::player().setVolume(volume_);
        if (!Bird::player().start(slot_)) notify("音频通道忙，稍后再试");
    }

    int slot_ = 0;
    uint8_t volume_ = 40;
    uint32_t last_ms_ = 0;
};

}  // namespace

Page* createBirdPage() {
    static BirdPage page;
    return &page;
}

}  // namespace App
