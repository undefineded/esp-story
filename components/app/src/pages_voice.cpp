#include "app_context.h"
#include "app_page.h"
#include "app_services.h"
#include "app_theme.h"
#include "display.h"
#include "fonts.h"

#include <cstdio>
#include <cstring>
#include <string>

namespace App {
namespace {

const char* stateTitle(const Ai::SessionSnapshot& snap) {
    switch (snap.state) {
        case Ai::SessionState::Listening: return "我在听…";
        case Ai::SessionState::Recognizing: return "正在识别…";
        case Ai::SessionState::Thinking: return "我想一想…";
        case Ai::SessionState::Speaking: return "我在回答…";
        case Ai::SessionState::LocalIntent: return "好的";
        case Ai::SessionState::Prompt: return "请听提示";
        case Ai::SessionState::Error: return "出了点小问题";
        case Ai::SessionState::Done: return "好啦";
        default: return voiceConfigured() ? "按 OK 开始说话" : "语音功能还没有开通";
    }
}

void drawWrapped(lgfx::LGFXBase& g, const char* text, int x, int y, int max_width, int line_height,
                 int max_lines) {
    if (!text || !max_lines) return;
    std::string line;
    int line_index = 0;
    const char* p = text;
    while (*p && line_index < max_lines) {
        unsigned char lead = static_cast<unsigned char>(*p);
        int len = 1;
        if ((lead & 0xE0) == 0xC0) len = 2;
        else if ((lead & 0xF0) == 0xE0) len = 3;
        else if ((lead & 0xF8) == 0xF0) len = 4;
        const char* next = p + 1;
        for (int i = 1; i < len && *next; ++i) ++next;
        std::string candidate = line;
        candidate.append(p, static_cast<std::size_t>(next - p));
        if (!line.empty() && g.textWidth(candidate.c_str()) > max_width) {
            g.drawString(line.c_str(), x, y + line_index * line_height);
            ++line_index;
            line.assign(p, static_cast<std::size_t>(next - p));
            if (line_index >= max_lines) break;
        } else {
            line = candidate;
        }
        p = next;
        if (*p == '\n') {
            g.drawString(line.c_str(), x, y + line_index * line_height);
            ++line_index;
            line.clear();
            ++p;
        }
    }
    if (!line.empty() && line_index < max_lines) {
        g.drawString(line.c_str(), x, y + line_index * line_height);
    }
}

class VoicePage final : public Page {
public:
    const char* id() const override { return "voice"; }

    void enter() override {
        last_poll_ms_ = 0;
        invalidate();
    }

    void handle(const Event& event) override {
        if (!voiceAvailable()) {
            if (event.key == Key::Ok || event.key == Key::Home || event.key == Key::HomeLong ||
                event.key == Key::OkLong) {
                goHome();
            }
            return;
        }
        if (voiceCandidateCount() > 0) {
            if (event.key == Key::Up) {
                voiceCandidateMove(-1);
                invalidate();
                return;
            }
            if (event.key == Key::Down) {
                voiceCandidateMove(1);
                invalidate();
                return;
            }
            if (event.key == Key::Ok) {
                voiceCandidateConfirm();
                return;
            }
        }
        switch (event.key) {
            case Key::Ok:
            case Key::Set:
                voiceToggleKey();
                invalidate();
                break;
            case Key::OkLong:
            case Key::SetLong:
                popPage();
                break;
            case Key::Home:
            case Key::HomeLong:
                goHome();
                break;
            default:
                break;
        }
    }

