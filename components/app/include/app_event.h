#pragma once
#include <cstdint>

namespace App {

// One input sample of the UI loop. Button events are already debounced by the
// input component; the UI must not apply a second layer of debouncing.
enum class Key {
    None,
    Ok,        // single click
    OkDouble,  // double click
    OkLong,    // long press (OK_LONG_MS)
    Up,        // new board: arrow keys
    Down,
    Left,
    Right,
    Home,      // new board: HOME short press
    HomeLong,  // new board: HOME long press
    Next,      // legacy board: NEXT key short press
    Prev,      // legacy board: LAST key short press
    NextLong,
    PrevLong,
    Set,       // legacy board: encoder push, short
    SetLong,   // legacy board: encoder push, long
};

struct Event {
    Key key = Key::None;
    int delta = 0;   // legacy encoder steps this sample, positive = down/clockwise
    int volume = 0;  // dedicated volume keys (new board); 0 on the encoder board
    bool repeat = false;  // arrow key held and auto-repeating

    bool empty() const { return key == Key::None && delta == 0 && volume == 0; }
};

// List navigation step for one sample: legacy encoder rotation (delta) plus
// the new keypad's arrow keys. Up/Left = -1, Down/Right = +1.
inline int navStep(const Event& event) {
    if (event.key == Key::Up || event.key == Key::Left) return event.delta - 1;
    if (event.key == Key::Down || event.key == Key::Right) return event.delta + 1;
    return event.delta;
}

// Left/Right adjustment step for value rows (new keypad only).
inline int adjustStep(const Event& event) {
    if (event.key == Key::Right) return 1;
    if (event.key == Key::Left) return -1;
    return 0;
}

}
