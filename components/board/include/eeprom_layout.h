#pragma once
#include <cstddef>
#include <cstdint>
#include <limits>

namespace Board {

// AT24C512C geometry: 64 KiB, two-byte word address, 128-byte page writes.
// Pure helpers so the page-splitting rules can be host-tested without I2C.
inline constexpr std::size_t kEepromCapacity = 64u * 1024u;
inline constexpr std::size_t kEepromPageSize = 128u;
inline constexpr std::size_t kEepromAddressBytes = 2u;

struct EepromChunk {
    std::size_t offset = 0;
    std::size_t length = 0;
    std::size_t address = 0;  // two-byte word address, big-endian on the wire
};

inline bool eepromRangeValid(std::size_t offset, std::size_t size,
                             std::size_t capacity = kEepromCapacity) {
    return offset <= capacity && size <= capacity - offset;
}

// Number of page-bounded write transactions for a range. A write crossing a
// 128-byte page boundary must be split because the chip wraps inside the page.
inline std::size_t eepromPageChunkCount(std::size_t offset, std::size_t size,
                                        std::size_t page_size = kEepromPageSize,
                                        std::size_t capacity = kEepromCapacity) {
    if (!page_size || !eepromRangeValid(offset, size, capacity)) return 0;
    std::size_t count = 0;
    while (size) {
        const std::size_t in_page = page_size - (offset % page_size);
        const std::size_t chunk = size < in_page ? size : in_page;
        offset += chunk;
        size -= chunk;
        ++count;
    }
    return count;
}

// Fills up to out_capacity chunks and returns how many were written. Returns 0
// when the range, page size or output buffer is invalid/too small.
inline std::size_t eepromPlanPageWrites(std::size_t offset, std::size_t size,
                                        std::size_t page_size,
                                        std::size_t capacity,
                                        EepromChunk* out, std::size_t out_capacity) {
    if (!page_size || !eepromRangeValid(offset, size, capacity)) return 0;
    if (size && (!out || out_capacity == 0)) return 0;
    const std::size_t needed = eepromPageChunkCount(offset, size, page_size, capacity);
    if (needed > out_capacity) return 0;
    std::size_t written = 0;
    while (size) {
        const std::size_t in_page = page_size - (offset % page_size);
        const std::size_t chunk = size < in_page ? size : in_page;
        out[written++] = EepromChunk{offset, chunk, offset};
        offset += chunk;
        size -= chunk;
    }
    return written;
}

}  // namespace Board
