// The voice of a skin in the story's lines and in what people say (the PC's entities/skin, StoryVoice.cpp there), in
// this build:
//  * The files: the PC's packs (<sex>/lines.pak: CJ's lines in another voice, names.pak: the others' lines with his
//    name cut, speech.pak: the people's speech with his name cut) a file a line (tools/voices_mp3.py), in the APK as
//    assets/coop/voices/<sex>/lines/<id>.mp3, names/<id>.mp3, speech/<id>.mp3. A story line's id is 2000 + 200 x
//    (bank - 147) + sound, a speech line's (bank << 16) | sound: this build's banks are the PC's (BankLkup.dat).
//  * Given to the game as it loads the sound: its bank loader works on a thread of its own (LoadTask::Load,
//    LoadTask::TryLoadSound: the bank at +0x18 of the task, the sound its argument) and reads the sound's MP3 out of the
//    bank's zip (assets/audio/sfx/*.osw: Bank_NNN/sound_NNN.mp3), decodes it whole (CAEMP3Decoder::DecodeEntireFile:
//    the PCM, its channels, rate and length), makes an OpenAL buffer of it and frees the PCM. No sound lies in memory to
//    be written over afterwards as the PC's mod does, so the decoder (its call through the PLT) is given our MP3 while
//    TryLoadSound (through the PLT too) of a sound we have runs on that thread. The buffer is made of what the decoder
//    gave: our line's rate and length (the PC's lines are as long as the game's).
//  * Whose line: the story's CJ is our own player, and the host for the host's lines our game loads for it
//    (mission-speech: HostLine); what people say by themselves goes by our own player. A skin is a woman's or a man's
//    by its ped type. The choice is made on the game thread each frame and read by the loader's: a line loaded before
//    the skin was put on stays as it is until the game loads it again (it keeps a line its slot already holds).
//  * Each game chooses for itself: nothing goes over the network.
//  * A bank of the player's own folder (a dub: SCRIPT.osw, the SPC_*.osw) is what plays, with a skin as without one.
#include <atomic>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "common/lib/log/Log.h"
#include "entities/player/Players.h"
#include "features/skins/ShownText.h"
#include "features/skins/Skins.h"
#include "shared/game/Game.h"
#include "shared/game/Streaming.h"
#include "shared/net/Session.h"
#include "shared/platform/apk/Apk.h"

