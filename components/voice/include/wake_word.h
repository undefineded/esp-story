#pragma once
#include <cstdint>

namespace Voice {

enum class WakeEvent : uint8_t { None, Detected, Error };

// P4 offline wake word ("你好小安" / wn9_nihaoxiaoan_tts2 on esp-sr WakeNet9).
// This interface only emits events; it never outputs text and never decides
// whether a session may start - the caller must still run App::voiceGate().
class WakeWord {
public:
    // Loads the AFE + WakeNet model. Returns false (and stays inactive) when
    // esp-sr is not linked or the model resources are missing; button entry
    // continues to work in that case.
    bool begin(const char* phrase);
    void end();
    // Non-blocking; call from the app loop. Returns Detected once per wake.
    WakeEvent poll();
    bool active() const;
    const char* phrase() const;
private:
    bool active_ = false;
    bool pending_ = false;
    char phrase_[24]{};
};

}  // namespace Voice
