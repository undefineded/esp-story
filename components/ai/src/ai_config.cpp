#include "ai_config.h"

#include <cstring>

namespace Ai {
namespace {
constexpr size_t kHeaderMagic = 0;
constexpr size_t kHeaderVersion = 4;
constexpr size_t kHeaderSeq = 5;
constexpr size_t kHeaderLength = 9;
constexpr size_t kHeaderPayload = 11;
constexpr size_t kCrcOffset = kHeaderSize + kPayloadSize;

void put32le(uint8_t* out, uint32_t value) {
    out[0] = static_cast<uint8_t>(value & 0xFF);
    out[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
    out[2] = static_cast<uint8_t>((value >> 16) & 0xFF);
    out[3] = static_cast<uint8_t>((value >> 24) & 0xFF);
}

uint32_t get32le(const uint8_t* in) {
    return uint32_t(in[0]) | (uint32_t(in[1]) << 8) | (uint32_t(in[2]) << 16) |
           (uint32_t(in[3]) << 24);
}

void wipe(void* data, std::size_t size) {
    volatile uint8_t* bytes = static_cast<volatile uint8_t*>(data);
    for (std::size_t i = 0; i < size; ++i) bytes[i] = 0;
}

void copyField(char* dst, std::size_t capacity, const char* src) {
    if (!capacity) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    std::strncpy(dst, src, capacity - 1);
    dst[capacity - 1] = '\0';
}

void trimKey(char* key, std::size_t capacity) {
    if (!capacity) return;
    key[capacity - 1] = '\0';
    std::size_t begin = 0;
    while (key[begin] == ' ' || key[begin] == '\t' || key[begin] == '\r' || key[begin] == '\n') {
        ++begin;
    }
    std::size_t end = std::strlen(key);
    while (end > begin && (key[end - 1] == ' ' || key[end - 1] == '\t' || key[end - 1] == '\r' ||
                           key[end - 1] == '\n')) {
        --end;
    }
    if (begin) std::memmove(key, key + begin, end - begin);
    key[end - begin] = '\0';
}

bool fieldTerminated(const char* field, std::size_t capacity) {
    return std::memchr(field, '\0', capacity) != nullptr;
}
}  // namespace

AiSettings defaultSettings() {
    AiSettings settings{};
    copyField(settings.base_url, sizeof(settings.base_url), kDefaultBaseUrl);
    copyField(settings.model, sizeof(settings.model), kDefaultModel);
    copyField(settings.voice, sizeof(settings.voice), kDefaultVoice);
    copyField(settings.wake_word, sizeof(settings.wake_word), kDefaultWakeWord);
    settings.flags = kDefaultFlags;
    return settings;
}

uint32_t crc32(const uint8_t* data, std::size_t size) {
    uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            const uint32_t mask = static_cast<uint32_t>(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

void sanitizeSettings(AiSettings& s) {
    s.api_key[kApiKeySize - 1] = '\0';
    s.base_url[kBaseUrlSize - 1] = '\0';
    s.model[kModelSize - 1] = '\0';
    s.voice[kVoiceSize - 1] = '\0';
    s.wake_word[kWakeWordSize - 1] = '\0';
    trimKey(s.api_key, sizeof(s.api_key));
    if (!s.base_url[0]) copyField(s.base_url, sizeof(s.base_url), kDefaultBaseUrl);
    if (!s.model[0]) copyField(s.model, sizeof(s.model), kDefaultModel);
    if (!s.voice[0] || (std::strcmp(s.voice, "stella") != 0 && std::strcmp(s.voice, "tide") != 0)) {
        copyField(s.voice, sizeof(s.voice), kDefaultVoice);
    }
    if (!s.wake_word[0]) copyField(s.wake_word, sizeof(s.wake_word), kDefaultWakeWord);
    // Trim a trailing slash from base_url so "/chat/completions" joins cleanly.
    std::size_t len = std::strlen(s.base_url);
    while (len > 0 && s.base_url[len - 1] == '/') s.base_url[--len] = '\0';
    if (!s.base_url[0]) copyField(s.base_url, sizeof(s.base_url), kDefaultBaseUrl);
    s.flags &= kFlagsMask;
}

std::size_t encodeBlob(const AiSettings& input, uint32_t seq, uint8_t* out,
                       std::size_t capacity) {
    if (!out || capacity < kBlobSize) return 0;
    AiSettings s = input;
    sanitizeSettings(s);
    std::memset(out, 0, kBlobSize);
    std::memcpy(out + kHeaderMagic, "SBAI", 4);
    out[kHeaderVersion] = kBlobVersion;
    put32le(out + kHeaderSeq, seq);
    out[kHeaderLength] = static_cast<uint8_t>(kPayloadSize & 0xFF);
    out[kHeaderLength + 1] = static_cast<uint8_t>((kPayloadSize >> 8) & 0xFF);
    uint8_t* p = out + kHeaderPayload;
    std::memcpy(p, s.api_key, kApiKeySize);
    p += kApiKeySize;
    std::memcpy(p, s.base_url, kBaseUrlSize);
    p += kBaseUrlSize;
    std::memcpy(p, s.model, kModelSize);
    p += kModelSize;
    std::memcpy(p, s.voice, kVoiceSize);
    p += kVoiceSize;
    std::memcpy(p, s.wake_word, kWakeWordSize);
    p += kWakeWordSize;
    *p = s.flags;
    put32le(out + kCrcOffset, crc32(out, kCrcOffset));
    return kBlobSize;
}

bool decodeBlob(const uint8_t* data, std::size_t size, AiSettings* out, uint32_t* seq) {
    if (!data || size < kBlobSize) return false;
    if (std::memcmp(data + kHeaderMagic, "SBAI", 4) != 0) return false;
    if (data[kHeaderVersion] != kBlobVersion) return false;
    const std::size_t payload_len =
        std::size_t(data[kHeaderLength]) | (std::size_t(data[kHeaderLength + 1]) << 8);
    if (payload_len != kPayloadSize) return false;
    const uint32_t stored_crc = get32le(data + kCrcOffset);
    if (crc32(data, kCrcOffset) != stored_crc) return false;

    AiSettings s{};
    const uint8_t* p = data + kHeaderPayload;
    std::memcpy(s.api_key, p, kApiKeySize);
    p += kApiKeySize;
    std::memcpy(s.base_url, p, kBaseUrlSize);
    p += kBaseUrlSize;
    std::memcpy(s.model, p, kModelSize);
    p += kModelSize;
    std::memcpy(s.voice, p, kVoiceSize);
    p += kVoiceSize;
    std::memcpy(s.wake_word, p, kWakeWordSize);
    p += kWakeWordSize;
    s.flags = *p;
    // A valid CRC with an unterminated string means a writer bug, not data to trust.
    if (!fieldTerminated(s.api_key, kApiKeySize) || !fieldTerminated(s.base_url, kBaseUrlSize) ||
        !fieldTerminated(s.model, kModelSize) || !fieldTerminated(s.voice, kVoiceSize) ||
        !fieldTerminated(s.wake_word, kWakeWordSize)) {
        return false;
    }
    sanitizeSettings(s);
    if (out) *out = s;
    if (seq) *seq = get32le(data + kHeaderSeq);
    return true;
}

void keyTail(const char* api_key, char* out, std::size_t capacity) {
    if (!out || !capacity) return;
    out[0] = '\0';
    if (!api_key) return;
    const std::size_t len = std::strlen(api_key);
    if (!len) return;
    const std::size_t take = len < 4 ? len : 4;
    if (capacity <= take) return;  // caller must give room for NUL
    std::memcpy(out, api_key + len - take, take);
    out[take] = '\0';
}

bool AiConfig::loadSlot(AiStorage& storage, uint8_t slot, AiSettings* out, uint32_t* seq) const {
    uint8_t buffer[kBlobSize];
    if (storage.read(kSlotOffset[slot], buffer, sizeof(buffer)) != 0) return false;
    return decodeBlob(buffer, sizeof(buffer), out, seq);
}

bool AiConfig::load(AiStorage& storage) {
    AiSettings best{};
    uint32_t best_seq = 0;
    uint8_t best_slot = 0;
    bool found = false;
    for (uint8_t slot = 0; slot < 2; ++slot) {
        AiSettings candidate{};
        uint32_t seq = 0;
        if (!loadSlot(storage, slot, &candidate, &seq)) continue;
        // Slot A wins a tie only when it is the first valid record; seq is
        // strictly increasing across saves, so a tie means a stale duplicate.
        if (!found || seq > best_seq) {
            best = candidate;
            best_seq = seq;
            best_slot = slot;
            found = true;
        }
    }
    if (!found) {
        settings_ = defaultSettings();
        seq_ = 0;
        slot_ = 0;
        ready_ = false;
        configured_ = false;
        tail_[0] = '\0';
        return false;
    }
    settings_ = best;
    seq_ = best_seq;
    slot_ = best_slot;
    ready_ = true;
    refreshStatus();
    return true;
}

bool AiConfig::save(AiStorage& storage, const AiSettings& next) {
    AiSettings candidate = next;
    sanitizeSettings(candidate);
    const uint8_t target = ready_ ? static_cast<uint8_t>(1 - slot_) : 0;
    const uint32_t seq = ready_ ? seq_ + 1 : 1;
    uint8_t blob[kBlobSize];
    if (encodeBlob(candidate, seq, blob, sizeof(blob)) != kBlobSize) return false;
    if (storage.write(kSlotOffset[target], blob, sizeof(blob)) != 0) return false;
    uint8_t verify[kBlobSize];
    if (storage.read(kSlotOffset[target], verify, sizeof(verify)) != 0) return false;
    if (std::memcmp(blob, verify, sizeof(blob)) != 0) return false;
    settings_ = candidate;
    seq_ = seq;
    slot_ = target;
    ready_ = true;
    refreshStatus();
    return true;
}

bool AiConfig::clear(AiStorage& storage) {
    // Zero only the header length (magic/version/seq/len) of both slots: that
    // is enough to invalidate a blob without erasing the rest of the EEPROM.
    static constexpr std::size_t kInvalidateBytes = kHeaderPayload;
    const uint8_t zeros[kInvalidateBytes] = {};
    bool ok = true;
    for (uint8_t slot = 0; slot < 2; ++slot) {
        if (storage.write(kSlotOffset[slot], zeros, sizeof(zeros)) != 0) {
            ok = false;
            continue;
        }
        uint8_t check[4] = {};
        if (storage.read(kSlotOffset[slot], check, sizeof(check)) != 0 ||
            std::memcmp(check, "SBAI", 4) == 0) {
            ok = false;
        }
    }
    wipe(settings_.api_key, sizeof(settings_.api_key));
    settings_ = defaultSettings();
    seq_ = 0;
    slot_ = 0;
    ready_ = false;
    configured_ = false;
    tail_[0] = '\0';
    return ok;
}

void AiConfig::refreshStatus() {
    configured_ = ready_ && settings_.api_key[0] != '\0';
    Ai::keyTail(configured_ ? settings_.api_key : "", tail_, sizeof(tail_));
}

}  // namespace Ai
