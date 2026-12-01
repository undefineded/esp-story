#include "media_library.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <unistd.h>
namespace fs = std::filesystem;
static void touch(const fs::path& path) { fs::create_directories(path.parent_path()); std::ofstream file(path); file<<"fixture"; }
int main() {
    char dir[]="/tmp/storybox-media.XXXXXX";
    assert(mkdtemp(dir));
    const fs::path root(dir);
    Storage::AccessGate gate;
    Media::Library library(gate);
    assert(library.scan((root/"missing").string())==Media::ScanResult::IoError);
    assert(library.scan(dir)==Media::ScanResult::Ok);
    touch(root/"music/z.mp3"); touch(root/"music/儿歌/deep/a.MP3");
    touch(root/"music/故事/b.mp3"); touch(root/"music/ignore.wav");
    touch(root/"story/group/book/audio.mp3"); touch(root/"story/group/book/timeline.lrc");
    touch(root/"story/audio/song.mp3");
    touch(root/"story/a/b/c/d/e/f/deepest/audio.mp3");   // beyond the story depth limit
    assert(library.scan(dir)==Media::ScanResult::Ok);
    auto original=library.snapshot();
    assert(original->tracks.size()==3 && original->categories.size()==2 && original->stories.size()==2);
    // A folder with a track and an LRC is one illustrated story; a folder of
    // loose MP3s contributes one audio story per file.
    bool illustrated=false, audio_story=false;
    for (const auto& story:original->stories) {
        assert(!story.category.empty());
        if (story.kind==Media::StoryKind::Illustrated) {
            illustrated=true;
            assert(story.title=="book" && story.category=="group" && !story.timeline.empty());
        } else {
            audio_story=true;
            assert(story.title=="song" && story.category=="audio");
            assert(story.audio=="/story/audio/song.mp3" && story.timeline.empty());
        }
    }
    assert(illustrated && audio_story);
    for (std::size_t i=1;i<original->tracks.size();++i) assert(original->tracks[i-1].path<original->tracks[i].path);
    // The story tree is derived from the flat table, so a listing no longer has
    // to scan, sort and de-duplicate every story. Folders come before the
    // stories that sit directly in them, and a folder reports its subtree count.
    const auto* root_node=original->directory(original->root_directory);
    assert(root_node && root_node->path=="/story" && root_node->depth==0);
    assert(root_node->descendants==original->stories.size());
    assert(root_node->story_count==0 && root_node->child_count==2);
    // Sorted by name: "audio" before "group" (byte order, as the UI compared).
    assert(original->directories[original->children[root_node->first_child].node].name=="audio");
    for (uint32_t i=0;i<root_node->child_count;++i)
        assert(original->children[root_node->first_child+i].directory);
    const auto group=original->directoryForPath("/story/group");
    assert(group!=original->root_directory);
    const auto* group_node=original->directory(group);
    // "book" is an illustrated story, i.e. its folder *is* the story: it is a
    // row inside /story/group, never an extra folder to navigate into.
    assert(group_node->descendants==1 && group_node->story_count==1 && group_node->child_count==1);
    assert(!original->children[group_node->first_child].directory);
    // No node is created for the story folder itself, so it cannot be entered.
    assert(original->directoryForPath("/story/group/book")==original->root_directory);
    // A loose MP3 is listed in its folder, which therefore does show as a folder.
    const auto audio_folder=original->directoryForPath("/story/audio");
    assert(audio_folder!=original->root_directory);
    assert(original->directory(audio_folder)->story_count==1);
    assert(original->directory(audio_folder)->descendants==1);
    // Unknown paths fall back to the root so the browser can never show nothing.
    assert(original->directoryForPath("/story/missing")==original->root_directory);
    Media::Playlist active, browse;
    assert(active.select(original,0));
    assert(browse.select(original,0,true) && browse.size()==1);
    assert(active.size()==3 && active.position()==0);
    // Peeking by offset must not copy the playlist (the track list paints four
    // rows per frame) and must wrap like move().
    assert(active.at(0)&&active.at(0)->name=="z.mp3");
    assert(active.at(2)&&active.at(2)->name=="b.mp3");
    assert(active.indexAt(1)==1 && active.indexAt(3)==0 && active.indexAt(-1)==2);
    assert(active.move(-1) && active.position()==2);
    assert(active.move(1) && active.position()==0);
    assert(browse.current()->name=="a.MP3");
    assert(browse.current()->id==Media::Library::nameId("a.MP3"));
    assert(!browse.select(original,0,true,0));
    touch(root/"music/new.mp3");
    assert(library.scan(dir)==Media::ScanResult::Ok);
    assert(original->tracks.size()==3 && active.size()==3 && library.snapshot()->tracks.size()==4);
    auto valid=library.snapshot();
#ifndef _WIN32  // creating symlinks needs admin/developer mode on Windows
    fs::create_symlink(root/"music/z.mp3",root/"music/link.mp3");
    assert(library.scan(dir)==Media::ScanResult::IoError);
    assert(library.snapshot()==valid);
    fs::remove(root/"music/link.mp3");
#endif
    // One file past kMaxTracks must be refused, and the refused scan must leave
    // the last good snapshot in place. (The old fixture used 301 files, from
    // before the track limit was raised to 2000.)
    for (std::size_t i=0;i<=Media::kMaxTracks;++i) touch(root/"music"/(std::to_string(i)+".mp3"));
    assert(library.scan(dir)==Media::ScanResult::LimitExceeded && library.snapshot()==valid);
    assert(gate.beginMaintenance(std::chrono::milliseconds(1)));
    assert(library.scan(dir)==Media::ScanResult::Busy);
    gate.endMaintenance();
    fs::remove_all(root);

    // A folder can be a story and a container at once ("book" is an illustrated
    // story and also holds a sub-folder): it has to appear as a story row in its
    // parent *and* as a folder when it has content below.
    char nested_dir[]="/tmp/storybox-tree.XXXXXX";
    assert(mkdtemp(nested_dir));
    const fs::path nested(nested_dir);
    touch(nested/"story/g/book/timeline.lrc");
    touch(nested/"story/g/book/audio.mp3");
    touch(nested/"story/g/book/sub/x.mp3");
    touch(nested/"story/g/book/sub/y.mp3");
    Storage::AccessGate nested_gate;
    Media::Library tree(nested_gate);
    assert(tree.scan(nested_dir)==Media::ScanResult::Ok);
    const auto snapshot=tree.snapshot();
    assert(snapshot->stories.size()==3);
    const auto g=snapshot->directoryForPath("/story/g");
    assert(g!=snapshot->root_directory);
    const auto* g_node=snapshot->directory(g);
    // Rows: folder "book", then the story "book".
    assert(g_node->child_count==2 && g_node->story_count==1 && g_node->descendants==3);
    assert(snapshot->children[g_node->first_child].directory);
    assert(!snapshot->children[g_node->first_child+1].directory);
    const auto book=snapshot->children[g_node->first_child].node;
    assert(snapshot->directories[book].name=="book" && snapshot->directories[book].descendants==2);
    assert(snapshot->stories[snapshot->children[g_node->first_child+1].node].title=="book");
    const auto sub=snapshot->directoryForPath("/story/g/book/sub");
    assert(sub!=snapshot->root_directory);
    assert(snapshot->directory(sub)->child_count==2 && snapshot->directory(sub)->descendants==2);
    assert(snapshot->directoryForPath("/story/g/book")==book);
    fs::remove_all(nested);
}
