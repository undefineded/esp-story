#include "ai_config.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace {
int failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}
void checkEq(uint32_t a, uint32_t b, const char* what) {
    if (a != b) {
        ++failures;
        std::printf("FAIL: %s (%u != %u)\n", what, a, b);
    }
}
}

class FakeStorage : public Ai::AiStorage {
public:
    static constexpr size_t kCapacity = 64 * 1024;
    uint8_t memory[kCapacity]{};
    size_t writes = 0;
    size_t reads = 0;
    bool failWrites = false;
    bool corruptNextVerify = false;
    int read(size_t offset, uint8_t* data, size_t size) override {
        if (!data || offset > kCapacity || size > kCapacity - offset) return -1;
        std::memcpy(data, memory + offset, size);
        ++reads;
        return 0;
    }
    int write(size_t offset, const uint8_t* data, size_t size) override {
        if (!data || offset > kCapacity || size > kCapacity - offset) return -1;
        if (failWrites) return -1;
        std::memcpy(memory + offset, data, size);
        ++writes;
        if (corruptNextVerify) {
            corruptNextVerify = false;
            memory[offset + 10] ^= 0xFF;
        }
        return 0;
    }
    void corruptSlot(uint8_t slot) {
        memory[Ai::kSlotOffset[slot] + Ai::kBlobSize - 1] ^= 0x01;  // CRC byte
    }
};

