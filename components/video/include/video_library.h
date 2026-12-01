#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "psram_alloc.h"
#include "storage_access.h"

namespace Video {

struct Entry {
    std::string path;       // logical path under /video (letterboxed "fit" version)
    std::string fill_path;  // optional mirror under /video/.fill (full-screen crop)
    std::string name;       // file name with extension
    std::string title;      // display name without extension
    std::string group;      // first directory level under /video ("" for root files)
};

// A folder row: the clips of one first-level directory under /video.
struct Group {
    std::string name;
    uint32_t first = 0;  // index into Catalog::entries; groups are contiguous there
    uint16_t count = 0;
};

// Immutable scan result. The list page and the player share one instance through
// a shared_ptr, so opening a video no longer copies every Entry (and its five
// strings) into the player page.
struct Catalog {
    Storage::PsramVector<Entry> entries;  // sorted by (group, title)
    Storage::PsramVector<Group> groups;   // sorted by name
    uint16_t loose = 0;                   // entries[0..loose) are root files without a group
};

using CatalogPtr = std::shared_ptr<const Catalog>;

// Lists *.avi files under /video recursively (3 levels), sorted by title. A file
// with the same relative path inside /video/.fill is attached as fill_path
// instead of being listed separately, so the UI keeps one row per video.
// The cap is high enough for a full series library (four folders of ~50 clips
// each); the entry vector lives in PSRAM and costs about 200 bytes per file.
bool scanLibraryChecked(const std::string& root, std::vector<Entry>& entries, std::size_t limit = 512);
// Wraps a scan result into the immutable, PSRAM-backed catalog the UI consumes.
CatalogPtr makeCatalog(std::vector<Entry> entries);

class LibraryCache {
public:
    // True when the snapshot already matches the current storage revision, i.e.
    // the next refresh would only return the cache. Lets the page decide whether
    // a scan screen is worth drawing before it blocks on the card.
    bool fresh(Storage::AccessGate& gate) const {
        return scanned_ && gate.revision() == revision_;
    }
    bool refresh(Storage::AccessGate& gate, const std::string& root) {
        if (!gate.acquire()) return false;
        struct Lease { Storage::AccessGate& gate; ~Lease() { gate.release(); } } lease{gate};
        const auto revision = gate.revision();
        if (scanned_ && revision == revision_) return true;
        std::vector<Entry> next;
        if (!scanLibraryChecked(root, next)) return false;
        catalog_ = makeCatalog(std::move(next));
        revision_ = revision;
        scanned_ = true;
        return true;
    }
    // The last good snapshot, or nullptr before the first successful scan.
    CatalogPtr snapshot() const { return catalog_; }
private:
    CatalogPtr catalog_;
    bool scanned_ = false;
    uint64_t revision_ = 0;
};

// "/video/小星星.mp3" for "/video/小星星.avi" (may not exist).
std::string audioPathFor(const std::string& video_path);

}
