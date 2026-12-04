#include "features/mission-speech/MissionSpeech.h"

#include <algorithm>
#include <cmath>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/net/Session.h"

namespace coop::missionspeech {

void (*onHostLine)(int sample) = nullptr;

namespace {

using game::CVector;
using game::Field;

enum : uint8_t { OP_LOAD = 1, OP_ATTACH = 2, OP_POSITION = 3, OP_PLAY = 4, OP_CLEAR = 5 };
enum : uint8_t { TO_NOBODY = 0, TO_HOST = 1, TO_PARTNER = 2, TO_PED = 3, TO_VEHICLE = 4 };
constexpr int kSlots = 4;
constexpr uint64_t kLoadWaitMs = 5000;  // a line still loading this long after its play is dropped

void* g_engine = nullptr;  // AudioEngine
void (*Preload)(void*, uint8_t, int) = nullptr;
int8_t (*LoadingStatus)(void*, uint8_t) = nullptr;
void (*Play)(void*, uint8_t) = nullptr;
bool (*Finished)(void*, uint8_t) = nullptr;
void (*ClearSlot)(void*, uint8_t) = nullptr;
void (*Position)(void*, uint8_t, CVector&) = nullptr;
void (*AttachPed)(void*, uint8_t, void*) = nullptr;
void (*AttachPhysical)(void*, uint8_t, void*) = nullptr;
void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;

struct Slot {
    bool loaded = false, heard = false, playing = false;
    uint64_t playMs = 0;
} g_slots[kSlots];

CVector PosOf(void* e) {
    auto* m = Field<uint8_t*>(e, 0x18);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 0x08);
}

bool NearHost() {
    void* me = FindPlayerPed(-1);
    int h = players::HandleOf(net::Net().HostId());
    void* host = h >= 0 ? GetPed(h) : nullptr;
    if (!me || !host) return false;
    CVector a = PosOf(me), b = PosOf(host);
    return std::hypot(a.x - b.x, a.y - b.y) < 60.0f;
}

void* Speaker(uint8_t to, uint16_t id, bool& isPed) {
    isPed = true;
    switch (to) {
    case TO_HOST: {
        int h = players::HandleOf(net::Net().HostId());
        return h >= 0 ? GetPed(h) : nullptr;
    }
    case TO_PARTNER: return FindPlayerPed(-1);
    case TO_PED: {
        int h = peds::HandleOf(id);
        return h >= 0 ? GetPed(h) : nullptr;
    }
    case TO_VEHICLE:
        isPed = false;
        return vehicles::VehicleOf(id);
    default: return nullptr;
    }
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8(), slot = r.U8();
    if (!r.Ok() || from != net::Net().HostId() || net::Net().IsHost() || slot >= kSlots || !g_engine || !FindPlayerPed(-1)) return;
    Slot& s = g_slots[slot];
    switch (op) {
    case OP_LOAD: {
        int32_t sample = r.I32();
        if (!r.Ok() || sample < 0 || sample > 0xFFFF) return;
        // its last line still plays here (it started here later): a slot that plays keeps its line, the next play said it again
        if (s.loaded && !Finished(g_engine, slot)) ClearSlot(g_engine, slot);
        if (onHostLine) onHostLine(sample);
        Preload(g_engine, slot, sample);
        s = Slot{};
        s.loaded = true;
        LOGD("Mission speech: slot %d loads %d", slot, sample);
        break;
    }
    case OP_ATTACH: {
        uint8_t to = r.U8();
        uint16_t id = r.U16();
        if (!r.Ok() || !s.loaded) return;
        bool isPed = true;
        if (void* e = Speaker(to, id, isPed)) {
            if (isPed) AttachPed(g_engine, slot, e);
            else AttachPhysical(g_engine, slot, e);
            s.heard = true;
        }
        break;
    }
    case OP_POSITION: {
        Vec3 p = r.Vec();
        if (!r.Ok() || !s.loaded) return;
        CVector at{p.x, p.y, p.z};
        Position(g_engine, slot, at);
        s.heard = true;
        break;
    }
    case OP_PLAY:
        if (!s.loaded || (!s.heard && !NearHost())) return;  // nobody here says it: far from the host it is not heard
        s.playing = true;
        s.playMs = NowMs();
        break;
    case OP_CLEAR:
        if (s.loaded) ClearSlot(g_engine, slot);
        s = Slot{};
        break;
    default: break;
    }
}

// The host's scene's people as the PC's partner moves them (G_MISSION_LOOK_AT, G_MISSION_FACE): a head turned to another
// (TASK_LOOK_AT_CHAR: CJ looks at Ryder as Ryder talks) and a face talking with the mission's line (START_CHAR_FACIAL_
// TALK, STOP_CHAR_FACIAL_TALK). A person by its kind: 2 a person of the host's by its net id, 3 a player (ours too).
// Our own player's head and face are ours.
int (*GetPedRef)(void*) = nullptr;
int PersonHandle(uint8_t kind, uint16_t id) {
    if (kind == 2) return peds::HandleOf(id);
    if (kind == 3 && id == net::Net().MyId()) return FindPlayerPed && GetPedRef && FindPlayerPed(-1) ? GetPedRef(FindPlayerPed(-1)) : -1;
    return kind == 3 && id < 256 ? players::HandleOf((uint8_t)id) : -1;
}
int OurHandle() { return FindPlayerPed && GetPedRef && FindPlayerPed(-1) ? GetPedRef(FindPlayerPed(-1)) : -2; }

void HandleLookAt(uint8_t from, Reader& r) {
    uint8_t kind = r.U8();
    uint16_t id = r.U16();
    uint8_t tkind = r.U8();
    uint16_t tid = r.U16();
    int32_t ms = r.I32();
    if (!r.Ok() || from != net::Net().HostId() || net::Net().IsHost() || !FindPlayerPed || !FindPlayerPed(-1)) return;
    int who = PersonHandle(kind, id), whom = PersonHandle(tkind, tid);
    if (who < 0 || whom < 0 || who == whom || who == OurHandle()) return;
    game::Cmd(0x05BF).I(who).I(whom).I(std::clamp(ms, -1, 60000)).Run();  // TASK_LOOK_AT_CHAR
}

void HandleFace(uint8_t from, Reader& r) {
    uint8_t kind = r.U8();
    uint16_t id = r.U16();
    int32_t ms = r.I32();
    if (!r.Ok() || from != net::Net().HostId() || net::Net().IsHost() || !FindPlayerPed || !FindPlayerPed(-1)) return;
    int handle = PersonHandle(kind, id);
    if (handle < 0 || handle == OurHandle()) return;
    if (ms > 0) game::Cmd(0x0967).I(handle).I(std::min(ms, 60000)).Run();  // START_CHAR_FACIAL_TALK
    else game::Cmd(0x0968).I(handle).Run();                                // STOP_CHAR_FACIAL_TALK
}

}  // namespace

