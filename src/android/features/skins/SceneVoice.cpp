// The voice of a skin in a cutscene (the PC's entities/skin, SceneVoice.cpp there), in this build:
//  * The files: the PC's (package/coop/voices/<sex>/<SCENE>.ogg: the scene's whole track with CJ's lines in another
//    voice) made as the game's own cutscene tracks are here (tools/voices_mp3.py: MP3, 22050 Hz, mono, the same length)
//    and stored in the APK as assets/coop/voices/<sex>/<scene>.mp3 (tools/android_patch.py --voices).
//  * Chosen as the cutscene asks for its track (CAudioEngine::PreloadCutsceneTrack: its call from
//    CCutsceneMgr::LoadCutsceneData_preload goes through the PLT, after the scene's name is copied): the scene's CJ is
//    made of a skin (SceneCjModel, the rule the swap of CSPLAY goes by), a woman's or a man's by its ped type
//    (CPedModelInfo +0x54: CIVFEMALE, PROSTITUTE), and the APK has that scene's file. The call waits there for the
//    stream thread to open the track (CAECutsceneTrackManager::PreloadCutsceneTrack), so the choice is made before it
//    and read by that thread under a lock.
//  * Given to the game's own decoder: CAEMP3TrackLoader::GetDataStream (the stream thread's call through the PLT) makes
//    a CAEDataStream over the track's part of AUDIO/STREAMS/CUTSCENE.osw (a zip of Track_NNN.mp3 among the APK's
//    assets). For the chosen track that stream is pointed at our asset: closed, its name ours (its destructor frees it
//    with delete[]), from its start, its whole length. The game opens it as it opens its own assets (OS_FileOpen,
//    NvFOpen: by a path it puts in lower case, hence the files' names), plays and frees it. Its header (the beats of
//    trkhead.dat, +0x00) stays the game's. Not opened: the game's own track again.
//  * CAEDataStream (0x38 bytes): the header 0x00, the file 0x08, the name 0x10, opened 0x18, the place 0x1C, the start
//    0x20, the length 0x24 (0: the file's size, Initialise), the track 0x28, encrypted 0x2C.
//  * Each game chooses for itself: the tracks are as long as the game's, nothing goes over the network.
//  * A CUTSCENE.osw of the player's own folder (a dub) is what plays, with a skin as without one.
#include <cctype>
#include <cstring>
#include <mutex>
#include <string>

#include "common/lib/log/Log.h"
#include "features/skins/Skins.h"
#include "shared/game/Game.h"
#include "shared/platform/apk/Apk.h"