namespace coop::skins {

namespace {

using game::Field;

// SND_BANK_SCRIPT_FIRST on: the 218 banks of SCRIPT.osw (BankLkup.dat). With more of them the people's speech of the
// banks 365-546 was taken for the story's, and the gangs' lines kept the name (16.12)
constexpr int kFirstBank = 147, kFirstLine = 2000, kPerBank = 200, kBanks = 218;
constexpr int kSpeechBanks = 1024, kSpeechSounds = 400;
constexpr uint32_t kMaxLineBytes = 4u << 20;
const std::string kVoices = "assets/coop/voices/";

enum : int { CJ_VOICE = 0, WOMAN = 1, MAN = 2 };
std::atomic<int> g_ourVoice{CJ_VOICE}, g_hostVoice{CJ_VOICE};
std::mutex g_lock;
std::set<int> g_hostLines;  // the samples of the host's lines this game loaded for it

struct Loading {
    bool on;
    int bank, sound;
};
thread_local Loading t_loading{};  // the loader thread's sound now

bool (*o_tryLoad)(void*, int, void*) = nullptr;
void* (*o_decode)(uint8_t*, uint32_t, uint32_t*, uint32_t*, uint32_t*, uint32_t*) = nullptr;
void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
void** g_infos = nullptr;
const bool* g_csRunning = nullptr;   // CCutsceneMgr::ms_running
bool g_namesPack = false;            // the APK has the others' lines without the name
bool g_ownLines = false, g_ownSpeech = false;  // the story's lines, the people's speech are the player's own files
std::deque<std::u16string> g_shown;  // lines shown without the name: CMessages keeps the pointer

int VoiceOf(void* ped) {
    int model = ped ? Field<int16_t>(ped, 0x32) : 0;
    void* mi = model > 0 && model < 20000 && game::ModelType(model) == 7 ? g_infos[model] : nullptr;
    if (!mi) return CJ_VOICE;
    int type = Field<int32_t>(mi, 0x54);  // CPedModelInfo::m_nPedType: CIVFEMALE, PROSTITUTE
    return type == 5 || type == 22 ? WOMAN : MAN;
}

// the APK's voice files, taken once on install: the loader thread reads this map only (apk::Stored's cache of the
// folders gets the skin packs' later, on the game thread)
const std::map<std::string, apk::Entry>* g_voices = nullptr;

const apk::Entry* Stored(const std::string& name) {
    auto it = g_voices ? g_voices->find(name) : std::map<std::string, apk::Entry>::const_iterator();
    return g_voices && it != g_voices->end() && it->second.size > 0 && it->second.size <= kMaxLineBytes ? &it->second : nullptr;
}

// our file for that sound, null: the game's own (the loader thread)
const apk::Entry* Ours(int bank, int sound) {
    if (bank >= kFirstBank && bank < kFirstBank + kBanks && sound >= 0 && sound < kPerBank) {
        if (g_ownLines) return nullptr;
        int id = kFirstLine + kPerBank * (bank - kFirstBank) + sound;
        bool hosts;
        {
            std::lock_guard<std::mutex> hold(g_lock);
            hosts = g_hostLines.count(id) > 0;
        }
        int voice = hosts ? g_hostVoice.load() : g_ourVoice.load();
        if (voice == CJ_VOICE) return nullptr;
        if (const apk::Entry* e = Stored((voice == WOMAN ? "female/lines/" : "male/lines/") + std::to_string(id) + ".mp3")) return e;
        return Stored("names/" + std::to_string(id) + ".mp3");
    }
    if (g_ownSpeech || g_ourVoice.load() == CJ_VOICE || bank < 0 || bank >= kSpeechBanks || sound < 0 || sound >= kSpeechSounds) return nullptr;
    return Stored("speech/" + std::to_string(((uint32_t)bank << 16) | (uint32_t)sound) + ".mp3");
}

bool H_tryLoad(void* task, int sound, void* data) {
    t_loading = {true, Field<int32_t>(task, 0x18), sound};
    bool ok = o_tryLoad(task, sound, data);
    t_loading.on = false;
    return ok;
}

void* H_decode(uint8_t* mp3, uint32_t size, uint32_t* bytes, uint32_t* channels, uint32_t* rate, uint32_t* ms) {
    if (t_loading.on) {
        t_loading.on = false;  // the one decode of the sound TryLoadSound loads
        std::vector<uint8_t> ours;
        const apk::Entry* e = Ours(t_loading.bank, t_loading.sound);
        if (e && apk::Read(*e, ours)) {
            if (void* pcm = o_decode(ours.data(), (uint32_t)ours.size(), bytes, channels, rate, ms)) {
                LOGD("Skin voice: bank %d sound %d said by the skin", t_loading.bank, t_loading.sound);
                return pcm;  // freed by the game with free(), as its own
            }
            LOGW("Skin voice: bank %d sound %d: our file did not decode, the game's own plays", t_loading.bank, t_loading.sound);
        }
    }
    return o_decode(mp3, size, bytes, channels, rate, ms);
}

}  // namespace

// A line as it is shown (the PC's SceneLine and StoryLine): without CJ's name while the scene's track with a skin's voice
// plays, or for a dialogue line ("~z~") of the story while the skin's lines play (the others' are said without it). The
// PC's rules on this build's 16-bit text, English and the mobile Russian translation (ShownText.h).
const int16_t* ShownLine(const int16_t* text, bool hosts) {
    if (!text) return text;
    bool dialogue = text[0] == '~' && text[1] == 'z' && text[2] == '~';
    bool cutscene = g_csRunning && *g_csRunning;
    if (cutscene ? !SceneVoiceOn() : !dialogue || !g_namesPack || (hosts ? g_hostVoice : g_ourVoice).load() == CJ_VOICE)
        return text;
    bool same = true;
    std::u16string out = skin::WithoutName16((const char16_t*)text, same);
    if (same) return text;
    if (out.empty()) return nullptr;  // it was his name alone
    g_shown.push_back(std::move(out));
    if (g_shown.size() > 32) g_shown.pop_front();
    return (const int16_t*)g_shown.back().c_str();
}

void HostLine(int sample) {
    std::lock_guard<std::mutex> hold(g_lock);
    if (g_hostLines.size() > 4096) g_hostLines.clear();
    g_hostLines.insert(sample);
}

void UpdateLines() {
    if (!FindPlayerPed) return;
    g_ourVoice = VoiceOf(FindPlayerPed(-1));
    int host = net::Net().Online() && !net::Net().IsHost() ? players::HandleOf(net::Net().HostId()) : -1;
    g_hostVoice = VoiceOf(host >= 0 && GetPed ? GetPed(host) : nullptr);
}

void InstallLines() {
    using game::Fn;
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    g_infos = (void**)game::Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    g_csRunning = (const bool*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    const auto& stored = apk::Stored(kVoices);
    g_voices = &stored;
    size_t files = stored.size();
    auto names = stored.lower_bound("names/");
    g_ownLines = apk::PlayerHas("audio/sfx/script.osw");
    for (const char* bank : {"ea", "fa", "ga", "na", "pa"})
        g_ownSpeech |= apk::PlayerHas((std::string("audio/sfx/spc_") + bank + ".osw").c_str());
    if (g_ownLines || g_ownSpeech)
        LOGI("Skins: the player's own %s: no skin voice there", !g_ownSpeech ? "story lines" : g_ownLines ? "story lines and speech" : "speech");
    g_namesPack = !g_ownLines && names != stored.end() && names->first.compare(0, 6, "names/") == 0;
    if (!FindPlayerPed || !GetPed || !g_infos || !files ||
        !game::Hook("_ZN13CAEMP3Decoder16DecodeEntireFileEPhjPjS1_S1_S1_", (void*)H_decode, (void**)&o_decode) ||
        !game::Hook("_ZN8LoadTask12TryLoadSoundEiR9SoundData", (void*)H_tryLoad, (void**)&o_tryLoad)) {
        FindPlayerPed = nullptr;
        LOGW("Skins: no skin voice in the lines (%s)", files ? "a function of the game is missing" : "no voice files in the APK");
        return;
    }
    LOGI("Skins: the skin's voice in the story's lines and the people's speech");
}

}  // namespace coop::skins
