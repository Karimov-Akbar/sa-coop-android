#include "features/voice/Voice.h"

#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>
#include <SLES/OpenSLES_AndroidConfiguration.h>
#include <jni.h>
#include <mod/amlmod.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <deque>
#include <map>
#include <mutex>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "features/voice/Adpcm.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/Dialogs.h"
#include "shared/ui/Ui.h"
#include "shared/ui/chat/Chat.h"

namespace coop::voice {

namespace {

using game::CVector;
using game::Field;

constexpr int kFrame = 320;                          // 20 ms at 16 kHz (SL_SAMPLINGRATE_16)
constexpr size_t kMaxQueue = 12, kStartQueue = 3;    // 240 ms at most, 60 ms before a stream starts
constexpr size_t kMaxCaptured = 8;                   // ours not sent yet: older ones go
constexpr uint32_t kSystem = 0xFFC8C8C8, kRed = 0xFFFF6464;
const char* const kPermission = "android.permission.RECORD_AUDIO";
using Frame = std::array<int16_t, kFrame>;

struct Stream {
    std::deque<Frame> queue;
    bool started = false;
};
struct Heard {
    uint16_t seq = 0;
    bool any = false;
    uint64_t lastMs = 0;  // its last frame
};

// shared with OpenSL's threads
std::mutex g_mx;
std::map<uint8_t, Stream> g_in;  // the others' frames
std::deque<Frame> g_captured;    // ours, whole frames
// Android's UI thread's taps on the button, taken on the game's thread
std::atomic<int> g_taps{0};
int g_finger = -1;  // the UI thread's

// OpenSL
SLObjectItf g_engineObj = nullptr, g_mixObj = nullptr, g_playerObj = nullptr, g_recObj = nullptr;
SLEngineItf g_engine = nullptr;
SLAndroidSimpleBufferQueueItf g_playQueue = nullptr, g_recQueue = nullptr;
SLRecordItf g_record = nullptr;
int16_t g_playBuf[2][kFrame] = {}, g_recBuf[2][kFrame] = {};
int g_playNext = 0, g_recNext = 0;
bool g_playFailed = false;  // not tried again this session

// the game's thread's
bool g_talking = false;
uint16_t g_seq = 0;
adpcm::State g_enc;
std::map<uint8_t, Heard> g_heard;
void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;

SLDataFormat_PCM Pcm16k() {
    return {SL_DATAFORMAT_PCM, 1, SL_SAMPLINGRATE_16, SL_PCMSAMPLEFORMAT_FIXED_16, SL_PCMSAMPLEFORMAT_FIXED_16,
            SL_SPEAKER_FRONT_CENTER, SL_BYTEORDER_LITTLEENDIAN};
}

bool Engine() {
    if (g_engine) return true;
    if (slCreateEngine(&g_engineObj, 0, nullptr, 0, nullptr, nullptr) != SL_RESULT_SUCCESS ||
        (*g_engineObj)->Realize(g_engineObj, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS ||
        (*g_engineObj)->GetInterface(g_engineObj, SL_IID_ENGINE, &g_engine) != SL_RESULT_SUCCESS) {
        if (g_engineObj) (*g_engineObj)->Destroy(g_engineObj);
        g_engineObj = nullptr, g_engine = nullptr;
        return false;
    }
    return true;
}

// OpenSL's thread: the next 20 ms of everyone who talks, mixed
void OnPlayed(SLAndroidSimpleBufferQueueItf q, void*) {
    int32_t mix[kFrame] = {};
    {
        std::lock_guard<std::mutex> lock(g_mx);
        for (auto& [id, s] : g_in) {
            if (!s.started && s.queue.size() >= kStartQueue) s.started = true;
            if (!s.started) continue;
            if (s.queue.empty()) {  // it stopped talking: buffered again before the next words
                s.started = false;
                continue;
            }
            const Frame& f = s.queue.front();
            for (int k = 0; k < kFrame; ++k) mix[k] += f[k];
            s.queue.pop_front();
        }
    }
    int16_t* out = g_playBuf[g_playNext];
    g_playNext ^= 1;
    for (int k = 0; k < kFrame; ++k) out[k] = (int16_t)std::clamp(mix[k], -32768, 32767);
    (*q)->Enqueue(q, out, sizeof(int16_t) * kFrame);
}

bool StartPlayback() {
    if (g_playerObj) return true;
    if (g_playFailed || !Engine()) return false;
    SLDataLocator_AndroidSimpleBufferQueue bq = {SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, 2};
    SLDataFormat_PCM pcm = Pcm16k();
    SLDataSource src = {&bq, &pcm};
    SLDataLocator_OutputMix mixLoc = {SL_DATALOCATOR_OUTPUTMIX, nullptr};
    SLDataSink sink = {&mixLoc, nullptr};
    const SLInterfaceID ids[1] = {SL_IID_ANDROIDSIMPLEBUFFERQUEUE};
    const SLboolean req[1] = {SL_BOOLEAN_TRUE};
    SLPlayItf play = nullptr;
    bool ok = (*g_engine)->CreateOutputMix(g_engine, &g_mixObj, 0, nullptr, nullptr) == SL_RESULT_SUCCESS &&
              (*g_mixObj)->Realize(g_mixObj, SL_BOOLEAN_FALSE) == SL_RESULT_SUCCESS;
    mixLoc.outputMix = g_mixObj;
    ok = ok && (*g_engine)->CreateAudioPlayer(g_engine, &g_playerObj, &src, &sink, 1, ids, req) == SL_RESULT_SUCCESS &&
         (*g_playerObj)->Realize(g_playerObj, SL_BOOLEAN_FALSE) == SL_RESULT_SUCCESS &&
         (*g_playerObj)->GetInterface(g_playerObj, SL_IID_PLAY, &play) == SL_RESULT_SUCCESS &&
         (*g_playerObj)->GetInterface(g_playerObj, SL_IID_ANDROIDSIMPLEBUFFERQUEUE, &g_playQueue) == SL_RESULT_SUCCESS &&
         (*g_playQueue)->RegisterCallback(g_playQueue, OnPlayed, nullptr) == SL_RESULT_SUCCESS &&
         (*play)->SetPlayState(play, SL_PLAYSTATE_PLAYING) == SL_RESULT_SUCCESS;
    if (ok) {
        for (int i = 0; i < 2; ++i) (*g_playQueue)->Enqueue(g_playQueue, g_playBuf[i], sizeof(int16_t) * kFrame);  // silence first
        LOGI("Voice: playback started");
        return true;
    }
    LOGE("Voice: OpenSL ES playback could not start");
    if (g_playerObj) (*g_playerObj)->Destroy(g_playerObj);
    if (g_mixObj) (*g_mixObj)->Destroy(g_mixObj);
    g_playerObj = g_mixObj = nullptr, g_playQueue = nullptr;
    g_playFailed = true;
    return false;
}

void StopPlayback() {
    if (g_playerObj) (*g_playerObj)->Destroy(g_playerObj);  // waits for its callback
    if (g_mixObj) (*g_mixObj)->Destroy(g_mixObj);
    g_playerObj = g_mixObj = nullptr, g_playQueue = nullptr;
    g_playFailed = false;
}

// OpenSL's thread: 20 ms of our microphone
void OnRecorded(SLAndroidSimpleBufferQueueItf q, void*) {
    Frame f;
    std::copy(g_recBuf[g_recNext], g_recBuf[g_recNext] + kFrame, f.begin());
    {
        std::lock_guard<std::mutex> lock(g_mx);
        g_captured.push_back(f);
        while (g_captured.size() > kMaxCaptured) g_captured.pop_front();
    }
    (*q)->Enqueue(q, g_recBuf[g_recNext], sizeof(int16_t) * kFrame);
    g_recNext ^= 1;
}

void StopCapture() {
    if (g_record) (*g_record)->SetRecordState(g_record, SL_RECORDSTATE_STOPPED);
    if (g_recObj) (*g_recObj)->Destroy(g_recObj);
    g_recObj = nullptr, g_record = nullptr, g_recQueue = nullptr;
    std::lock_guard<std::mutex> lock(g_mx);
    g_captured.clear();
}

bool StartCapture() {
    if (g_recObj) return true;
    if (!Engine()) return false;
    SLDataLocator_IODevice dev = {SL_DATALOCATOR_IODEVICE, SL_IODEVICE_AUDIOINPUT, SL_DEFAULTDEVICEID_AUDIOINPUT, nullptr};
    SLDataSource src = {&dev, nullptr};
    SLDataLocator_AndroidSimpleBufferQueue bq = {SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, 2};
    SLDataFormat_PCM pcm = Pcm16k();
    SLDataSink sink = {&bq, &pcm};
    const SLInterfaceID ids[2] = {SL_IID_ANDROIDSIMPLEBUFFERQUEUE, SL_IID_ANDROIDCONFIGURATION};
    const SLboolean req[2] = {SL_BOOLEAN_TRUE, SL_BOOLEAN_FALSE};
    if ((*g_engine)->CreateAudioRecorder(g_engine, &g_recObj, &src, &sink, 2, ids, req) != SL_RESULT_SUCCESS) {
        g_recObj = nullptr;
        return false;
    }
    // the platform's echo canceller and noise suppressor (set before Realize): the phone's speaker is next to its microphone
    SLAndroidConfigurationItf cfg = nullptr;
    if ((*g_recObj)->GetInterface(g_recObj, SL_IID_ANDROIDCONFIGURATION, &cfg) == SL_RESULT_SUCCESS && cfg) {
        SLuint32 preset = SL_ANDROID_RECORDING_PRESET_VOICE_COMMUNICATION;
        (*cfg)->SetConfiguration(cfg, SL_ANDROID_KEY_RECORDING_PRESET, &preset, sizeof preset);
    }
    g_recNext = 0;
    bool ok = (*g_recObj)->Realize(g_recObj, SL_BOOLEAN_FALSE) == SL_RESULT_SUCCESS &&
              (*g_recObj)->GetInterface(g_recObj, SL_IID_RECORD, &g_record) == SL_RESULT_SUCCESS &&
              (*g_recObj)->GetInterface(g_recObj, SL_IID_ANDROIDSIMPLEBUFFERQUEUE, &g_recQueue) == SL_RESULT_SUCCESS &&
              (*g_recQueue)->RegisterCallback(g_recQueue, OnRecorded, nullptr) == SL_RESULT_SUCCESS &&
              (*g_recQueue)->Enqueue(g_recQueue, g_recBuf[0], sizeof(int16_t) * kFrame) == SL_RESULT_SUCCESS &&
              (*g_recQueue)->Enqueue(g_recQueue, g_recBuf[1], sizeof(int16_t) * kFrame) == SL_RESULT_SUCCESS &&
              (*g_record)->SetRecordState(g_record, SL_RECORDSTATE_RECORDING) == SL_RESULT_SUCCESS;
    if (!ok) StopCapture();
    return ok;
}

// ---- RECORD_AUDIO at run time (Android 6 on): Context.checkSelfPermission, Activity.requestPermissions on the UI thread
JNIEnv* Env() {
    JavaVM* vm = aml ? aml->GetJavaVM() : nullptr;
    JNIEnv* env = nullptr;
    if (!vm) return nullptr;
    if (vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK && vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
    return env;
}

bool HavePermission() {
    JNIEnv* env = Env();
    jobject ctx = env ? aml->GetAppContextObject() : nullptr;
    if (!ctx) return false;
    jclass cls = env->GetObjectClass(ctx);
    jmethodID check = env->GetMethodID(cls, "checkSelfPermission", "(Ljava/lang/String;)I");
    env->DeleteLocalRef(cls);
    if (!check) {  // before Android 6: granted with the install
        env->ExceptionClear();
        return true;
    }
    jstring perm = env->NewStringUTF(kPermission);
    jint r = env->CallIntMethod(ctx, check, perm);
    if (env->ExceptionCheck()) env->ExceptionClear(), r = -1;
    env->DeleteLocalRef(perm);
    return r == 0;  // PERMISSION_GRANTED
}

void RequestOnUi(void*) {
    JNIEnv* env = Env();
    jobject activity = env ? aml->GetCurrentActivity() : nullptr;
    if (!activity) return;
    jclass cls = env->GetObjectClass(activity);
    jmethodID ask = env->GetMethodID(cls, "requestPermissions", "([Ljava/lang/String;I)V");
    env->DeleteLocalRef(cls);
    if (!ask) {
        env->ExceptionClear();
        return;
    }
    jclass str = env->FindClass("java/lang/String");
    jstring perm = env->NewStringUTF(kPermission);
    jobjectArray list = env->NewObjectArray(1, str, perm);
    env->CallVoidMethod(activity, ask, list, 4719);
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(list);
    env->DeleteLocalRef(perm);
    env->DeleteLocalRef(str);
}

// a round button where the mobile SA-MP clients have theirs, by the right thumb: under the HUD's weapon and health (to
// 0.19 of the height) and left of the game's own column, whose camera button in a vehicle (0.27-0.36 of the height, 0.09
// of it off the right edge) touched it in the column itself (24.11)
std::atomic<float> g_micX{-1.0f};  // where the game's frame put it: left of a button of the game's there (ui::GameButtonAt)
void Button(float& cx, float& cy, float& r) {
    float W = ui::ScreenW(), H = ui::ScreenH();
    r = H * 0.045f, cx = g_micX >= 0.0f ? (float)g_micX : W - H * 0.27f, cy = H * 0.30f;
}
void PlaceButton() {  // the game's thread; held, it stays where the finger put it down
    if (g_finger >= 0) return;
    float W = ui::ScreenW(), H = ui::ScreenH(), x = W - H * 0.27f;
    for (int k = 0; k < 3 && ui::GameButtonAt(x, H * 0.30f, H * 0.045f * 1.15f); ++k) x -= H * 0.045f * 2.4f;
    g_micX = x;
}

void SetTalking(bool on) {
    if (on == g_talking) return;
    if (!on) {
        StopCapture();
        g_talking = false;
        chat::Add(TR("Микрофон выключен.", "The microphone is off."), kSystem);
        return;
    }
    if (!ui::DialogsAvailable()) {  // AML 1.4.0: no activity to ask the player through
        chat::Add(TR("Для микрофона нужен AML 1.5.0.", "The microphone needs AML 1.5.0."), kRed);
        return;
    }
    if (!HavePermission()) {
        aml->PushToJavaUIThread(RequestOnUi, nullptr);
        chat::Add(TR("Разрешите игре доступ к микрофону и нажмите кнопку ещё раз.",
                     "Allow the game to use the microphone and press the button again."),
                  kSystem);
        return;
    }
    if (!StartCapture()) {
        chat::Add(TR("Микрофон не включился. Возможно, у этой копии игры нет разрешения на запись звука.",
                     "The microphone did not start. This copy of the game may not have permission to record sound."),
                  kRed);
        LOGE("Voice: the recorder could not start");
        return;
    }
    g_talking = true;
    g_enc = {};
    chat::Add(TR("Микрофон включён. Другие игроки вас слышат.", "The microphone is on. The other players can hear you."), kSystem);
    LOGI("Voice: microphone on");
}

// Over full scale a voice made louder bends softly into it instead of being cut (a cut flat top crackles): straight up to
// 24000, then along tanh to 32767
float Limit(float x) {
    constexpr float kKnee = 24000.0f, kRoom = 32767.0f - kKnee;
    float a = std::fabs(x);
    if (a <= kKnee) return x;
    return std::copysign(kKnee + kRoom * std::tanh((a - kKnee) / kRoom), x);
}

// [voice] proximity, the PC's: 1 full volume up to 15 m, then down to a radio-like floor at 80 m (co-op partners keep
// talking); 2 (#155) down to nothing at 60 m, nothing from another interior or from a player not placed yet; 0 one volume
float Proximity(uint8_t id) {
    int mode = Cfg().voiceProximity;
    void* me = FindPlayerPed(-1);
    auto* b = me ? Field<uint8_t*>(me, 0x18) : nullptr;
    if (mode == 0 || !b) return 1.0f;
    float x = 0, y = 0, z = 0;
    int8_t area = 0;
    int how = 0;
    if (!players::StateOf(id, x, y, z, area, how)) return mode == 2 ? 0.0f : 1.0f;
    const CVector& q = *(CVector*)(b + 0x30);
    float d = std::sqrt((x - q.x) * (x - q.x) + (y - q.y) * (y - q.y) + (z - q.z) * (z - q.z));
    if (mode == 2) return area != game::PlayerArea(me) ? 0.0f : std::clamp(1.0f - (d - 15.0f) / 45.0f, 0.0f, 1.0f);
    return std::clamp(1.0f - (d - 15.0f) / 65.0f, 0.35f, 1.0f);
}

void Handle(uint8_t from, Reader& r) {
    uint16_t seq = r.U16();
    std::vector<uint8_t> data = r.Bytes(1024);
    std::vector<int16_t> pcm;
    if (!r.Ok() || from == net::Net().MyId() || !adpcm::Decode(data.data(), data.size(), pcm) || pcm.size() != kFrame) return;
    Heard& h = g_heard[from];
    if (h.any && (int16_t)(seq - h.seq) <= 0) return;  // late or twice
    h.seq = seq, h.any = true, h.lastMs = NowMs();
    float own = Muted(from) ? 0.0f : Volume(from) / 100.0f;
    if (!Cfg().voiceEnabled || own <= 0.0f || !StartPlayback()) return;  // a player not heard is not played at all
    float vol = Cfg().voiceVolume * Proximity(from) * own;
    Frame f;
    for (int k = 0; k < kFrame; ++k)  // as before up to full volume, bent softly only when made louder
        f[k] = (int16_t)(vol > 1.0f ? Limit(pcm[k] * vol) : std::clamp(pcm[k] * vol, -32768.0f, 32767.0f));
    std::lock_guard<std::mutex> lock(g_mx);
    Stream& s = g_in[from];
    s.queue.push_back(f);
    while (s.queue.size() > kMaxQueue) s.queue.pop_front();
}

}  // namespace

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    net::Net().SetHandler(proto::G_VOICE, Handle);
}

void Update() {
    if (!net::Net().Online()) return;
    for (int taps = g_taps.exchange(0); taps > 0; --taps) SetTalking(!g_talking);
    if (!g_talking) return;
    std::deque<Frame> frames;
    {
        std::lock_guard<std::mutex> lock(g_mx);
        frames.swap(g_captured);
    }
    float gain = Cfg().micGain;  // [voice] mic_gain
    for (Frame f : frames) {
        if (gain != 1.0f)
            for (int16_t& s : f) s = (int16_t)std::clamp(s * gain, -32768.0f, 32767.0f);
        std::vector<uint8_t> data = adpcm::Encode(f.data(), kFrame, g_enc);
        Writer w(proto::G_VOICE);
        w.U16(g_seq++);
        w.Bytes(data.data(), data.size());
        net::Net().Send(proto::CH_VOICE, w);
    }
}

void Draw() {
    if (!net::Net().Online() || !Cfg().voiceEnabled) return;
    PlaceButton();
    float cx, cy, r;
    Button(cx, cy, r);
    ui::Disc(cx, cy, r, g_talking ? 0xE0B42828 : g_finger >= 0 ? 0xC0405060 : 0xA0000000);  // red while it sends
    ui::Ring(cx, cy, r, g_talking ? 0xFFFF8080 : 0xFFDCE1E6);
    ui::Mic(cx, cy, r * 1.1f, g_talking ? 0xFFFFFFFF : 0xFFB4BEC8);
    // who is heard now, wherever they are, on the left as the PC shows them (the name tag needs them in sight)
    float H = ui::ScreenH(), y = H * 0.62f, small = 0.028f;
    for (auto& [id, heard] : g_heard)
        if (Speaking(id) && !Muted(id) && Volume(id) > 0) {
            float x = H * 0.022f;
            x += ui::TalkMark(x, y, small, 0xFFFFDC50);
            ui::Text(x, y, net::Net().PeerName(id), small, 0xFFFFFFFF);
            y += ui::LineHeight(small);
        }
}

bool Speaking(uint8_t id) {
    auto it = g_heard.find(id);
    return it != g_heard.end() && NowMs() - it->second.lastMs < 300;
}

bool Transmitting() { return g_talking; }

int Volume(uint8_t id) {
    auto it = Cfg().voiceVolumes.find(net::Net().PeerName(id));
    return it != Cfg().voiceVolumes.end() ? it->second : 100;
}

bool Muted(uint8_t id) { return Cfg().voiceMuted.count(net::Net().PeerName(id)) != 0; }

void SetVolume(uint8_t id, int percent) {
    std::string name = net::Net().PeerName(id);
    percent = std::clamp(percent, 0, 200);
    if (percent == 100) Cfg().voiceVolumes.erase(name);
    else Cfg().voiceVolumes[name] = percent;
}

void SetMuted(uint8_t id, bool muted) {
    std::string name = net::Net().PeerName(id);
    if (muted) Cfg().voiceMuted.insert(name);
    else Cfg().voiceMuted.erase(name);
    SaveVolumes();
}

void SaveVolumes() {
    Cfg().Save();
    LOGI("Voice: the players' volumes saved (%zu set, %zu muted)", Cfg().voiceVolumes.size(), Cfg().voiceMuted.size());
}

bool Touch(int type, int id, int x, int y) {
    if (!net::Net().Online() || !Cfg().voiceEnabled) return false;
    float cx, cy, r;
    Button(cx, cy, r);
    bool inside = std::hypot(x - cx, y - cy) <= r * 1.15f;  // a little round it too
    if (type == 2 && ui::TouchDown() && g_finger < 0 && inside) {  // down: its touch stays ours until it lifts
        g_finger = id;
        return true;
    }
    if (id != g_finger) return false;
    if (type == 1) {
        g_finger = -1;
        if (inside) ++g_taps;
    }
    return true;
}

void Clear() {
    StopCapture();
    StopPlayback();
    g_talking = false;
    g_taps = 0;
    g_heard.clear();
    std::lock_guard<std::mutex> lock(g_mx);
    g_in.clear();
}

void OnPeerLeave(uint8_t id) {
    g_heard.erase(id);
    std::lock_guard<std::mutex> lock(g_mx);
    g_in.erase(id);
}

}  // namespace coop::voice