namespace coop::skins {

namespace {

using game::Field;

const std::string kVoices = "assets/coop/voices/";

std::mutex g_lock;
int g_track = -1;       // the track our file plays (the stream thread reads it)
std::string g_asset;    // that file's asset path
bool g_opened = false;  // the stream thread pointed the track's stream at it
std::string g_scene;

void (*o_preload)(void*, int16_t, uint8_t) = nullptr;
void* (*o_getStream)(void*, uint32_t) = nullptr;
int (*StreamClose)(void*) = nullptr;
bool (*StreamInit)(void*) = nullptr;
int (*StreamSeek)(void*, long, int) = nullptr;
const char* g_sceneName = nullptr;  // CCutsceneMgr::ms_cutsceneName: 8 bytes
const bool* g_running = nullptr;    // CCutsceneMgr::ms_running
void** g_infos = nullptr;           // CModelInfo::ms_modelInfoPtrs

std::string SceneName() {
    std::string s(g_sceneName, strnlen(g_sceneName, 8));
    for (char& c : s) {
        if (!isalnum((unsigned char)c) && c != '_') return std::string();
        c = (char)tolower((unsigned char)c);
    }
    return s;
}

// a woman's skin by its ped type (peds.ide: CIVFEMALE, PROSTITUTE): whose voice's files are its own
bool SkinIsFemale(int model) {
    void* mi = model > 0 && model < 20000 ? g_infos[model] : nullptr;
    int type = mi ? Field<int32_t>(mi, 0x54) : 0;
    return type == 5 || type == 22;
}

// the cutscene that loads now asks for its track: whose voice it gets
void Choose(int track) {
    std::string scene = SceneName(), asset;
    int model = scene.empty() ? 0 : SceneCjModel();
    if (model) {
        std::string file = std::string(SkinIsFemale(model) ? "female/" : "male/") + scene + ".mp3";
        const auto& stored = apk::Stored(kVoices);
        if (stored.count(file) && stored.at(file).size > 0) asset = "coop/voices/" + file;
        else LOGI("Cutscene %s: no voice file %s, the game's track plays", scene.c_str(), file.c_str());
    }
    std::lock_guard<std::mutex> hold(g_lock);
    g_scene = scene;
    g_opened = false;  // the track is asked for after this, so the stream thread is not at it now
    g_track = asset.empty() ? -1 : track;
    g_asset = asset;
}

void H_preload(void* audio, int16_t track, uint8_t wait) {
    Choose(track);
    o_preload(audio, track, wait);
    bool chosen, opened;
    std::string scene;
    {
        std::lock_guard<std::mutex> hold(g_lock);
        chosen = g_track >= 0, opened = g_opened, scene = g_scene;
        if (wait) g_track = -1;  // the track is ready, its stream made: the file is given for this request alone
    }
    if (opened) LOGI("Cutscene %s: the skin's voice plays (model %d)", scene.c_str(), SceneCjModel());
    else if (chosen && wait) LOGW("Cutscene %s: the game did not open the skin's voice file", scene.c_str());
}

void* H_getStream(void* loader, uint32_t track) {  // the stream thread
    void* s = o_getStream(loader, track);
    std::string asset;
    {
        std::lock_guard<std::mutex> hold(g_lock);
        if (g_track >= 0 && (uint32_t)g_track == track) asset = g_asset;
    }
    if (!s || asset.empty()) return s;
    char* before = Field<char*>(s, 0x10);
    uint32_t start = Field<uint32_t>(s, 0x20), length = Field<uint32_t>(s, 0x24);
    StreamClose(s);
    char* name = new char[asset.size() + 1];
    memcpy(name, asset.c_str(), asset.size() + 1);
    Field<char*>(s, 0x10) = name;
    Field<uint32_t>(s, 0x20) = 0, Field<uint32_t>(s, 0x24) = 0;  // the whole file
    bool ok = StreamInit(s);
    if (ok) {
        delete[] before;
    } else {  // the game's own track again
        Field<char*>(s, 0x10) = before;
        Field<uint32_t>(s, 0x20) = start, Field<uint32_t>(s, 0x24) = length;
        delete[] name;
        StreamInit(s);
    }
    StreamSeek(s, 0, 0);  // its start, as the game leaves its own
    std::lock_guard<std::mutex> hold(g_lock);
    g_opened = ok;
    return s;
}

}  // namespace

bool SceneVoiceOn() {
    if (!g_running || !*g_running || !g_sceneName) return false;
    std::string scene = SceneName();
    std::lock_guard<std::mutex> hold(g_lock);
    return g_opened && !scene.empty() && scene == g_scene;
}

void InstallVoice() {
    using game::Fn;
    if (apk::PlayerHas("audio/streams/cutscene.osw")) {
        LOGI("Skins: the cutscenes' sound is the player's own: no skin voice there");
        return;
    }
    StreamClose = Fn<int (*)(void*)>("_ZN13CAEDataStream5CloseEv");
    StreamInit = Fn<bool (*)(void*)>("_ZN13CAEDataStream10InitialiseEv");
    StreamSeek = Fn<int (*)(void*, long, int)>("_ZN13CAEDataStream4SeekEli");
    g_sceneName = (const char*)game::Addr("_ZN12CCutsceneMgr15ms_cutsceneNameE");
    g_infos = (void**)game::Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    g_running = (const bool*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    if (!StreamClose || !StreamInit || !StreamSeek || !g_sceneName || !g_infos ||
        !game::Hook("_ZN17CAEMP3TrackLoader13GetDataStreamEj", (void*)H_getStream, (void**)&o_getStream) ||
        !game::Hook("_ZN12CAudioEngine20PreloadCutsceneTrackEsh", (void*)H_preload, (void**)&o_preload)) {
        LOGW("Skins: no skin voice in cutscenes (a function of the game is missing)");
        return;
    }
    LOGI("Skins: the skin's voice in cutscenes, %zu files in the APK", apk::Stored(kVoices).size());
}

}  // namespace coop::skins