int main() {
    using namespace Ai;
    // CRC32 known vector.
    const char* vector = "123456789";
    checkEq(crc32(reinterpret_cast<const uint8_t*>(vector), 9), 0xCBF43926u, "crc32 vector");

    // Layout sizes are fixed by the format contract.
    checkEq(kBlobSize, 336, "blob size");
    checkEq(kSlotOffset[0], 0x0000, "slot A offset");
    checkEq(kSlotOffset[1], 0x0400, "slot B offset");

    // Masking exposes only the last four characters.
    char tail[8] = {};
    keyTail("sk-1234567890abcd", tail, sizeof(tail));
    check(std::strcmp(tail, "abcd") == 0, "key tail");
    keyTail("", tail, sizeof(tail));
    check(tail[0] == '\0', "empty key tail");
    keyTail("abc", tail, sizeof(tail));
    check(std::strcmp(tail, "abc") == 0, "short key tail");

    // Encoding/decoding round-trips and rejects every damaged byte class.
    AiSettings defaults = defaultSettings();
    check(std::strcmp(defaults.base_url, kDefaultBaseUrl) == 0, "default base_url");
    check(std::strcmp(defaults.wake_word, kDefaultWakeWord) == 0, "default wake word");
    uint8_t blob[kBlobSize + 4];
    checkEq(encodeBlob(defaults, 7, blob, sizeof(blob)), kBlobSize, "encode size");
    AiSettings decoded{};
    uint32_t seq = 0;
    check(decodeBlob(blob, kBlobSize, &decoded, &seq), "decode ok");
    checkEq(seq, 7, "decoded seq");
    check(std::strcmp(decoded.model, kDefaultModel) == 0, "decoded model");
    checkEq(decoded.flags, kDefaultFlags, "decoded flags");
    blob[20] ^= 0x80;
    check(!decodeBlob(blob, kBlobSize, &decoded, &seq), "crc detects corruption");

    // Settings sanitisation: defaults, trailing slash, bad voice, flags mask.
    AiSettings odd{};
    std::strcpy(odd.api_key, "  sk-test-key-a1b2  ");
    std::strcpy(odd.base_url, "https://api.deepseek.com///");
    std::strcpy(odd.voice, "unknown");
    odd.flags = 0xFF;
    sanitizeSettings(odd);
    check(std::strcmp(odd.api_key, "sk-test-key-a1b2") == 0, "key trimmed");
    check(std::strcmp(odd.base_url, "https://api.deepseek.com") == 0, "base url slash trimmed");
    check(std::strcmp(odd.model, kDefaultModel) == 0, "empty model -> default");
    check(std::strcmp(odd.voice, "stella") == 0, "unknown voice -> default");
    checkEq(odd.flags, kFlagsMask, "flags masked");

    // Fresh storage: defaults, not ready, not configured.
    FakeStorage storage;
    AiConfig config;
    check(!config.load(storage), "empty storage not ready");
    check(!config.configured(), "empty storage not configured");
    check(std::strcmp(config.settings().base_url, kDefaultBaseUrl) == 0, "defaults loaded");
    check(config.keyTail()[0] == '\0', "no tail when unconfigured");

    // First save goes to slot A seq 1.
    AiSettings first = defaultSettings();
    std::strcpy(first.api_key, "sk-first-key-a1b2");
    check(config.save(storage, first), "first save");
    checkEq(config.activeSlot(), 0, "first save targets slot A");
    checkEq(config.seq(), 1, "first seq");
    check(config.configured(), "configured after save");
    check(std::strcmp(config.keyTail(), "a1b2") == 0, "masked tail after save");
    check(storage.memory[0] == 'S' && storage.memory[1] == 'B', "magic at 0");
    checkEq(storage.memory[4], kBlobVersion, "version byte");
    // Embedded key is readable only through the internal settings accessor.
    check(std::strcmp(config.settings().api_key, "sk-first-key-a1b2") == 0, "key retained in RAM");

    // Reload from storage selects A.
    {
        AiConfig reloaded;
        check(reloaded.load(storage), "reload A");
        checkEq(reloaded.activeSlot(), 0, "reloaded slot A");
        checkEq(reloaded.seq(), 1, "reloaded seq 1");
        check(std::strcmp(reloaded.keyTail(), "a1b2") == 0, "reloaded tail");
        check(std::strcmp(reloaded.settings().api_key, "sk-first-key-a1b2") == 0, "reloaded key");
    }

    // Second save goes to slot B seq 2; slot A stays intact.
    AiSettings second = first;
    std::strcpy(second.api_key, "sk-second-key-c3d4");
    std::strcpy(second.voice, "tide");
    second.flags = kFlagVoiceEnabled;
    check(config.save(storage, second), "second save");
    checkEq(config.activeSlot(), 1, "second save targets slot B");
    checkEq(config.seq(), 2, "second seq");
    check(std::strcmp(config.keyTail(), "c3d4") == 0, "tail updated");
    {
        AiConfig reloaded;
        check(reloaded.load(storage), "reload B");
        checkEq(reloaded.activeSlot(), 1, "reloaded slot B");
        checkEq(reloaded.seq(), 2, "reloaded seq 2");
        check(std::strcmp(reloaded.settings().voice, "tide") == 0, "voice persisted");
        checkEq(reloaded.settings().flags, kFlagVoiceEnabled, "flags persisted");
    }

    // Third save returns to slot A, overwriting seq 1 -> seq 3.
    AiSettings third = second;
    std::strcpy(third.api_key, "sk-third-key-e5f6");
    check(config.save(storage, third), "third save");
    checkEq(config.activeSlot(), 0, "third save targets slot A");
    checkEq(config.seq(), 3, "third seq");
    {
        AiConfig reloaded;
        check(reloaded.load(storage), "reload A seq 3");
        checkEq(reloaded.seq(), 3, "seq 3");
        check(std::strcmp(reloaded.keyTail(), "e5f6") == 0, "tail e5f6");
    }

    // Power-loss simulation: corrupt the newest slot -> falls back to older slot.
    storage.corruptSlot(0);
    {
        AiConfig reloaded;
        check(reloaded.load(storage), "fallback to B");
        checkEq(reloaded.activeSlot(), 1, "fallback slot B");
        checkEq(reloaded.seq(), 2, "fallback seq 2");
        check(std::strcmp(reloaded.keyTail(), "c3d4") == 0, "fallback tail");
    }

    // Failed write leaves RAM untouched and does not flip slots.
    {
        AiConfig before;
        check(before.load(storage), "load before failed save");
        storage.failWrites = true;
        AiSettings next = third;
        check(!before.save(storage, next), "failed save returns false");
        checkEq(before.activeSlot(), 1, "slot unchanged after failed write");
        checkEq(before.seq(), 2, "seq unchanged after failed write");
        storage.failWrites = false;
    }
    // Verification mismatch (e.g. bus bit flip) must not activate the new slot.
    {
        AiConfig before;
        check(before.load(storage), "load before bad verify");
        storage.corruptNextVerify = true;
        AiSettings next = third;
        check(!before.save(storage, next), "verify failure returns false");
        checkEq(before.activeSlot(), 1, "slot unchanged after verify failure");
        checkEq(before.seq(), 2, "seq unchanged after verify failure");
    }

    // Both slots corrupt -> unconfigured defaults.
    storage.corruptSlot(0);
    storage.corruptSlot(1);
    {
        AiConfig broken;
        check(!broken.load(storage), "both corrupt not ready");
        check(!broken.configured(), "both corrupt not configured");
        check(broken.settings().api_key[0] == '\0', "key cleared on corrupt load");
    }

    // Clear invalidates both slots and wipes RAM.
    {
        AiConfig live;
        check(live.save(storage, first), "save before clear");
        check(live.configured(), "configured before clear");
        check(live.save(storage, second), "save B before clear");
        check(live.clear(storage), "clear succeeds");
        check(!live.ready(), "not ready after clear");
        check(!live.configured(), "not configured after clear");
        check(live.settings().api_key[0] == '\0', "ram key wiped");
        check(live.keyTail()[0] == '\0', "tail wiped");
        AiConfig after;
        check(!after.load(storage), "cleared storage not ready");
    }
    return failures ? 1 : 0;
}
