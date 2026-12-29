#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace Voice {

struct RecordRequest {
    int16_t* buffer = nullptr;            // 16 kHz mono output, caller-owned (PSRAM)
    std::size_t capacity_frames = 0;
    std::size_t pre_roll_ms = 300;        // audio kept before speech onset
    std::size_t tail_silence_ms = 600;    // VAD end-of-speech silence
    std::size_t max_ms = 15000;           // hard recording cap
    std::size_t min_ms = 300;             // ignore shorter captures
    const std::atomic<bool>* cancel = nullptr;  // abort (gate flip / error)
    const std::atomic<bool>* stop = nullptr;    // OK pressed: finish utterance now
};

struct RecordResult {
    bool ok = false;
    bool canceled = false;
    bool no_speech = false;
    bool truncated = false;
    std::size_t frames = 0;
    uint32_t speech_end_ms = 0;
    int peak = 0;
    int noise_rms = 0;
};

// Records one utterance through Audio::Engine RX 16 kHz (mono). Simple energy
// VAD with adaptive noise floor: waits for 2 speech frames, ends after
// tail_silence_ms of silence, honours cancel/stop, trims leading silence to
// pre_roll_ms. Blocking; call from the voice worker task.
class MicInput {
public:
    static constexpr uint32_t kSampleRate = 16000;
    RecordResult record(const RecordRequest& request);
};

}  // namespace Voice
