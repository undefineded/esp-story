#include "media_library.h"
#include "catalog_extmem.h"
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <dirent.h>
#include <sys/stat.h>
#ifdef ESP_PLATFORM
#include "esp_log.h"
#endif

namespace Media {
namespace {
std::string lower(std::string value) {
    for (auto& c : value) if (static_cast<unsigned char>(c) < 128) c = std::tolower(static_cast<unsigned char>(c));
    return value;
}
bool extension(const std::string& name, const char* suffix) {
    const auto value = lower(name);
    return value.size() >= 4 && value.compare(value.size()-4,4,suffix) == 0;
}
struct Directory {
    DIR* handle;
    explicit Directory(const std::string& path) : handle(opendir(path.c_str())) {}
    ~Directory() { if (handle) closedir(handle); }
};
struct Scanner {
    const std::string& root;
    Catalog& catalog;
    ScanResult result = ScanResult::Ok;
    template<class Visitor> bool visit(const std::string& path, Visitor visitor, bool missing_ok=false) {
        Directory directory(root+path);
        if (!directory.handle) {
            if (missing_ok && errno == ENOENT) return true;
            result=ScanResult::IoError; return false;
        }
        while (true) {
            errno=0;
            const auto* entry = readdir(directory.handle);
            if (!entry) { if (errno) {
#ifdef ESP_PLATFORM
                ESP_LOGW("media", "readdir %s failed: errno=%d", (root+path).c_str(), errno);
#endif
                result=ScanResult::IoError; } break; }
            const std::string name=entry->d_name;
            if (name=="." || name=="..") continue;
            const auto child=path+"/"+name;
            if (child.size()>511) { result=ScanResult::LimitExceeded; break; }
            struct stat st{};
#ifdef ESP_PLATFORM
            // ESP-IDF FAT VFS has no symlinks or lstat entry point.
            const int status=stat((root+child).c_str(),&st);
#else
            const int status=lstat((root+child).c_str(),&st);
#endif
            if (status!=0) {
#ifdef ESP_PLATFORM
                ESP_LOGW("media", "stat %s failed: errno=%d", (root+child).c_str(), errno);
#endif
                result=ScanResult::IoError; break; }
#ifdef S_ISLNK
            if (S_ISLNK(st.st_mode)) { result=ScanResult::IoError; break; }
#endif
            visitor(child,name,S_ISDIR(st.st_mode),S_ISREG(st.st_mode));
            if (result!=ScanResult::Ok) break;
        }
        return result==ScanResult::Ok;
    }
    void addTrack(const std::string& path,const std::string& name,int category) {
        if (catalog.tracks.size()>=kMaxTracks) { result=ScanResult::LimitExceeded; return; }
        catalog.tracks.push_back({path,name,Library::nameId(name),category});
    }
    void music(const std::string& path,int category,unsigned depth) {
        std::vector<std::pair<std::string,unsigned>> pending{{path,depth}};
        while (!pending.empty() && result==ScanResult::Ok) {
            const auto current=std::move(pending.back()); pending.pop_back();
            if (current.second>24) { result=ScanResult::LimitExceeded; return; }
            visit(current.first,[&](const auto& child,const auto& name,bool dir,bool regular) {
                if (dir) {
                    if (pending.size()>=512) { result=ScanResult::LimitExceeded; return; }
                    pending.emplace_back(child,current.second+1);
                } else if (regular && extension(name,".mp3")) addTrack(child,name,category);
            });
        }
    }
    void stories(const std::string& path,unsigned depth) {
        std::string audio,timeline;
        std::vector<std::pair<std::string,std::string>> children;
        std::vector<std::string> songs;
        visit(path,[&](const auto& child,const auto& name,bool dir,bool regular) {
            if (dir && depth<6) {
                if (children.size()>=512) { result=ScanResult::LimitExceeded; return; }
                children.emplace_back(child,name);
            }
            if (regular && audio.empty() && extension(name,".mp3")) audio=child;
            if (regular && timeline.empty() && extension(name,".lrc")) timeline=child;
            if (regular && extension(name,".mp3")) songs.push_back(child);
        },depth==0);
        if (result!=ScanResult::Ok) return;
        // A folder with both a track and an LRC is one illustrated story; other
        // folders contribute one audio story per MP3 (matches the Arduino app).
        if (!timeline.empty() && !audio.empty()) {
            if (!addStory(path,audio,timeline)) return;
        } else {
            for (const auto& song:songs) if (!addStory(song,song,"")) return;
        }
        for (const auto& child:children) {
            stories(child.first,depth+1);
            if (result!=ScanResult::Ok) return;
        }
    }
    bool addStory(const std::string& directory,const std::string& audio,const std::string& timeline) {
        if (catalog.stories.size()>=kMaxStories) { result=ScanResult::LimitExceeded; return false; }
        Story story;
        story.directory=directory;
        story.audio=audio;
        story.timeline=timeline;
        normalizeStory(story);
        catalog.stories.push_back(std::move(story));
        return true;
    }
};

// The folder a story is *listed* in. A story is one object - an illustrated
// story is its folder, an audio story is its MP3 - and the browser lists it in
// the parent of that object, which is exactly what the flat scan used to do
// with "rest has no slash". Deriving the tree this way keeps a story folder
// from turning into an extra level of navigation: "/story/a/book" shows up as a
// row inside "/story/a", not as a folder to enter.
std::string listingDirectory(const Story& story) {
    const std::string& object = story.kind == StoryKind::Illustrated ? story.directory : story.audio;
    const auto slash = object.find_last_of('/');
    if (slash == std::string::npos) return std::string();
    return slash == 0 ? std::string("/") : object.substr(0, slash);
}

// True when `path` is strictly inside `directory` ("/a/b" is inside "/a").
bool beneath(const std::string& path, const std::string& directory) {
    if (path.size() <= directory.size()) return false;
    if (path.compare(0, directory.size(), directory) != 0) return false;
    return path[directory.size()] == '/';
}

// Creates every missing node between `ancestor` and `path`, returning the node
// for `path`. `ancestor` must be a prefix of `path`.
uint32_t ensurePath(Catalog& catalog, uint32_t ancestor, const std::string& path) {
    std::size_t at = catalog.directories[ancestor].path.size();
    uint32_t node = ancestor;
    while (at < path.size()) {
        std::size_t end = path.find('/', at + 1);
        if (end == std::string::npos) end = path.size();
        DirectoryNode child;
        child.path = path.substr(0, end);
        child.name = path.substr(at + 1, end - at - 1);
        child.parent = node;
        child.depth = static_cast<uint8_t>(catalog.directories[node].depth + 1);
        catalog.directories.push_back(std::move(child));
        node = static_cast<uint32_t>(catalog.directories.size() - 1);
        at = end;
    }
    return node;
}
}
std::string baseName(const std::string& path) {
    const auto slash=path.find_last_of('/');
    return slash==std::string::npos?path:path.substr(slash+1);
}
std::string withoutExtension(const std::string& name) {
    const auto dot=name.find_last_of('.');
    return dot==std::string::npos||dot==0?name:name.substr(0,dot);
}
void normalizeStory(Story& story) {
    story.kind=story.timeline.empty()?StoryKind::Audio:StoryKind::Illustrated;
    story.title=story.kind==StoryKind::Audio?withoutExtension(baseName(story.audio))
                                           :baseName(story.directory);
    const std::string prefix="/story/";
    if (story.directory.compare(0,prefix.size(),prefix)==0) {
        const auto start=prefix.size();
        const auto slash=story.directory.find('/',start);
        story.category=story.directory.substr(start,
            slash==std::string::npos?std::string::npos:slash-start);
    } else {
        story.category.clear();
    }
}
void buildIndexes(Catalog& catalog) {
    catalog.directories.clear();
    catalog.children.clear();
    catalog.directory_order.clear();

    catalog.category_counts.assign(catalog.categories.size() + 1, 0);
    for (const auto& track : catalog.tracks) {
        const auto category = static_cast<std::size_t>(track.category);
        if (track.category >= 0 && category < catalog.category_counts.size())
            ++catalog.category_counts[category];
    }

    DirectoryNode root;
    root.path = "/story";
    root.name = "故事";
    root.parent = 0;
    catalog.directories.push_back(std::move(root));
    catalog.root_directory = 0;

    // Walk the flat story table and create the folders it implies. The walk
    // keeps the last node and climbs back to the deepest ancestor that still
    // contains the next story, so building the tree is linear in the number of
    // stories instead of a scan per folder.
    Storage::PsramVector<uint32_t> story_nodes;
    story_nodes.reserve(catalog.stories.size());
    // A copy: ensurePath() appends to the node table and would dangle a reference.
    const std::string root_path = catalog.directories[0].path;
    uint32_t current = 0;
    for (const auto& story : catalog.stories) {
        std::string path = listingDirectory(story);
        if (path.size() < root_path.size() || path.compare(0, root_path.size(), root_path) != 0)
            path = root_path;
        while (current != 0 && path != catalog.directories[current].path &&
               !beneath(path, catalog.directories[current].path))
            current = catalog.directories[current].parent;
        current = ensurePath(catalog, current, path);
        story_nodes.push_back(current);
        ++catalog.directories[current].story_count;
    }

    // Children are laid out per node as [subdirectories][stories]; the prefix
    // sums below give every node one contiguous slice of the child array.
    const std::size_t node_count = catalog.directories.size();
    Storage::PsramVector<uint32_t> directory_children(node_count, 0);
    for (std::size_t i = 1; i < node_count; ++i)
        ++directory_children[catalog.directories[i].parent];

    std::size_t total = 0;
    for (std::size_t i = 0; i < node_count; ++i) {
        auto& node = catalog.directories[i];
        node.first_child = static_cast<uint32_t>(total);
        node.child_count = static_cast<uint16_t>(directory_children[i] + node.story_count);
        total += node.child_count;
    }
    catalog.children.assign(total, DirChild{});

    Storage::PsramVector<uint32_t> cursor(node_count, 0);
    for (std::size_t i = 0; i < node_count; ++i)
        cursor[i] = catalog.directories[i].first_child;
    for (std::size_t i = 1; i < node_count; ++i) {
        const auto parent = catalog.directories[i].parent;
        catalog.children[cursor[parent]++] = DirChild{static_cast<uint32_t>(i), 1};
    }
    for (std::size_t i = 0; i < catalog.stories.size(); ++i)
        catalog.children[cursor[story_nodes[i]]++] = DirChild{static_cast<uint32_t>(i), 0};

    // The old listing sorted folders and stories separately and concatenated
    // them; keep that order so the UI reads the same.
    for (const auto& node : catalog.directories) {
        if (!node.child_count) continue;
        auto begin = catalog.children.begin() + node.first_child;
        const auto folders = node.child_count - node.story_count;
        std::sort(begin, begin + folders, [&](const DirChild& a, const DirChild& b) {
            return catalog.directories[a.node].name < catalog.directories[b.node].name;
        });
        std::sort(begin + folders, begin + node.child_count, [&](const DirChild& a, const DirChild& b) {
            return catalog.stories[a.node].title < catalog.stories[b.node].title;
        });
    }

    // Story counts for the "N个" badge. Children are always appended after
    // their parent, so a reverse walk sees every subtree before its root.
    for (std::size_t i = node_count; i-- > 0;) {
        auto& node = catalog.directories[i];
        uint32_t sum = node.story_count;
        for (uint32_t c = 0; c < node.child_count; ++c) {
            const auto& child = catalog.children[node.first_child + c];
            if (child.directory) sum += catalog.directories[child.node].descendants;
        }
        node.descendants = sum;
    }

    // Node ids follow creation order, which is not sorted (a folder can be
    // discovered before an alphabetically earlier sibling), so path lookups go
    // through a sorted id table.
    catalog.directory_order.resize(node_count);
    for (std::size_t i = 0; i < node_count; ++i)
        catalog.directory_order[i] = static_cast<uint32_t>(i);
    std::sort(catalog.directory_order.begin(), catalog.directory_order.end(),
              [&](uint32_t a, uint32_t b) {
                  return catalog.directories[a].path < catalog.directories[b].path;
              });
}
uint32_t Catalog::directoryForPath(const std::string& path) const {
    const auto begin = directory_order.begin();
    const auto end = directory_order.end();
    auto it = std::lower_bound(begin, end, path, [&](uint32_t node, const std::string& value) {
        return directories[node].path < value;
    });
    if (it != end && directories[*it].path == path) return *it;
    return root_directory;
}
uint32_t Library::nameId(const std::string& name) {    uint32_t hash=2166136261u;
    for (unsigned char c:name) hash=(hash^c)*16777619u;
    return hash?hash:1;
}
bool Library::nursery(const std::string& category) {
    const auto value=lower(category);
    return value.find("童谣")!=std::string::npos || value.find("儿歌")!=std::string::npos ||
           value.find("nursery")!=std::string::npos || value.find("rhyme")!=std::string::npos;
}
ScanResult Library::scan(const std::string& root) {
    std::unique_lock<std::mutex> scanning(scan_mutex_,std::try_to_lock);
    if (!scanning.owns_lock() || !gate_.acquire()) return ScanResult::Busy;
    struct Lease { Storage::AccessGate& gate; ~Lease(){gate.release();} } lease{gate_};
    struct stat root_stat{};
    if (stat(root.c_str(), &root_stat)!=0 || !S_ISDIR(root_stat.st_mode)) return ScanResult::IoError;
    // Catalog strings are bulk data; keep them out of the internal heap that the
    // video pipeline needs (see catalog_extmem.h).
    ExtmemWindow extmem;
    auto next=std::make_shared<Catalog>();
    Scanner scanner{root,*next};
    scanner.visit("/music",[&](const auto& path,const auto& name,bool dir,bool regular) {
        if (dir) {
            if (next->categories.size()>=kMaxCategories) { scanner.result=ScanResult::LimitExceeded; return; }
            const auto before=next->tracks.size();
            scanner.music(path,next->categories.size()+1,1);
            if (next->tracks.size()>before) next->categories.push_back(name);
        } else if (regular && extension(name,".mp3")) scanner.addTrack(path,name,0);
    },true);
    if (scanner.result==ScanResult::Ok) scanner.stories("/story",0);
    if (scanner.result!=ScanResult::Ok) return scanner.result;
    std::sort(next->tracks.begin(),next->tracks.end(),[](const auto& a,const auto& b){return a.path<b.path;});
    std::sort(next->stories.begin(),next->stories.end(),[](const auto& a,const auto& b){return a.directory<b.directory;});
    buildIndexes(*next);
    std::lock_guard<std::mutex> lock(mutex_);
    next->generation=catalog_->generation+1;
    next->storage_revision=gate_.revision();
    catalog_=next;
    return ScanResult::Ok;
}
bool Playlist::select(std::shared_ptr<const Catalog> catalog,int category,bool nursery_only,uint64_t allowed) {
    if (!catalog || category<0 || std::size_t(category)>catalog->categories.size()) return false;
    Storage::PsramVector<uint16_t> indices;
    indices.reserve(catalog->tracks.size());
    for (std::size_t i=0;i<catalog->tracks.size();++i) {
        const auto& track=catalog->tracks[i];
        if (track.category<0 || track.category>static_cast<int>(kMaxCategories) || std::size_t(track.category)>catalog->categories.size()) return false;
        if (!(allowed & (uint64_t{1}<<track.category))) continue;
        if (category && category!=track.category) continue;
        if (nursery_only && (!track.category || !Library::nursery(catalog->categories[track.category-1]))) continue;
        indices.push_back(static_cast<uint16_t>(i));
    }
    catalog_=std::move(catalog); indices_=std::move(indices); position_=0;
    category_=category;
    return !indices_.empty();
}
const Track* Playlist::current() const { return at(0); }
std::size_t Playlist::wrapped(int delta) const {
    if (indices_.empty()) return 0;
    const auto count=static_cast<int64_t>(indices_.size());
    return static_cast<std::size_t>(((int64_t(position_)+delta)%count+count)%count);
}
const Track* Playlist::at(int delta) const {
    if (!catalog_ || indices_.empty()) return nullptr;
    const auto position=wrapped(delta);
    return &catalog_->tracks[indices_[position]];
}
std::size_t Playlist::indexAt(int delta) const {
    if (indices_.empty()) return 0;
    return indices_[wrapped(delta)];
}
bool Playlist::move(int delta) {
    if (indices_.empty()) return false;
    position_=wrapped(delta);
    return true;
}
bool Playlist::seekId(uint32_t id) {
    if (!id || !catalog_) return false;
    for (std::size_t i=0;i<indices_.size();++i) {
        if (catalog_->tracks[indices_[i]].id==id) { position_=i; return true; }
    }
    return false;
}
bool Playlist::seekPath(const std::string& path) {
    if (!catalog_ || path.empty()) return false;
    for (std::size_t i=0;i<indices_.size();++i) {
        if (catalog_->tracks[indices_[i]].path==path) { position_=i; return true; }
    }
    return false;
}
}
