#pragma once
#include <stdint.h>

namespace RenderMath {
struct Span { int left, right; };

// Returns up to max_spans disjoint changed runs for one strip. Splitting the
// old single bounding span avoids re-sending the unchanged gap between two
// updates in the same strip (e.g. a list row on the left and the scrollbar on
// the right, or two non-adjacent ticket highlights).
inline int changedSpans(const uint16_t* pixels, const uint16_t* previous,
                        int width, int rows, bool invalid, Span* out, int max_spans) {
  if (!out || max_spans <= 0 || width <= 0) return 0;
  if (invalid) {
    out[0] = {0, width - 1};
    return 1;
  }
  // Width is the 320 px panel; keep a small stack bitmap and stay allocation-free.
  constexpr int kMaxWidth = 512;
  if (width > kMaxWidth) {
    out[0] = {0, width - 1};
    return 1;
  }
  uint8_t changed[kMaxWidth] = {};
  for (int y = 0; y < rows; ++y) {
    const uint16_t* row = pixels + y * width;
    const uint16_t* prev = previous + y * width;
    for (int x = 0; x < width; ++x) {
      if (row[x] != prev[x]) changed[x] = 1;
    }
  }
  int count = 0;
  int x = 0;
  while (x < width) {
    while (x < width && !changed[x]) ++x;
    if (x >= width) break;
    const int left = x;
    int right = x;
    // Bridge tiny 1..2 px holes so we do not issue extra DMA rectangles.
    while (x < width) {
      if (changed[x]) {
        right = x;
        ++x;
      } else {
        int gap = 0;
        while (x + gap < width && !changed[x + gap]) ++gap;
        if (gap <= 2 && x + gap < width) {
          x += gap;
        } else {
          break;
        }
      }
    }
    if (count + 1 < max_spans) {
      out[count++] = {left, right};
    } else {
      out[max_spans - 1].right = right;  // coalesce overflow into last span
    }
  }
  return count;
}

inline Span changedSpan(const uint16_t* pixels, const uint16_t* previous,
                        int width, int rows, bool invalid) {
  Span out{width, -1};
  if (changedSpans(pixels, previous, width, rows, invalid, &out, 1) == 0) return {width, -1};
  return out;
}

inline int scrollOffset(int width, int viewport, uint32_t elapsed) {
  if (width <= viewport) return 0;
  constexpr int speed = 28, hold = 2000;
  const int distance = width - viewport;
  const uint32_t travel = (distance * 1000u + speed - 1) / speed;
  const uint32_t phase = elapsed % (travel + 2 * hold);
  if (phase < hold) return 0;
  if (phase >= hold + travel) return distance;
  return (phase - hold) * speed / 1000;
}
}
