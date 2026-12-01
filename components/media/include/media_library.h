#pragma once
#include "psram_alloc.h"
#include "storage_access.h"
#include "upload_transaction.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace Media {
enum class StoryKind { Audio, Illustrated };
// Catalog limits. Tracks are two std::string each, so 1000 tracks costs roughly
// 60-80 KiB of heap; the parental allowlist is a uint64 bitmask with one bit per
// category (bit 0 is "loose /music files"), hence 32 categories.
// Story is five std::string (directory/title/audio/timeline/category), i.e. 124 B
// on the 32-bit target: the 1024-entry vector is one >8 KiB malloc and therefore
// lands in PSRAM, while the individual path strings (SSO overflows at 15 chars)
// stay in internal heap unless the build runs inside ExtmemWindow. The real card
// already holds 656 stories, so 512 forced LimitExceeded and dropped the whole
// catalog.
inline constexpr std::size_t kMaxStories = 1024;
inline constexpr std::size_t kMaxTracks = 2000;
inline constexpr std::size_t kMaxCategories = 32;
// Playlist positions are 16-bit so a full playlist costs 4 KB instead of 8 KB.
static_assert(kMaxTracks <= 0xFFFFu, "playlist indices must fit in uint16_t");

struct Track { std::string path, name; uint32_t id; int category; };
struct Story {
    std::string directory, title, audio, timeline;
    StoryKind kind = StoryKind::Audio;
    std::string category;  // first directory under /story, used for grouping
};

// One child of a story directory: a subdirectory or a story, in display order
// (subdirectories first, then stories, each sorted by name/title).
struct DirChild {
    uint32_t node = 0;      // DirectoryNode index when `directory`, Story index otherwise
    uint8_t directory = 0;
};

// A node of the story tree. The tree is derived from the flat story table by
// buildIndexes() and is never persisted: it exists so a listing costs one
// lookup instead of a full-table scan, sort and de-duplication, and so a list
// row can borrow its label from the snapshot instead of copying it.
struct DirectoryNode {
    std::string path;        // "/story", "/story/儿歌", "/story/儿歌/小星星"
    std::string name;        // display label (last path component)
    uint32_t first_child = 0;
    uint32_t parent = 0;
    uint32_t descendants = 0;  // stories at or below this node, for the "N个" badge
    uint16_t child_count = 0;  // subdirectories + directly listed stories
    uint16_t story_count = 0;  // directly listed stories only
    uint8_t depth = 0;
};

struct Catalog {
    uint64_t generation = 0;
    uint64_t storage_revision = 0;
    Storage::PsramVector<std::string> categories;
    Storage::PsramVector<Track> tracks;
    Storage::PsramVector<Story> stories;

    // Derived by buildIndexes(), in place after every scan or index load.
    Storage::PsramVector<DirectoryNode> directories;
    Storage::PsramVector<DirChild> children;
    Storage::PsramVector<uint32_t> directory_order;  // node ids sorted by path
    Storage::PsramVector<uint16_t> category_counts;  // tracks per category, index 0 = loose
    uint32_t root_directory = 0;

    const DirectoryNode* directory(uint32_t node) const {
        return node < directories.size() ? &directories[node] : nullptr;
    }
    // Node id for a path, or root_directory when the path is not in this
    // snapshot (a rescan can drop a folder the UI was browsing).
    uint32_t directoryForPath(const std::string& path) const;
};

// Rebuilds the derived tables (story tree, category counts). Idempotent; call
// it after stories/categories change and before the snapshot is published.
void buildIndexes(Catalog& catalog);

// Path helpers shared by the scanner, the index cache and the UI.
std::string baseName(const std::string& path);
std::string withoutExtension(const std::string& name);
// Fills title/kind/category from directory, audio and timeline. Idempotent.
void normalizeStory(Story& story);

enum class ScanResult { Ok, Busy, IoError, LimitExceeded };
class Library {
public:
    explicit Library(Storage::AccessGate& gate) : gate_(gate) {
        auto initial = std::make_shared<Catalog>();
        buildIndexes(*initial);
        catalog_ = initial;
    }
    ScanResult scan(const std::string& root);
    bool loadCache(const std::string& root); // legacy v2 primary, then .bak
    Storage::UploadResult saveCache(const std::string& root);
    std::shared_ptr<const Catalog> snapshot() const {
        std::lock_guard<std::mutex> lock(mutex_); return catalog_;
    }
    static uint32_t nameId(const std::string& name);
    static bool nursery(const std::string& category);
private:
    Storage::AccessGate& gate_;
    mutable std::mutex mutex_;
    std::mutex scan_mutex_;
    std::shared_ptr<const Catalog> catalog_;
};
// Browsing does not modify the active playlist. Capture the catalog snapshot
// when selecting playback, so a later catalog publication cannot invalidate it.
class Playlist {
public:
    bool select(std::shared_ptr<const Catalog> catalog, int category,
                bool nursery_only = false, uint64_t allowed = ~uint64_t{0});
    const Track* current() const;
    // Peek delta positions away from the current one without copying the
    // playlist (the track list walks it once per visible row).
    const Track* at(int delta) const;
    // Catalog index of that entry, for favorites and other position-keyed state.
    std::size_t indexAt(int delta) const;
    bool move(int delta);
    bool seekId(uint32_t id);
    bool seekPath(const std::string& path);
    std::size_t size() const { return indices_.size(); }
    std::size_t position() const { return position_; }
    int category() const { return category_; }
private:
    std::size_t wrapped(int delta) const;
    std::shared_ptr<const Catalog> catalog_;
    Storage::PsramVector<uint16_t> indices_;
    std::size_t position_ = 0;
    int category_ = 0;
};
}
