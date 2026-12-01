#include "video_library.h"
#include "frame_pacing.h"
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>

int main() {
    char temporary[] = "/tmp/storybox-video-review.XXXXXX";
    const auto* directory = mkdtemp(temporary);
    assert(directory);
    const std::filesystem::path root(directory);
    Storage::AccessGate gate;
    Video::LibraryCache cache;
    // Missing/inaccessible directory must not become a successful empty cache.
    assert(!cache.refresh(gate, root.string()));
    std::filesystem::create_directory(root / "video");
    std::ofstream(root / "video/old.avi").put('x');
    assert(cache.refresh(gate, root.string()) && cache.snapshot()->entries.size() == 1);

    // USB bumps revision BEFORE writing/renaming. A scan in that window must
    // not cache the old directory at the new revision, even on first entry.
    assert(gate.beginMaintenance(std::chrono::milliseconds(0)));
    gate.changed();
    Video::LibraryCache first_entry;
    assert(!cache.refresh(gate, root.string()));
    assert(!first_entry.refresh(gate, root.string()));
    assert(cache.snapshot()->entries.size() == 1);
    std::ofstream(root / "video/new.avi").put('x');
    gate.endMaintenance(); // no revision bump at commit
    assert(cache.refresh(gate, root.string()) && cache.snapshot()->entries.size() == 2);
    assert(first_entry.refresh(gate, root.string()) && first_entry.snapshot()->entries.size() == 2);
    assert(cache.snapshot()->entries[0].name == "new.avi");

    gate.changed();
    std::filesystem::rename(root / "video", root / "offline");
    assert(!cache.refresh(gate, root.string()));
    assert(cache.snapshot()->entries.size() == 2); // retain last good snapshot on failure
    std::filesystem::rename(root / "offline", root / "video");
    std::ofstream(root / "video/recovered.avi").put('x');
    assert(cache.refresh(gate, root.string()) && cache.snapshot()->entries.size() == 3);
    assert(gate.beginMaintenance(std::chrono::milliseconds(0))); // all leases released
    gate.endMaintenance();

    // Folder rows come out of the same sorted entry list: the root view is
    // [groups][files without a group], and a folder view is one contiguous run
    // of entries, so a list row never copies a name.
    std::filesystem::create_directories(root / "video/series");
    std::ofstream(root / "video/series/a.avi").put('x');
    std::ofstream(root / "video/series/b.avi").put('x');
    gate.changed();
    assert(cache.refresh(gate, root.string()));
    {
        const auto catalog = cache.snapshot();
        assert(catalog->entries.size() == 5 && catalog->loose == 3);
        assert(catalog->groups.size() == 1 && catalog->groups[0].name == "series");
        assert(catalog->groups[0].count == 2 && catalog->groups[0].first == 3);
        assert(catalog->entries[catalog->groups[0].first].title == "a");
        assert(catalog->entries[catalog->groups[0].first + 1].title == "b");
    }

    // 30.72ms full-screen SPI time is part of, not added to, the 33.334ms
    // interval. Slow frames get a bounded idle opportunity, not busy polling.
    assert(Video::frameWaitUs(1000000, 1030720) == 2614);
    assert(Video::frameWaitUs(1000000, 1000000) == 33334);
    assert(Video::frameWaitUs(1000000, 1033334) == 1000);
    assert(Video::frameWaitUs(1000000, 1100000) == 1000);
    std::filesystem::remove_all(root);
    std::cout << "PASS: video cache upload isolation, failed-scan retry and frame deadlines\n";
}
