#include "features/ped-speech/PedSpeech.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Game.h"
#include "shared/net/Session.h"

namespace coop::pedspeech {

namespace {

using game::CVector;
using game::Field;

// This build's layout (CAEPedSpeechAudioEntity::LoadAndPlaySpeech and AddSayEvent, CAEPedlessSpeechAudioEntity::
// AddSayEvent, CPed::Say): the PC's fields 0x2C on (CAEAudioEntity: its entity at 8, its sound to 0x90, five sounds to
// 0xB8): initialised 0xB8, its audio ped type 0xBA, playing 0xC0, front end 0xC3, forced audible 0xC4, sound 0xD0, bank
// 0xD2, slot 0xD4, volume 0xD8, context 0xDC; a slot (s_PedSpeechSlots, six) 0x28 bytes, its status first; CPed's speech
// at 0x340; AudioEngine's pedless speech at 0x2D50, the vehicle it talks from at 0x158 of it
constexpr int kEntity = 0x08, kInitialized = 0xB8, kPlaying = 0xC0, kFrontend = 0xC3, kForced = 0xC4, kSoundId = 0xD0,
              kBankId = 0xD2, kSlot = 0xD4, kVolume = 0xD8, kCtx = 0xDC;
constexpr int kSlotSize = 0x28, kPedSlots = 5, kSpeechOfPed = 0x340, kPedless = 0x2D50, kPedlessAttached = 0x158;
constexpr int kMatrix = 0x18, kPlacement = 0x08, kArea = 0x4B, kTypeStatus = 0x5A, kPedFlags = 0x585, kPedVehicle = 0x708;
constexpr float kHeardWithin = 40.0f;  // AddSayEvent: no farther from the camera
// the phone's own BankLkup.dat (the PC's): 710 banks of 12 bytes; a bank past them reads garbage (the PC's
// CAEMP3BankLoader::LoadSound compares with >), and no bank holds 400 sounds
constexpr int16_t kBanks = 710, kSoundsInBank = 400;
enum : uint8_t { BY_PLAYER = 0, BY_PED = 1, BY_VEHICLE = 2 };
enum : int16_t { SLOT_FREE = 0, SLOT_RESERVED = 4 };
constexpr int AE_SPEECH_PEDLESS = 0x34;

void* (*FindPlayerPed)(int) = nullptr;
void* (*FindPlayerVehicle)(int, bool) = nullptr;
void* (*GetPed)(int) = nullptr;
void (*StopCurrentSpeech)(void*) = nullptr;
void (*SetNextPlayTime)(void*, int16_t) = nullptr;
int16_t (*SayPedless)(void*, int, int16_t, void*, uint32_t, float, uint8_t, uint8_t, uint8_t) = nullptr;
uint8_t* g_slots = nullptr;        // CAEPedSpeechAudioEntity::s_PedSpeechSlots
int16_t* g_nextSlot = nullptr;     // s_NextSpeechSlot
const bool* g_allDisabled = nullptr;  // s_bAllSpeechDisabled
uint8_t* g_camera = nullptr;       // TheCamera
uint8_t* g_engine = nullptr;       // AudioEngine
bool g_injecting = false;          // this module starts a line on a copy

int16_t SlotStatus(int slot) { return Field<int16_t>(g_slots, slot * kSlotSize); }
bool IsPed(void* e) { return e && (Field<uint8_t>(e, kTypeStatus) & 7) == 3; }
bool IsVehicle(void* e) { return e && (Field<uint8_t>(e, kTypeStatus) & 7) == 2; }
CVector Pos(void* e) {
    auto* m = Field<uint8_t*>(e, kMatrix);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, kPlacement);
}
// CPlaceable::GetPosition of the camera: the matrix's, or the simple transform's when it has none
CVector& CameraPos() {
    auto* m = Field<uint8_t*>(g_camera, kMatrix);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(g_camera, kPlacement);
}
float Dist(const CVector& a, const CVector& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }
bool WideScreen() { return g_camera[0x43] != 0; }  // TheCamera.m_WideScreenOn (Render2dStuff)

// the copy here of another game's ped or player
bool IsCopy(void* e) {
    if (!IsPed(e)) return false;
    if (players::CopyOf(e) >= 0) return true;
    uint16_t id = peds::NetIdOf(e);
    return id && !peds::OwnedByUs(id);
}

int16_t (*o_say)(void*, int, int16_t, uint32_t, float, uint8_t, uint8_t, uint8_t) = nullptr;
int16_t HookAddSayEvent(void* s, int event, int16_t ctx, uint32_t delay, float probability, uint8_t overrideSilence,
                        uint8_t forceAudible, uint8_t frontEnd) {
    void* e = Field<void*>(s, kEntity);
    bool online = net::Net().Online();
    if (online && IsCopy(e)) return -1;  // what makes the real one talk happens in its owner's game
    // A line starts only within 40 m of this game's camera: our ped beside the other player but far from ours said
    // nothing to him. It starts as if our camera were his, and G_PED_SPEECH plays it there (here it is too far to hear).
    // shortcut: the camera's position is moved for the call (one thread); a hearer of its own would not need it
    if (online && IsPed(e) && e != FindPlayerPed(-1) && !frontEnd && Dist(Pos(e), CameraPos()) >= kHeardWithin)
        if (uint16_t id = peds::NetIdOf(e); id && peds::OwnedByUs(id)) {
            CVector p = Pos(e), cam;
            if (players::CameraNear(p.x, p.y, p.z, Field<int8_t>(e, kArea), kHeardWithin, cam.x, cam.y, cam.z)) {
                CVector& at = CameraPos();
                CVector ours = at;
                at = cam;
                int16_t r = o_say(s, event, ctx, delay, probability, overrideSilence, forceAudible, frontEnd);
                at = ours;
                return r;
            }
        }
    return o_say(s, event, ctx, delay, probability, overrideSilence, forceAudible, frontEnd);
}

void (*o_play)(void*, uint32_t) = nullptr;
void HookLoadAndPlaySpeech(void* s, uint32_t delay) {
    int16_t slot = Field<int16_t>(s, kSlot);
    // it loads only into a free or reserved slot
    bool starts = slot >= 0 && slot <= kPedSlots && (SlotStatus(slot) == SLOT_FREE || SlotStatus(slot) == SLOT_RESERVED);
    o_play(s, delay);
    if (g_injecting || !starts || !net::Net().Online() || !FindPlayerPed(-1)) return;
    void* e = Field<void*>(s, kEntity);
    void* loud = s == g_engine + kPedless ? Field<void*>(s, kPedlessAttached) : nullptr;
    uint8_t by;
    uint16_t id = 0;
    if (loud) {  // a police helicopter's or boat's loudspeaker: our vehicle's (a copy's lines come from its owner's game)
        id = IsVehicle(loud) ? vehicles::KnownId(loud) : 0;
        if (!id || !vehicles::OwnedByUs(id)) return;
        by = BY_VEHICLE;
    } else if (!IsPed(e)) {
        return;
    } else if (e == FindPlayerPed(-1)) {
        by = BY_PLAYER;
    } else if (id = peds::NetIdOf(e); id && peds::OwnedByUs(id)) {
        by = BY_PED;
    } else {
        return;  // a ped the others have no copy of
    }
    Writer w(proto::G_PED_SPEECH);
    w.U8(by);
    w.U16(id);
    w.I16(Field<int16_t>(s, kCtx));
    w.I16(Field<int16_t>(s, kBankId));
    w.I16(Field<int16_t>(s, kSoundId));
    w.U32(delay);
    w.F32(Field<float>(s, kVolume));
    w.U8(Field<uint8_t>(s, kForced));
    net::Net().Send(proto::CH_RELIABLE, w);
}

// a free slot of the peds' ones, in turn as CanWePlayGlobalSpeechContext takes them, without its pause after a line of
// the same context: the owner's game kept that already
int16_t FreeSlot() {
    for (int i = 0; i < kPedSlots; ++i) {
        int slot = (*g_nextSlot + i) % kPedSlots;
        if (slot < 0 || SlotStatus(slot) != SLOT_FREE) continue;
        *g_nextSlot = (int16_t)((slot + 1) % kPedSlots);
        return (int16_t)slot;
    }
    return -1;
}

void* VehicleOf(void* ped) { return (Field<uint8_t>(ped, kPedFlags) & 1) ? Field<void*>(ped, kPedVehicle) : nullptr; }

// the end of AddSayEvent with the owner's line in place of a random one
bool Say(void* ped, int16_t ctx, int16_t bank, int16_t sound, uint32_t delay, float volume, bool forced) {
    void* s = (uint8_t*)ped + kSpeechOfPed;
    if (!Field<uint8_t>(s, kInitialized) || (g_allDisabled && *g_allDisabled) || WideScreen()) return false;
    if (Dist(Pos(ped), CameraPos()) >= kHeardWithin) return false;
    if (Field<uint8_t>(s, kPlaying)) StopCurrentSpeech(s);  // its owner's moved on
    int16_t slot = FreeSlot();
    if (slot < 0) return false;
    SetNextPlayTime(s, ctx);  // our people pause after it as after a line of their own
    void* v = VehicleOf(ped);
    Field<uint8_t>(s, kForced) = forced;
    Field<uint8_t>(s, kFrontend) = v && v == FindPlayerVehicle(-1, false);  // in our car, as the game does
    Field<float>(s, kVolume) = volume;
    Field<uint8_t>(s, kPlaying) = 1;
    Field<int16_t>(s, kCtx) = ctx;
    Field<int16_t>(s, kSlot) = slot;
    Field<int16_t>(s, kSoundId) = sound;
    Field<int16_t>(s, kBankId) = bank;
    g_injecting = true;
    o_play(s, delay);
    g_injecting = false;
    return true;
}

void Handle(uint8_t from, Reader& r) {
    uint8_t by = r.U8();
    uint16_t id = r.U16();
    int16_t ctx = r.I16(), bank = r.I16(), sound = r.I16();
    uint32_t delay = r.U32();
    float volume = r.F32();
    bool forced = r.U8() != 0;
    if (!r.Ok() || from == net::Net().MyId() || !FindPlayerPed(-1) || !std::isfinite(volume)) return;
    delay = std::min<uint32_t>(delay, 2000);
    if (by == BY_VEHICLE) {  // its copy never runs the police AI that talks: a line of the same context from it here
        void* v = vehicles::VehicleOf(id);
        if (!v || vehicles::OwnedByUs(id) || WideScreen() || !SayPedless) return;
        g_injecting = true;
        SayPedless(g_engine, AE_SPEECH_PEDLESS, ctx, v, delay, 1.0f, 0, forced ? 1 : 0, 0);
        g_injecting = false;
        LOGD("Loudspeaker of player %d's vehicle %04X: context %d", from, id, ctx);
        return;
    }
    if (bank < 0 || sound < 0 || bank >= kBanks || sound >= kSoundsInBank) return;  // what the banks here have not
    void* ped = nullptr;
    if (by == BY_PLAYER) {
        int h = players::HandleOf(from);
        ped = h >= 0 ? GetPed(h) : nullptr;
    } else if (by == BY_PED) {
        int h = peds::HandleOf(id);
        ped = h >= 0 ? GetPed(h) : nullptr;
    }
    if (!ped || !IsCopy(ped)) return;
    bool said = Say(ped, ctx, bank, sound, delay, volume, forced);
    LOGD("Speech of player %d's %s %04X: context %d, bank %d, sound %d%s", from, by == BY_PLAYER ? "player" : "ped", id, ctx,
         bank, sound, said ? "" : " (not heard here)");
}

}  // namespace