    void tick(uint32_t now) override {
        if (now - last_poll_ms_ < 80) return;
        last_poll_ms_ = now;
        const auto snap = voiceSnapshot();
        const int candidates = voiceCandidateCount();
        const int selected = voiceCandidateSelected();
        const bool active = snap.active || candidates > 0;
        if (active || last_active_ || std::strcmp(snap.reply, last_reply_) != 0 ||
            std::strcmp(snap.user_text, last_user_) != 0 || snap.state != last_state_ ||
            selected != last_selected_ || candidates != last_candidates_) {
            std::snprintf(last_reply_, sizeof(last_reply_), "%s", snap.reply);
            std::snprintf(last_user_, sizeof(last_user_), "%s", snap.user_text);
            last_state_ = snap.state;
            last_active_ = active;
            last_candidates_ = candidates;
            last_selected_ = selected;
            invalidate();
        }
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
        g.drawString("语音小伙伴", 36, 7);
        Theme::drawHallIcon(g, ctx().hall, c.coral);
        Theme::drawChildLockBadge(g, ctx().child_locked, c.coral);

        if (!voiceAvailable()) {
            g.setFont(Fonts::title());
            g.setTextColor(c.text, c.paper);
            g.drawCenterString("语音功能未启用", 160, 96);
            g.setFont(Fonts::body());
            g.drawCenterString("当前固件未开启 CONFIG_STORYBOX_AI", 160, 136);
            return;
        }

        const auto snap = voiceSnapshot();
        const int candidate_count = voiceCandidateCount();
        const bool listening = snap.state == Ai::SessionState::Listening;
        const uint16_t title_color = listening ? c.blue : c.text;

        // State line.
        g.setFont(Fonts::title());
        g.setTextColor(title_color, c.paper);
        g.drawCenterString(stateTitle(snap), 160, 36);
        if (snap.active || snap.status[0]) {
            g.setFont(Fonts::small());
            g.setTextColor(c.text, c.paper);
            const char* status = snap.status[0] ? snap.status : "";
            char fitted[64];
            Theme::fitText(g, status, 280, fitted, sizeof(fitted));
            g.drawCenterString(fitted, 160, 62);
        }

        // Recognised user text.
        g.fillRoundRect(12, 80, 296, 34, 8, TFT_WHITE);
        g.drawRoundRect(12, 80, 296, 34, 8, c.track_border);
        g.setFont(Fonts::body());
        g.setTextColor(c.text, TFT_WHITE);
        char line[320];
        if (snap.user_text[0]) {
            std::snprintf(line, sizeof(line), "你说：%s", snap.user_text);
        } else if (listening) {
            std::snprintf(line, sizeof(line), "请对故事盒说话…");
        } else {
            std::snprintf(line, sizeof(line), "按 OK 说一句话");
        }
        char fitted[320];
        Theme::fitText(g, line, 280, fitted, sizeof(fitted));
        g.drawString(fitted, 22, 86);

        // Reply / candidates panel.
        g.fillRoundRect(12, 118, 296, 94, 8, TFT_WHITE);
        g.drawRoundRect(12, 118, 296, 94, 8, c.track_border);
        g.setFont(Fonts::body());
        if (candidate_count > 0) {
            g.setTextColor(c.text, TFT_WHITE);
            g.drawString("找到几个，你想听哪一个？", 22, 122);
            const int selected = voiceCandidateSelected();
            g.setFont(Fonts::small());
            for (int i = 0; i < candidate_count && i < 3; ++i) {
                const int y = 142 + i * 20;
                char row[96];
                std::snprintf(row, sizeof(row), "%d. %s", i + 1, voiceCandidateTitle(i));
                char fitted_row[96];
                Theme::fitText(g, row, 260, fitted_row, sizeof(fitted_row));
                if (i == selected) {
                    g.fillRoundRect(20, y - 1, 280, 19, 4, c.yellow);
                    g.setTextColor(c.ink, c.yellow);
                } else {
                    g.setTextColor(c.text, TFT_WHITE);
                }
                g.drawString(fitted_row, 26, y);
            }
        } else {
            g.setTextColor(c.text, TFT_WHITE);
            if (snap.reply[0]) {
                drawWrapped(g, snap.reply, 22, 124, 276, 20, 4);
            } else if (snap.state == Ai::SessionState::Error || snap.state == Ai::SessionState::Idle ||
                       snap.state == Ai::SessionState::Done) {
                const char* hint = snap.state == Ai::SessionState::Error
                                       ? "按 OK 再试一次，HOME 返回"
                                       : "按 OK 继续说话，HOME 返回";
                g.setTextColor(Theme::rgb(0x647b79), TFT_WHITE);
                g.drawString(hint, 22, 152);
            } else if (listening) {
                g.setTextColor(Theme::rgb(0x647b79), TFT_WHITE);
                g.drawString("说完会自动停，按 OK 也可以结束", 22, 152);
            }
        }

        // Footer hint.
        g.setFont(Fonts::small());
        g.setTextColor(Theme::rgb(0x647b79), c.paper);
        g.drawString("OK 说话/打断", 12, 220);
        g.drawRightString("长按OK 返回", 308, 220);
        (void)c;
    }

private:
    uint32_t last_poll_ms_ = 0;
    char last_reply_[1024] = {};
    char last_user_[256] = {};
    Ai::SessionState last_state_ = Ai::SessionState::Idle;
    bool last_active_ = false;
    int last_candidates_ = 0;
    int last_selected_ = 0;
};

VoicePage& voicePageInstance() {
    static VoicePage instance;
    return instance;
}

}  // namespace

Page* createVoicePage() { return &voicePageInstance(); }

}  // namespace App
