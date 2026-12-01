#pragma once
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <type_traits>
#include <vector>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#endif

namespace Storage {

// Container storage that is guaranteed to live in PSRAM.
//
// The default allocator decides between internal RAM and PSRAM from
// CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL (8 KiB): a catalog vector that grows past
// that lands in PSRAM, while one that happens to be smaller - a small card, a
// vector still on its first capacity step - silently consumes internal RAM. That
// is exactly the pool the video pipeline needs for its DMA rings, so the
// placement of bulk data must not depend on how big the card happens to be.
// Naming the capability here removes the guesswork (see the migration notes,
// "所有关键缓冲应明确指定内存能力").
//
// Internal heap is used only as a fallback, so a build without PSRAM still
// works. Allocation failure aborts: this project compiles with
// -fno-exceptions, so there is no way to unwind a std::vector halfway through a
// push_back, and every caller already validates the catalog limits before it
// inserts.
template <class T>
struct PsramAllocator {
    using value_type = T;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using propagate_on_container_move_assignment = std::true_type;
    using is_always_equal = std::true_type;

    PsramAllocator() noexcept = default;
    template <class U>
    PsramAllocator(const PsramAllocator<U>&) noexcept {}

    [[nodiscard]] T* allocate(std::size_t count) {
        if (!count) return nullptr;
        if (count > max_size()) fail(count * sizeof(T));
        const std::size_t bytes = count * sizeof(T);
        void* memory = nullptr;
#ifdef ESP_PLATFORM
        memory = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!memory) memory = heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
#else
        memory = std::malloc(bytes);
#endif
        if (!memory) fail(bytes);
        return static_cast<T*>(memory);
    }

    void deallocate(T* memory, std::size_t) noexcept {
        if (!memory) return;
#ifdef ESP_PLATFORM
        heap_caps_free(memory);
#else
        std::free(memory);
#endif
    }

    static constexpr std::size_t max_size() noexcept {
        return std::numeric_limits<std::size_t>::max() / (sizeof(T) ? sizeof(T) : 1);
    }

private:
    [[noreturn]] static void fail(std::size_t bytes) {
#ifdef ESP_PLATFORM
        ESP_LOGE("psram", "allocation failed: %u bytes", static_cast<unsigned>(bytes));
#else
        std::fprintf(stderr, "psram: allocation failed: %zu bytes\n", bytes);
#endif
        std::abort();
    }
};

template <class T, class U>
bool operator==(const PsramAllocator<T>&, const PsramAllocator<U>&) noexcept { return true; }
template <class T, class U>
bool operator!=(const PsramAllocator<T>&, const PsramAllocator<U>&) noexcept { return false; }

template <class T>
using PsramVector = std::vector<T, PsramAllocator<T>>;

}  // namespace Storage