void Install() {
    using game::Fn;
    GetPedRef = Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    net::Net().SetHandler(proto::G_MISSION_LOOK_AT, HandleLookAt);
    net::Net().SetHandler(proto::G_MISSION_FACE, HandleFace);
    g_engine = (void*)game::Addr("AudioEngine");
    Preload = Fn<decltype(Preload)>("_ZN12CAudioEngine19PreloadMissionAudioEhi");
    LoadingStatus = Fn<decltype(LoadingStatus)>("_ZN12CAudioEngine28GetMissionAudioLoadingStatusEh");
    Play = Fn<decltype(Play)>("_ZN12CAudioEngine22PlayLoadedMissionAudioEh");
    Finished = Fn<decltype(Finished)>("_ZN12CAudioEngine28IsMissionAudioSampleFinishedEh");
    ClearSlot = Fn<decltype(ClearSlot)>("_ZN12CAudioEngine17ClearMissionAudioEh");
    Position = Fn<decltype(Position)>("_ZN12CAudioEngine23SetMissionAudioPositionEhR7CVector");
    AttachPed = Fn<decltype(AttachPed)>("_ZN12CAudioEngine23AttachMissionAudioToPedEhP4CPed");
    AttachPhysical = Fn<decltype(AttachPhysical)>("_ZN12CAudioEngine28AttachMissionAudioToPhysicalEhP9CPhysical");
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    if (!g_engine || !Preload || !LoadingStatus || !Play || !Finished || !ClearSlot || !Position || !AttachPed || !AttachPhysical) {
        LOGE("mission speech: a function of the audio engine is missing, the host's lines stay unheard");
        g_engine = nullptr;
        return;
    }
    net::Net().SetHandler(proto::G_MISSION_AUDIO, Handle);
}

void Update() {
    if (!g_engine) return;
    for (int i = 0; i < kSlots; ++i) {
        Slot& s = g_slots[i];
        if (!s.playing) continue;
        if (LoadingStatus(g_engine, (uint8_t)i) == 1) {  // loaded
            Play(g_engine, (uint8_t)i);
            s.playing = false;
        } else if (NowMs() - s.playMs > kLoadWaitMs) {
            s.playing = false;
        }
    }
}

void Clear() {
    for (int i = 0; i < kSlots && g_engine; ++i)
        if (g_slots[i].loaded) ClearSlot(g_engine, (uint8_t)i);
    for (Slot& s : g_slots) s = Slot{};
}

}  // namespace coop::missionspeech
