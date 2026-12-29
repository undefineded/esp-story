#pragma once
#include <cstdint>

// P1 RX-only microphone verification probe. Enabled by
// CONFIG_STORYBOX_VOICE_RECORD_DIAG in peripheral diagnostic builds: records
// `seconds` of 16 kHz mono PCM from the ICS-43434 through Audio::Engine and
// saves /sdcard/voice_probe_16k.wav for PC transcription via DeepSeek ASR.
bool runVoiceRecordProbe(uint32_t seconds = 5);
