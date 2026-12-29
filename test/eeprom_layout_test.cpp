#include "eeprom_layout.h"

#include <cstdio>

namespace {
int failures = 0;
void check(bool condition, const char* what) {
    if (!condition) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}
void checkEq(size_t a, size_t b, const char* what) {
    if (a != b) {
        ++failures;
        std::printf("FAIL: %s (%u != %u)\n", what, static_cast<unsigned>(a),
                    static_cast<unsigned>(b));
    }
}
}

int main() {
    using namespace Board;
    checkEq(kEepromCapacity, 65536, "64 KiB");
    checkEq(kEepromPageSize, 128, "128 B page");

    // Range validation.
    check(eepromRangeValid(0, 1), "start valid");
    check(eepromRangeValid(65535, 1), "last byte valid");
    check(!eepromRangeValid(65536, 1), "past end invalid");
    check(!eepromRangeValid(65530, 10), "crossing end invalid");
    check(eepromRangeValid(65536, 0), "zero size at end valid");

    // Within one page -> one chunk.
    EepromChunk chunks[16];
    checkEq(eepromPlanPageWrites(0, 1, kEepromPageSize, kEepromCapacity, chunks, 16), 1,
            "single byte");
    checkEq(chunks[0].offset, 0u, "single offset");
    checkEq(chunks[0].length, 1u, "single length");

    // Crossing one page boundary splits into two transactions.
    checkEq(eepromPlanPageWrites(120, 20, kEepromPageSize, kEepromCapacity, chunks, 16), 2,
            "page crossing chunks");
    checkEq(chunks[0].offset, 120u, "cross chunk 0 offset");
    checkEq(chunks[0].length, 8u, "cross chunk 0 length");
    checkEq(chunks[1].offset, 128u, "cross chunk 1 offset");
    checkEq(chunks[1].length, 12u, "cross chunk 1 length");

    // Exactly on a page boundary: 8 chunks of 128 for a 1024-byte record.
    checkEq(eepromPageChunkCount(0x400, 1024), 8, "slot sized write count");
    const size_t n = eepromPlanPageWrites(0x400, 1024, kEepromPageSize, kEepromCapacity, chunks, 16);
    checkEq(n, 8, "slot plan count");
    for (size_t i = 0; i < n; ++i) {
        checkEq(chunks[i].offset, 0x400 + i * 128, "chunk offset");
        checkEq(chunks[i].length, 128, "chunk length");
    }

    // Unaligned multi-page record (336-byte blob at 0x400): 128*2 + 80 = 3 pages.
    checkEq(eepromPlanPageWrites(0x400, 336, kEepromPageSize, kEepromCapacity, chunks, 16), 3,
            "blob chunk count");
    checkEq(chunks[0].length, 128u, "blob c0");
    checkEq(chunks[1].length, 128u, "blob c1");
    checkEq(chunks[2].offset, 0x400 + 256, "blob c2 offset");
    checkEq(chunks[2].length, 80u, "blob c2 len");

    // Second slot starts at 0x400 => still page aligned.
    checkEq(eepromPlanPageWrites(0x400, 336, kEepromPageSize, kEepromCapacity, chunks, 16), 3,
            "slot B plan");
    // Unaligned start near a boundary.
    checkEq(eepromPlanPageWrites(0x43E, 336, kEepromPageSize, kEepromCapacity, chunks, 16), 4,
            "unaligned start chunk count");
    checkEq(chunks[0].length, 66u, "unaligned first len");

    // Zero length: no writes, no buffer needed.
    checkEq(eepromPlanPageWrites(0, 0, kEepromPageSize, kEepromCapacity, nullptr, 0), 0,
            "zero write");
    // Too small output buffer is rejected rather than truncated.
    checkEq(eepromPlanPageWrites(0, 1024, kEepromPageSize, kEepromCapacity, chunks, 4), 0,
            "small buffer rejected");
    // Invalid ranges.
    checkEq(eepromPlanPageWrites(65530, 10, kEepromPageSize, kEepromCapacity, chunks, 16), 0,
            "out of range rejected");
    checkEq(eepromPlanPageWrites(0, 1, 0, kEepromCapacity, chunks, 16), 0, "zero page rejected");
    return failures ? 1 : 0;
}
