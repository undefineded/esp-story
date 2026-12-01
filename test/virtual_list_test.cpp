// VirtualList is the only piece of the browser that decides what is on screen.
// It used to be implicit in each page (a full row vector plus a "top" index), so
// these cases pin down the viewport rules for 0, 1, 3, 4, 5, 6, 656 and 2000
// rows, including the wrap-around the rotary encoder relies on.
#include "virtual_list.h"

#include <cassert>
#include <cstddef>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

class Rows final : public App::UI::ListSource {
public:
    Rows(std::size_t count, const std::vector<std::string>& names)
        : count_(count), names_(names) {}

    App::UI::Index count() const noexcept override {
        return static_cast<App::UI::Index>(count_);
    }

    std::optional<App::UI::RowView> rowAt(App::UI::Index pos) const noexcept override {
        if (pos >= count_) return std::nullopt;
        ++reads;
        return App::UI::RowView{pos, names_[pos], false, 0};
    }

    mutable unsigned reads = 0;

private:
    std::size_t count_ = 0;
    const std::vector<std::string>& names_;
};

using App::UI::VirtualList;

constexpr App::UI::Index kRows = VirtualList::kVisibleRows;

}  // namespace

int main() {
    std::vector<std::string> names;
    for (int i = 0; i < 2000; ++i) names.push_back("row" + std::to_string(i));
    const auto make = [&names](std::size_t count) {
        return std::make_shared<Rows>(count, names);
    };

    VirtualList list;
    // No source, no rows, no work.
    assert(list.count() == 0);
    assert(!list.current());
    assert(!list.visibleRow(0));
    assert(!list.move(1).full && !list.move(1).oldRow && !list.move(1).newRow);
    assert(!list.step(1).full);
    list.reset();
    assert(list.count() == 0);

    // One row: the viewport is a single line and both directions clamp.
    list.bind(make(1));
    assert(list.count() == 1 && list.selected() == 0 && list.first() == 0);
    assert(list.current() && list.current()->node == 0);
    assert(!list.visibleRow(1));

    // Short list (3), selection clamps instead of scrolling.
    list.bind(make(3));
    assert(list.count() == 3 && list.selected() == 0 && list.first() == 0);
    for (App::UI::Index i = 0; i < 3; ++i)
        assert(list.visibleRow(i) && list.visibleRow(i)->node == i);
    assert(!list.visibleRow(3));
    auto update = list.move(1);
    assert(!update.full && update.oldRow == 0 && update.newRow == 1);
    assert(list.selected() == 1 && list.first() == 0);
    update = list.move(1);
    assert(!update.full && update.oldRow == 1 && update.newRow == 2);
    // Already at the last row: nothing to repaint.
    update = list.move(1);
    assert(!update.full && !update.oldRow && !update.newRow);
    assert(list.selected() == 2);
    update = list.move(-5);
    assert(!update.full && update.oldRow == 2 && update.newRow == 0);
    assert(list.selected() == 0 && list.first() == 0);

    // Exactly one screen (4): never scrolls, so no full repaint.
    list.bind(make(kRows));
    assert(list.count() == kRows && list.first() == 0);
    for (App::UI::Index i = 0; i < kRows; ++i) {
        assert(list.visibleRow(i));
        assert(list.highlighted(i) == (i == 0));
    }
    update = list.move(3);
    assert(!update.full && update.oldRow == 0 && update.newRow == 3);
    assert(list.first() == 0);

    // Five rows: the viewport has to move once, and that is a full repaint.
    list.bind(make(5));
    assert(list.first() == 0);
    update = list.move(4);
    assert(update.full && list.selected() == 4 && list.first() == 1);
    assert(list.visibleRow(0) && list.visibleRow(0)->node == 1);
    assert(list.visibleRow(3) && list.visibleRow(3)->node == 4);
    assert(list.highlighted(3) && !list.highlighted(2));
    update = list.move(-4);
    assert(update.full && list.selected() == 0 && list.first() == 0);

    // Wrap-around matches move()'s modulo, but stays inside the list.
    list.bind(make(5), 4);
    assert(list.selected() == 4 && list.first() == 1);
    update = list.step(1);
    assert(update.full && list.selected() == 0 && list.first() == 0);
    update = list.step(-1);
    assert(update.full && list.selected() == 4 && list.first() == 1);
    // A full turn lands on the same row, so nothing is repainted.
    update = list.step(-5);
    assert(!update.full && list.selected() == 4);

    // The viewport is always full: revealSelection() pulls `first` back so the
    // last page ends exactly on the final row.
    list.bind(make(6), 5);
    assert(list.selected() == 5 && list.first() == 2);
    assert(list.visibleRow(0) && list.visibleRow(0)->node == 2);
    assert(list.visibleRow(kRows - 1) && list.visibleRow(kRows - 1)->node == 5);
    assert(!list.visibleRow(kRows));
    assert(list.highlighted(kRows - 1) && !list.highlighted(kRows - 2));

    // Preferred index past the end clamps; a bind always asks for a full paint.
    list.bind(make(4), 99);
    assert(list.selected() == 3 && list.first() == 0);

    // Large directory: the viewport follows the selection, and a full card
    // (656 stories) or an "all songs" playlist (2000 tracks) costs the same.
    list.bind(make(656), 655);
    assert(list.selected() == 655 && list.first() == 656 - kRows);
    assert(list.visibleRow(kRows - 1) && list.visibleRow(kRows - 1)->node == 655);
    list.step(1);
    assert(list.selected() == 0 && list.first() == 0);
    for (int i = 0; i < 100; ++i) list.move(1);
    assert(list.selected() == 100 && list.first() == 100 - kRows + 1);
    assert(list.first() + kRows <= 656);

    list.bind(make(2000), 1999);
    assert(list.selected() == 1999 && list.first() == 1999 - kRows + 1);
    list.bind(make(2000), 0);
    // The first row is the start of the list: up does nothing instead of wrapping.
    assert(!list.move(-1).full && list.selected() == 0);

    // Painting a page reads exactly the visible rows: that is what keeps the
    // cost independent of the directory size.
    auto source = make(2000);
    list.bind(source);
    source->reads = 0;
    unsigned painted = 0;
    for (App::UI::Index row = 0; row < kRows; ++row) painted += list.visibleRow(row) ? 1u : 0u;
    assert(painted == kRows && source->reads == kRows);

    // A refused (null) row is skipped rather than painted as garbage.
    VirtualList empty;
    empty.bind(make(0));
    assert(empty.count() == 0 && !empty.visibleRow(0) && !empty.current());

    std::cout << "PASS: virtual list viewport, clamping, wrap and row budget\n";
}