void Install() {
    using game::Fn;
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    FindPlayerVehicle = Fn<void* (*)(int, bool)>("_Z17FindPlayerVehicleib");
    GetPed = Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    StopCurrentSpeech = Fn<void (*)(void*)>("_ZN23CAEPedSpeechAudioEntity17StopCurrentSpeechEv");
    SetNextPlayTime = Fn<void (*)(void*, int16_t)>("_ZN23CAEPedSpeechAudioEntity15SetNextPlayTimeEs");
    SayPedless = Fn<decltype(SayPedless)>("_ZN12CAudioEngine10SayPedlessEisP7CEntityjfhhh");
    g_slots = (uint8_t*)game::Addr("_ZN23CAEPedSpeechAudioEntity16s_PedSpeechSlotsE");
    g_nextSlot = (int16_t*)game::Addr("_ZN23CAEPedSpeechAudioEntity16s_NextSpeechSlotE");
    g_allDisabled = (const bool*)game::Addr("_ZN23CAEPedSpeechAudioEntity20s_bAllSpeechDisabledE");
    g_camera = (uint8_t*)game::Addr("TheCamera");
    g_engine = (uint8_t*)game::Addr("AudioEngine");
    if (!FindPlayerPed || !FindPlayerVehicle || !GetPed || !StopCurrentSpeech || !SetNextPlayTime || !g_slots || !g_nextSlot ||
        !g_camera || !g_engine) {
        LOGW("Speech: a function of the game is missing, each game's people keep their own lines");
        return;
    }
    // the lines told first: the copies are silenced only when their owners' lines come
    bool hooked = game::Hook("_ZN23CAEPedSpeechAudioEntity17LoadAndPlaySpeechEj", (void*)HookLoadAndPlaySpeech, (void**)&o_play);
    hooked = hooked && game::Hook("_ZN23CAEPedSpeechAudioEntity11AddSayEventEisjfhhh", (void*)HookAddSayEvent, (void**)&o_say);
    if (!hooked) {
        LOGW("Speech: the game's speech is not followed, each game's people keep their own lines");
        return;
    }
    net::Net().SetHandler(proto::G_PED_SPEECH, Handle);
}

}  // namespace coop::pedspeech
