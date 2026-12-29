#pragma once
#include <cstddef>
#include <cstdint>

namespace Ai {

// ---- EEPROM layout (AT24C512C, first 2 KiB used) -----------------------------
//   Slot A @ 0x0000, Slot B @ 0x0400, each 1024 bytes.
//   Blob (336 B):
//     magic[4] "SBAI" | version u8 | seq u32 LE | payload_len u16 LE
//     payload[321]: api_key[160] base_url[96] model[32] voice[8] wake_word[24] flags u8
//     crc32 u32 LE over magic..payload
inline constexpr std::size_t kSlotSize = 1024;
inline constexpr std::size_t kSlotOffset[2] = {0x0000, 0x0400};
inline constexpr uint8_t kBlobVersion = 1;
inline constexpr std::size_t kApiKeySize = 160;
inline constexpr std::size_t kBaseUrlSize = 96;
inline constexpr std::size_t kModelSize = 32;
inline constexpr std::size_t kVoiceSize = 8;
inline constexpr std::size_t kWakeWordSize = 24;
inline constexpr std::size_t kPayloadSize =
    kApiKeySize + kBaseUrlSize + kModelSize + kVoiceSize + kWakeWordSize + 1;
inline constexpr std::size_t kHeaderSize = 4 + 1 + 4 + 2;
inline constexpr std::size_t kBlobSize = kHeaderSize + kPayloadSize + 4;
static_assert(kBlobSize <= kSlotSize, "AiBlob must fit its slot");

inline constexpr const char* kDefaultBaseUrl = "https://api.deepseek.com";
inline constexpr const char* kDefaultModel = "deepseek-flash";
inline constexpr const char* kDefaultVoice = "stella";
inline constexpr const char* kDefaultWakeWord = "你好小安";

// flags bit meanings
inline constexpr uint8_t kFlagSafetyCheck = 0x01;  // send safety_check low with chat
inline constexpr uint8_t kFlagVoiceEnabled = 0x02; // allow voice page / entry
inline constexpr uint8_t kFlagWakeWord = 0x04;     // offline wake word enabled (P4)
inline constexpr uint8_t kFlagsMask = 0x07;
inline constexpr uint8_t kDefaultFlags = kFlagSafetyCheck | kFlagVoiceEnabled;

struct AiSettings {
    char api_key[kApiKeySize]{};
    char base_url[kBaseUrlSize]{};
    char model[kModelSize]{};
    char voice[kVoiceSize]{};
    char wake_word[kWakeWordSize]{};
    uint8_t flags = kDefaultFlags;
};

AiSettings defaultSettings();

// Storage abstraction keeps AiConfig host-testable and free of IDF headers.
// read/write return 0 on success (esp_err_t also satisfies this contract).
class AiStorage {
public:
    virtual ~AiStorage() = default;
    virtual int read(std::size_t offset, uint8_t* data, std::size_t size) = 0;
    virtual int write(std::size_t offset, const uint8_t* data, std::size_t size) = 0;
};

uint32_t crc32(const uint8_t* data, std::size_t size);

// Ensures string termination, trims the key, replaces empty/unknown fields
// with defaults. Never rejects a syntactically odd key: the server is the
// authority on whether the credential works.
void sanitizeSettings(AiSettings& settings);

// Encodes one blob. Returns kBlobSize, or 0 when capacity is too small.
std::size_t encodeBlob(const AiSettings& settings, uint32_t seq, uint8_t* out,
                       std::size_t capacity);

// Validates magic/version/payload length/CRC/termination. Returns false on any
// mismatch; out/seq are untouched when false.
bool decodeBlob(const uint8_t* data, std::size_t size, AiSettings* out, uint32_t* seq);

// Last four characters of the key, or an empty string when unconfigured. This
// is the only key-derived value the status route is allowed to expose.
void keyTail(const char* api_key, char* out, std::size_t capacity);

// Double-slot A/B store. A write always targets the inactive slot, is read back
// and verified, and only then becomes the active configuration in RAM.
class AiConfig {
public:
    // Reads both slots and selects the CRC-valid one with the highest seq.
    // Missing/corrupt storage leaves defaults loaded and ready()==false.
    bool load(AiStorage& storage);
    // Writes the other slot (seq+1), verifies the readback, then updates RAM.
    bool save(AiStorage& storage, const AiSettings& next);
    // Invalidates both slots (zeroed magic) and wipes RAM.
    bool clear(AiStorage& storage);

    bool ready() const { return ready_; }
    bool configured() const { return configured_; }
    const AiSettings& settings() const { return settings_; }
    uint32_t seq() const { return seq_; }
    uint8_t activeSlot() const { return slot_; }
    const char* keyTail() const { return tail_; }

private:
    bool loadSlot(AiStorage& storage, uint8_t slot, AiSettings* out, uint32_t* seq) const;
    void refreshStatus();
    AiSettings settings_{};
    uint32_t seq_ = 0;
    uint8_t slot_ = 0;
    bool ready_ = false;
    bool configured_ = false;
    char tail_[5]{};
};

}  // namespace Ai
