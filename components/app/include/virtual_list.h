#pragma once
#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

namespace App::UI {

using Index = uint32_t;

// One visible row. The title borrows UTF-8 bytes owned by the snapshot the
// source was built from, so nothing here allocates or copies a path.
struct RowView {
    uint32_t node = 0;         // snapshot-local id, not a persisted identity
    std::string_view title;    // UTF-8, not NUL terminated
    bool directory = false;
    uint16_t count = 0;        // optional "12个" badge, 0 = none
};

// A read-only, O(1) view over the children of the current directory/filter.
// Implementations must keep the snapshot that owns the borrowed strings alive
// and must not allocate per row.
class ListSource {
public:
    virtual ~ListSource() = default;
    virtual Index count() const noexcept = 0;
    virtual std::optional<RowView> rowAt(Index pos) const noexcept = 0;
};
using SourcePtr = std::shared_ptr<const ListSource>;

// Result of a bind/move, for callers that redraw only what changed.
struct Update {
    bool full = false;            // first paint, directory change or viewport jump
    std::optional<Index> oldRow;  // row offset inside the viewport
    std::optional<Index> newRow;
};

// Selection and viewport of a scrolling list. It holds no row array: the four
// visible rows are fetched from the source whenever they are painted, so the
// memory cost does not grow with the number of media files.
class VirtualList {
public:
    static constexpr Index kVisibleRows = 4;

    Update bind(SourcePtr source, Index preferred = 0) noexcept {
        source_ = std::move(source);
        count_ = source_ ? source_->count() : 0;
        selected_ = count_ ? std::min(preferred, count_ - 1) : 0;
        first_ = 0;
        revealSelection();
        return {true, {}, {}};
    }

    Update move(int32_t delta) noexcept {
        if (!count_ || !delta) return {};
        const auto oldSelected = selected_;
        const auto oldFirst = first_;
        const int64_t target = int64_t(selected_) + int64_t(delta);
        selected_ = Index(std::clamp<int64_t>(target, 0, int64_t(count_) - 1));
        if (selected_ == oldSelected) return {};
        revealSelection();
        if (first_ != oldFirst) return {true, {}, {}};
        return {false, oldSelected - first_, selected_ - first_};
    }

    // Selection wraps around at the ends, like the encoder on the device did.
    Update step(int32_t delta) noexcept {
        if (!count_) return {};
        const auto oldSelected = selected_;
        const auto oldFirst = first_;
        const int64_t target = int64_t(selected_) + int64_t(delta);
        int64_t wrapped = target % int64_t(count_);
        if (wrapped < 0) wrapped += int64_t(count_);
        selected_ = Index(wrapped);
        if (selected_ == oldSelected) return {};
        revealSelection();
        if (first_ != oldFirst) return {true, {}, {}};
        return {false, oldSelected - first_, selected_ - first_};
    }

    std::optional<RowView> visibleRow(Index row) const noexcept {
        if (!source_ || row >= kVisibleRows || first_ >= count_ || row >= count_ - first_)
            return std::nullopt;
        return source_->rowAt(first_ + row);
    }

    std::optional<RowView> current() const noexcept {
        return count_ && source_ ? source_->rowAt(selected_) : std::nullopt;
    }
    Index count() const noexcept { return count_; }
    Index first() const noexcept { return first_; }
    Index selected() const noexcept { return selected_; }
    bool highlighted(Index row) const noexcept {
        return row < kVisibleRows && first_ < count_ && row < count_ - first_ &&
               selected_ == first_ + row;
    }

    void reset() noexcept { bind(nullptr); }

private:
    void revealSelection() noexcept {
        if (!count_) { first_ = selected_ = 0; return; }
        if (selected_ < first_) first_ = selected_;
        else if (selected_ - first_ >= kVisibleRows) first_ = selected_ - kVisibleRows + 1;
        const Index maxFirst = count_ > kVisibleRows ? count_ - kVisibleRows : 0;
        first_ = std::min(first_, maxFirst);
    }
    SourcePtr source_;
    Index count_ = 0, selected_ = 0, first_ = 0;
};

}  // namespace App::UI
