#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>

#include "cJSON.h"

#include "ai_session.h"
#include "media_library.h"
#include "parental_binding.h"
#include "parental_policy.h"
#include "playback.h"
#include "video_library.h"

namespace App {

using CatalogPtr = std::shared_ptr<const Media::Catalog>;

// Catalog access. snapshots are shared_ptr so a page can keep one alive while
// a rescan publishes a new one.
CatalogPtr catalog();
Media::Playlist& playlist();
Audio::Playback& playback();
// Storage lease gate for synchronous reads (story LRC, JPEG panels).
Storage::AccessGate& storageGate();

// Loads the v2 index cache; falls back to a full scan (blocking, SD I/O) and
// writes the index back. Returns false when the card is missing or the scan
// failed, leaving the previous catalog untouched.
bool refreshCatalog();

// Plays the current playlist entry. Returns ESP_OK when the command was queued.
bool playCurrent(bool auto_start);
// Same, but resumes a track at a byte offset (per-folder memory).
bool playCurrentAt(uint32_t offset_bytes, uint32_t seconds, bool auto_start);
bool hasResume(const char* folder, uint32_t* track, uint32_t* seconds, uint32_t* offset_bytes);
// Writes the current track + position into the per-folder resume record.
void saveProgress();
// Reopens the remembered track in the player page after boot (paused).
void restoreLastSession();
bool stopPlayback();
void pausePlayback(bool paused);
// What the phone should show in evt:state. Set by the page that started the
// media ("music"/"story") and cleared when playback stops.
void setNowPlaying(const char* mode, const char* title);

// Opens the story player for a catalog index (pushes the page).
void openStory(std::size_t index);
// Catalog index of the story currently on the player page, or -1.
void setCurrentStory(int index);
int currentStory();
void setCurrentVideo(int index);
int currentVideo();

// Parental control. A device without a valid PCTL record is provisioned with
// permissive defaults on first boot; every play entry goes through
// playbackAllowed() and the volume through clampVolume().
bool parentalReady();
Persistence::PolicyLock parentalLock();
const char* parentalBindCode();
bool parentalBound();
bool playbackAllowed();
int clampVolume(int value);
bool storyAllowed(std::size_t index);
bool categoryAllowed(int category);
void parentalTick(bool playing);
void parentalSaveIfDirty(uint32_t now_ms);
const char* lockReasonText(Persistence::PolicyLock lock);
uint32_t parentalUsedSeconds();

// Parental settings editing. The page is gated by the PIN: unlockParental()
// marks the session (5 minutes) so re-entering the page does not ask again.
Persistence::ParentalRecord parentalRecord();
bool parentalApply(const Persistence::ParentalRecord& record);
bool parentalHasPin();
bool parentalUnlocked();
bool unlockParental(const char* pin);
void lockParentalSession();
bool parentalSetPin(const char* pin);
void openParentalSettings();

Media::Catalog emptyCatalog();

// ---- Video catalog access for the local voice intent / page replacement ----
// Refreshes (if stale) and returns the video catalog snapshot used by the list
// page; nullptr when the card is not mounted or the scan failed.
Video::CatalogPtr refreshVideoCatalog();
// Opens the video player page for a catalog index using the given snapshot.
bool openVideoAt(std::size_t index, Video::CatalogPtr catalog);

// ---- Voice assistant (CONFIG_STORYBOX_AI) ---------------------------------
enum class VoiceGate : uint8_t { None = 0, ChildLock = 1, TimeLimit = 2, NoKey = 3 };

// True when the build was compiled with CONFIG_STORYBOX_AI.
bool voiceAvailable();
// Policy gate evaluated on the UI task (child lock / quota / bedtime / key).
VoiceGate voiceGate();
bool voiceConfigured();
bool voiceEnabledFlag();
bool voiceSafetyFlag();
const char* voiceKeySummary();  // "已配置（…a1b2）" or "未配置"; never the key
const char* voiceWakeWordText();
bool voiceSetEnabled(bool enabled);
bool voiceSetSafety(bool enabled);

// Entry from the home tile ("语音") or long-press OK: runs voiceGate(), plays
// the local fixed prompt on a locked device without touching the screen, or
// stops playback, opens the voice page and starts a conversation.
void openVoiceEntry();
// Voice page controls (OK / Home / long OK).
void voiceToggleKey();
void voiceLeavePage();
// Snapshot for pages_voice (copy; safe).
Ai::SessionSnapshot voiceSnapshot();
// True while a conversational session is active (billable); prompts are not.
bool voiceSessionActive();
bool voicePromptActive();
// Ambiguous local intent candidates shown on the voice page.
int voiceCandidateCount();
const char* voiceCandidateTitle(int index);
int voiceCandidateSelected();
void voiceCandidateMove(int delta);
bool voiceCandidateConfirm();

// App-loop integration hooks (called from app.cpp).
void voiceAppInit();
void voiceAppLoop(uint32_t now);
// Host/BLE "ai" route; fills `data`, returns nullptr or an error code string.
const char* voiceAppHandleRequest(const cJSON* request, cJSON* data);

}
