#include "features/pickups/Pickups.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/net/Session.h"

namespace coop::pickups {

void* (*runningScript)() = nullptr;
bool (*hostStoryRuns)() = nullptr;
bool (*missionSending)() = nullptr;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

// CPickups::aPickUps[620] of 0x24 bytes here (the PC's 0x20 with an 8-byte object pointer at +4, the rest 4 further on,
// read off CPickups::GenerateNewOne and CPickup::Remove): +0 revenue, +4 object, +0xC ammo or money, +0x10 regeneration
// time, +0x14 int16 x y z (eighths of a metre), +0x1A money per day, +0x1C model, +0x1E reference index, +0x20 type,
// +0x21 flags (1 disabled)
constexpr int kNumPickups = 620, kSize = 0x24;
constexpr int kAmmo = 0x0C, kRegen = 0x10, kPos = 0x14, kPerDay = 0x1A, kModel = 0x1C, kRef = 0x1E, kType = 0x20, kFlags = 0x21;
enum : uint8_t {
    PU_ON_STREET = 2, PU_ONCE = 3, PU_ONCE_TIMEOUT = 4, PU_ONCE_TIMEOUT_SLOW = 5, PU_MONEY = 8, PU_ON_STREET_SLOW = 15,
    PU_ASSET_REVENUE = 16, PU_MONEY_DOESNTDISAPPEAR = 19, PU_SNAPSHOT = 20, PU_ONCE_FOR_MISSION = 22,
};
enum : uint8_t { EV_TAKEN = 1, EV_TAKINGS = 2, EV_PHOTOGRAPHED = 3, EV_TAG = 4, EV_STATE = 5, EV_TAG_AREA = 6, EV_GONE = 7 };
constexpr int kModelInfo = 1239, kModelSave = 1277;  // info icon, save disk
// CTagManager::ms_tagDesc: 150 of 16 bytes here, {CEntity*, u8 alpha at +8}; sprayed above 228 (CTagManager::SetAlpha)
constexpr int kTagSize = 16, kMaxTags = 150;
constexpr uint8_t kSprayed = 228;
constexpr int kPedFlags1 = 0x585, kPedVehicle = 0x708;  // CPed: bInVehicle 1, m_pVehicle

uint8_t* g_pickups = nullptr;           // CPickups::aPickUps
uint8_t* g_tags = nullptr;              // CTagManager::ms_tagDesc
const int32_t* g_numTags = nullptr;     // CTagManager::ms_numTags
const uint32_t* g_timeMs = nullptr;     // CTimer::m_snTimeInMilliseconds
const int8_t* g_focus = nullptr;        // CWorld::PlayerInFocus: a copy of another player is being processed
const int16_t* g_miBribe = nullptr;     // MI_PICKUP_BRIBE
const int16_t* g_miHorseshoe = nullptr;  // MI_HORSESHOE
const int16_t* g_miOyster = nullptr;     // MI_OYSTER
void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
void (*Remove)(void*) = nullptr;            // CPickup::Remove
void (*GetRidOfObjects)(void*) = nullptr;   // CPickup::GetRidOfObjects
void (*AddToCollected)(int) = nullptr;      // CPickups::AddToCollectedPickupsArray: HAS_PICKUP_BEEN_COLLECTED
int (*WeaponForModel)(int) = nullptr;       // CPickups::WeaponForModel
void (*AtomicAlpha)(void*, uint8_t) = nullptr;  // CTagManager::SetAlpha(RpAtomic*): quietly
void (*UpdateNumTagged)() = nullptr;

bool g_applying = false;          // this module makes or takes a pickup itself
std::vector<int> g_announced;     // handles of pickups announced from here (for a restarted game)
std::vector<CVector> g_partnerTags;  // a partner's tags of the host's mission, kept through its wipes
struct Give {
    int weapon, model, ammo;
};
std::vector<Give> g_give;  // a one-off weapon of the host's mission: given once its model is in memory

uint8_t* Pickup(int i) { return g_pickups + (size_t)i * kSize; }
uint8_t& Type(uint8_t* p) { return p[kType]; }
int16_t Model(const uint8_t* p) { return Field<int16_t>(p, kModel); }
const int16_t* Pos(const uint8_t* p) { return (const int16_t*)(p + kPos); }
CVector EntityPos(void* e) {
    uint8_t* m = Field<uint8_t*>(e, 0x18);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 0x08);
}
float Dist(const CVector& a, const CVector& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }

bool Shared(uint8_t type, int model) {
    if ((g_miHorseshoe && model == *g_miHorseshoe) || (g_miOyster && model == *g_miOyster)) return false;  // our world's
    switch (type) {
    case PU_ON_STREET: case PU_ONCE: case PU_ONCE_TIMEOUT: case PU_ONCE_TIMEOUT_SLOW: case PU_MONEY:
    case PU_ON_STREET_SLOW: case PU_MONEY_DOESNTDISAPPEAR: case PU_ONCE_FOR_MISSION:
        return model != kModelInfo && model != kModelSave;
    }
    return false;
}

// A horseshoe and an oyster are the world's: a partner's find counts in the host's world (the PC's partner plays in it),
// a host's or another partner's is nothing to a phone partner's own world (its own save's)
bool CollectibleModel(int model) { return (g_miHorseshoe && model == *g_miHorseshoe) || (g_miOyster && model == *g_miOyster); }

// the pickup here matching one of the other game (the same model, within 1.5 m), or -1
int Find(int model, const int16_t* pos) {
    int best = -1, bestDist = 13;
    for (int i = 0; i < kNumPickups; ++i) {
        uint8_t* p = Pickup(i);
        if (!Type(p) || Model(p) != model) continue;
        const int16_t* q = Pos(p);
        int d = std::max({std::abs(q[0] - pos[0]), std::abs(q[1] - pos[1]), std::abs(q[2] - pos[2])});
        if (d < bestDist) best = i, bestDist = d;
    }
    return best;
}

void SendEvent(uint8_t what, const uint8_t* p, uint8_t type) {
    Writer w(proto::G_PICKUP_EVENT);
    w.U8(what);
    w.U16((uint16_t)Model(p));
    for (int k = 0; k < 3; ++k) w.I16(Pos(p)[k]);
    w.U8(type);
    net::Net().Send(proto::CH_RELIABLE, w);
}

// ---------------------------------------------------------------- our player takes a pickup
bool (*o_update)(void*, void*, void*, int) = nullptr;
bool HookUpdate(void* pickup, void* player, void* vehicle, int id) {
    auto* p = (uint8_t*)pickup;
    uint8_t type = Type(p);
    uint8_t before[kSize];
    memcpy(before, p, sizeof before);  // Remove() clears the type and the object
    float takings = Field<float>(p, 0);  // an asset's revenue
    bool taken = o_update(pickup, player, vehicle, id);
    bool ours = !g_applying && net::Net().Online() && player == FindPlayerPed(0);
    // the world's things go to the host's world from a partner only: a phone host's PC partner keeps its own world
    bool partner = ours && !net::Net().IsHost();
    if (taken && ours && (Shared(type, Model(before)) || (partner && CollectibleModel(Model(before))))) {
        SendEvent(EV_TAKEN, before, type);
    } else if (!taken && partner && type == PU_ASSET_REVENUE && takings >= 10.0f && Field<float>(p, 0) == 0.0f) {
        SendEvent(EV_TAKINGS, p, type);  // a property's takings collected: the host's world's pickup is empty too (the PC's)
    }
    return taken;
}

// a snapshot a partner photographed (CPickups::PictureTaken removes it with no record): the host's world loses it too
void (*o_pictureTaken)() = nullptr;
void H_pictureTaken() {
    std::vector<std::pair<int, std::vector<uint8_t>>> snapshots;
    for (int i = 0; net::Net().Online() && !net::Net().IsHost() && i < kNumPickups; ++i)
        if (Type(Pickup(i)) == PU_SNAPSHOT) snapshots.emplace_back(i, std::vector<uint8_t>(Pickup(i), Pickup(i) + kSize));
    o_pictureTaken();
    for (auto& [i, bytes] : snapshots)
        if (Type(Pickup(i)) != PU_SNAPSHOT) SendEvent(EV_PHOTOGRAPHED, bytes.data(), PU_SNAPSHOT);
}

// ---------------------------------------------------------------- pickups that appear in this game only
bool Announced(int type, int model) {
    void* me = FindPlayerPed(0);
    if (g_applying || !net::Net().Online() || !me || (g_focus && *g_focus != 0) || !Shared((uint8_t)type, model)) return false;
    if (void* script = runningScript ? runningScript() : nullptr) {  // a script: our story mission or our courier as the host
        bool courier = !strncasecmp((const char*)script + 0x10, "bcesar2", 8) || !strncasecmp((const char*)script + 0x10, "bcesar3", 8);
        return net::Net().IsHost() && ((Field<uint8_t>(script, 0x12C) && missionSending && missionSending()) || courier);  // m_bIsMission
    }
    return true;  // the engine: loot, a dropped jetpack, a gang war's reward
}

void SendCreate(const uint8_t* p) {
    Writer w(proto::G_PICKUP_CREATE);
    w.U16((uint16_t)Model(p));
    for (int k = 0; k < 3; ++k) w.I16(Pos(p)[k]);
    w.U8(p[kType]);
    w.U32(Field<uint32_t>(p, kAmmo));
    w.U16(Field<uint16_t>(p, kPerDay));
    w.U8(p[kFlags] & 2);  // empty
    net::Net().Send(proto::CH_RELIABLE, w);
}

int (*o_generate)(CVector, uint32_t, uint8_t, uint32_t, uint32_t, bool, char*) = nullptr;
int HookGenerate(CVector pos, uint32_t model, uint8_t type, uint32_t ammo, uint32_t perDay, bool empty, char* message) {
    int handle = o_generate(pos, model, type, ammo, perDay, empty, message);
    if (handle >= 0 && (handle & 0xFFFF) < kNumPickups && Announced(type, (int)model)) {
        SendCreate(Pickup(handle & 0xFFFF));
        g_announced.push_back(handle);
    }
    return handle;
}

// ---------------------------------------------------------------- tags
int TagIndex(void* e) {
    int n = std::min(*g_numTags, kMaxTags);
    for (int i = 0; i < n; ++i)
        if (Field<void*>(g_tags, i * kTagSize) == e) return i;
    return -1;
}
uint8_t& TagAlpha(int i) { return g_tags[i * kTagSize + 8]; }

// a tag painted with no message and no count of its own: the others' spray and the kept ones
void Paint(int i) {
    void* tag = Field<void*>(g_tags, i * kTagSize);
    if (void* atomic = tag ? Field<void*>(tag, 0x20) : nullptr; atomic && AtomicAlpha) AtomicAlpha(atomic, 255);  // m_pRwObject
    TagAlpha(i) = 255;
}

void KeepPartnerTags() {
    int kept = 0;
    for (int i = 0, n = std::min(*g_numTags, kMaxTags); i < n; ++i) {
        void* tag = Field<void*>(g_tags, i * kTagSize);
        if (!tag || TagAlpha(i) > kSprayed) continue;
        for (const CVector& v : g_partnerTags)
            if (Dist(EntityPos(tag), v) < 1.0f) {
                Paint(i);
                ++kept;
                break;
            }
    }
    if (!kept) return;
    if (UpdateNumTagged) UpdateNumTagged();
    LOGI("The mission's wipe left %d tag(s) a partner had sprayed", kept);
}

// a tag our player sprayed (CWorld::SprayPaintWorld's CTagManager::SetAlpha)
void (*o_setAlpha)(void*, uint8_t) = nullptr;
void HookSetAlpha(void* tag, uint8_t alpha) {
    int i = tag ? TagIndex(tag) : -1;
    uint8_t was = i >= 0 ? TagAlpha(i) : 0;
    o_setAlpha(tag, alpha);
    auto& s = net::Net();
    if (!s.Online() || g_applying || !tag || was > kSprayed || alpha <= kSprayed) return;
    CVector pos = EntityPos(tag);
    if (!s.IsHost() && hostStoryRuns && hostStoryRuns()) g_partnerTags.push_back(pos);
    Writer w(proto::G_PICKUP_EVENT);
    w.U8(EV_TAG);
    w.Vec({pos.x, pos.y, pos.z});
    s.Send(proto::CH_RELIABLE, w);
}

// our story mission as the host wipes or paints the tags of an area (SET_TAG_STATUS_IN_AREA): the partners' too
void (*o_alphaInArea)(const float*, uint8_t) = nullptr;
void HookAlphaInArea(const float* rect, uint8_t alpha) {
    o_alphaInArea(rect, alpha);
    auto& s = net::Net();
    void* script = runningScript ? runningScript() : nullptr;
    if (!s.Online() || !s.IsHost() || !script || !Field<uint8_t>(script, 0x12C)) return;
    if (!alpha && !g_partnerTags.empty()) KeepPartnerTags();
    if (!missionSending || !missionSending()) return;
    Writer w(proto::G_PICKUP_EVENT);
    w.U8(EV_TAG_AREA);
    for (int k = 0; k < 4; ++k) w.F32(rect[k]);
    w.U8(alpha);
    s.Send(proto::CH_RELIABLE, w);
    LOGI("The mission sets the tags in %.0f,%.0f .. %.0f,%.0f to %u: sent", rect[0], rect[1], rect[2], rect[3], alpha);
}

// ---------------------------------------------------------------- the other game's
void Take(int i) {
    uint8_t* p = Pickup(i);
    uint8_t type = Type(p);
    if (type == PU_ON_STREET || type == PU_ON_STREET_SLOW) {  // as if taken here: back after the same time (CPickup::Update)
        if (p[kFlags] & 1) return;
        uint32_t wait = type == PU_ON_STREET ? 30000 : g_miBribe && Model(p) == *g_miBribe ? 300000 : 360000;
        Field<uint32_t>(p, kRegen) = *g_timeMs + wait;
        GetRidOfObjects(p);
        p[kFlags] |= 1;
        return;
    }
    Remove(p);
    AddToCollected(i);
}

void TakenThere(uint8_t from, Reader& r) {
    int model = r.U16();
    int16_t pos[3];
    for (auto& c : pos) c = r.I16();
    r.U8();  // its type there
    void* me = FindPlayerPed(0);
    if (!r.Ok() || !me) return;
    int i = Find(model, pos);
    if (i < 0) return;
    uint8_t* p = Pickup(i);
    uint8_t kind = Type(p);
    bool collectible = net::Net().IsHost() && CollectibleModel(model);  // the shared world's (see CollectibleModel)
    if (!Shared(kind, model) && !collectible) return;
    if (collectible) {
        // the other player's find counts here as CPickups::PickedUpHorseShoe and PickedUpOyster count it (the luck share
        // of all of them for a horseshoe); the money and the message were the finder's (the PC's Take)
        static auto increment = game::Fn<void (*)(uint16_t, float)>("_ZN6CStats13IncrementStatEtf");
        static auto stat = game::Fn<float (*)(uint16_t)>("_ZN6CStats12GetStatValueEt");
        if (increment && stat && g_miHorseshoe && model == *g_miHorseshoe) {
            increment(241, 1.0f);                                    // horseshoes collected
            increment(233, 1000.0f / std::max(stat(242), 1.0f));  // luck: a share of all of them
        } else if (increment) {
            increment(243, 1.0f);  // oysters collected
        }
    }
    int ammo = Field<int32_t>(p, kAmmo);
    bool bribe = g_miBribe && Model(p) == *g_miBribe && !(p[kFlags] & 1);  // still here
    g_applying = true;
    Take(i);
    g_applying = false;
    // A police bribe the other player drove over in the car we ride in lowers our stars too (the PC's #149): its copy of
    // the car reaches the pickup a moment after that game took it, which removed ours first
    if (bribe && (Field<uint8_t>(me, kPedFlags1) & 1)) {
        int h = players::HandleOf(from);
        void* copy = h >= 0 ? GetPed(h) : nullptr;
        if (copy && (Field<uint8_t>(copy, kPedFlags1) & 1) && Field<void*>(copy, kPedVehicle) == Field<void*>(me, kPedVehicle)) {
            int level = 0;
            Cmd(0x01C0).I(0).Out(&level).Run();  // STORE_WANTED_LEVEL
            if (level > 0) Cmd(0x010D).I(0).I(level - 1).Run();  // ALTER_WANTED_LEVEL, as CPickups::GivePlayerGoodiesWithPickUpMI
            LOGI("Police bribe taken by player %d in the car we ride in: our stars %d -> %d", from, level, level - 1);
        }
    }
    // A one-off weapon of the host's mission goes to every player: the plane of "Stowaway" has one parachute, "Burning
    // Desire" one extinguisher, "Snail Trail" one rifle, and those missions ask whether the host has it (the PC's 04.11)
    int weapon = kind == PU_ONCE ? WeaponForModel(model) : 0;
    if (weapon > 0 && weapon <= 46 && hostStoryRuns && hostStoryRuns()) g_give.push_back({weapon, model, ammo > 0 ? ammo : 100});
    LOGI("Pickup %d (model %d) taken by player %d", i, model, from);
}

void HandleEvent(uint8_t from, Reader& r) {
    auto& s = net::Net();
    uint8_t what = r.U8();
    if (!r.Ok() || from == s.MyId() || !FindPlayerPed(0)) return;
    if (what == EV_TAKEN) return TakenThere(from, r);
    if (what == EV_GONE) {  // the host's courier (Big Smoke's Cash) took its package's pickup away: ours goes too
        int model = r.U16();
        int16_t pos[3];
        for (auto& c : pos) c = r.I16();
        if (!r.Ok() || from != s.HostId() || s.IsHost()) return;
        for (int i = 0; i < kNumPickups; ++i) {
            uint8_t* p = Pickup(i);
            const int16_t* q = Pos(p);
            if (!Type(p) || Model(p) != model || std::max({std::abs(q[0] - pos[0]), std::abs(q[1] - pos[1]), std::abs(q[2] - pos[2])}) >= 13)
                continue;
            g_applying = true;
            Remove(p);
            g_applying = false;
            LOGI("The host's courier took its pickup %d away: here too", model);
        }
        return;
    }
    if (what == EV_TAG) {
        Vec3 v = r.Vec();
        if (!r.Ok()) return;
        CVector at{v.x, v.y, v.z};
        for (int i = 0, n = std::min(*g_numTags, kMaxTags); i < n; ++i) {
            void* tag = Field<void*>(g_tags, i * kTagSize);
            if (!tag || Dist(EntityPos(tag), at) > 1.0f) continue;
            if (s.IsHost() && hostStoryRuns && hostStoryRuns()) g_partnerTags.push_back(EntityPos(tag));
            if (TagAlpha(i) <= kSprayed) {
                g_applying = true;
                o_setAlpha(tag, 255);  // shows "tags x of 100" as there
                g_applying = false;
                LOGI("Tag %d painted by player %d", i, from);
            }
            return;
        }
        return;
    }
    if (what == EV_TAG_AREA) {
        float rect[4];
        for (float& f : rect) f = r.F32();
        uint8_t alpha = r.U8();
        if (!r.Ok() || from != s.HostId() || s.IsHost() || !o_alphaInArea) return;
        for (float f : rect)
            if (!std::isfinite(f)) return;
        o_alphaInArea(rect, alpha);
        LOGI("The host's mission set the tags in %.0f,%.0f .. %.0f,%.0f to %u: here too", rect[0], rect[1], rect[2], rect[3], alpha);
        if (!alpha) KeepPartnerTags();
    }
    // a partner's snapshot photographed, a property's takings collected: the host's world is the shared one (a partner's
    // own world keeps its own; EV_STATE, the host's world's state for its partners, is not sent by a phone host: a PC
    // partner of a phone host keeps its own world)
    if (what == EV_TAKINGS || what == EV_PHOTOGRAPHED) {
        int model = r.U16();
        int16_t pos[3];
        for (auto& c : pos) c = r.I16();
        uint8_t type = r.U8();
        if (!r.Ok() || !s.IsHost()) return;
        int i = Find(model, pos);
        if (i < 0 || (Type(Pickup(i)) == PU_SNAPSHOT) != (type == PU_SNAPSHOT)) return;
        uint8_t* p = Pickup(i);
        g_applying = true;
        if (what == EV_TAKINGS) {
            Field<float>(p, 0) = 0.0f;
        } else {
            static auto increment = game::Fn<void (*)(uint16_t, float)>("_ZN6CStats13IncrementStatEtf");
            Remove(p);
            if (increment) increment(231, 1.0f);  // snapshots taken
        }
        g_applying = false;
        LOGI("Pickup %d (model %d): %s by player %d", i, model, what == EV_TAKINGS ? "takings collected" : "photographed", from);
    }
}

void HandleCreate(uint8_t from, Reader& r) {
    int model = r.U16();
    int16_t pos[3];
    for (auto& c : pos) c = r.I16();
    uint8_t type = r.U8();
    uint32_t ammo = r.U32();
    uint16_t perDay = r.U16();
    bool empty = r.U8() != 0;
    // a model this game lacks (another's mod), or one no pickup can be (a car, a person), crashes CPickup::GiveUsAPickUpObject
    int kind = game::ModelType(model);
    if (!r.Ok() || from == net::Net().MyId() || !FindPlayerPed(0) || !Shared(type, model) || kind == 0 || kind == 6 || kind == 7 ||
        Find(model, pos) >= 0)
        return;
    game::ModelReady(model);  // asked for: the pickup's object comes once it is in memory
    g_applying = true;
    o_generate(CVector{pos[0] / 8.0f, pos[1] / 8.0f, pos[2] / 8.0f}, (uint32_t)model, type, std::min<uint32_t>(ammo, 100000), perDay,
               empty, nullptr);
    g_applying = false;
    LOGI("Pickup (model %d, type %d) from player %d", model, type, from);
}

}  // namespace

// Kept as if taken for now: disabled, back by itself `ms` after the last word (CPickup::Update: a disabled one is not
// taken, and returns past its time once our player is 10 m away). Nothing of it is lost, in a save neither.
void KeepTaken(int handle, uint32_t ms) {
    int i = handle & 0xFFFF;
    uint8_t* p = g_pickups && g_timeMs && handle > 0 && i < kNumPickups ? Pickup(i) : nullptr;
    if (!p || !Type(p) || Field<uint16_t>(p, kRef) != (uint16_t)(handle >> 16)) return;
    Field<uint32_t>(p, kRegen) = *g_timeMs + ms;
    if (p[kFlags] & 1) return;
    if (GetRidOfObjects) GetRidOfObjects(p);
    p[kFlags] |= 1;
}

void Install() {
    using game::Fn;
    g_pickups = (uint8_t*)game::Addr("_ZN8CPickups8aPickUpsE");
    g_tags = (uint8_t*)game::Addr("_ZN11CTagManager10ms_tagDescE");
    g_numTags = (const int32_t*)game::Addr("_ZN11CTagManager10ms_numTagsE");
    g_timeMs = (const uint32_t*)game::Addr("_ZN6CTimer22m_snTimeInMillisecondsE");
    g_focus = (const int8_t*)game::Addr("_ZN6CWorld13PlayerInFocusE");
    g_miBribe = (const int16_t*)game::Addr("MI_PICKUP_BRIBE");
    g_miHorseshoe = (const int16_t*)game::Addr("MI_HORSESHOE");
    g_miOyster = (const int16_t*)game::Addr("MI_OYSTER");
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetPedRef = Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    Remove = Fn<void (*)(void*)>("_ZN7CPickup6RemoveEv");
    GetRidOfObjects = Fn<void (*)(void*)>("_ZN7CPickup15GetRidOfObjectsEv");
    AddToCollected = Fn<void (*)(int)>("_ZN8CPickups26AddToCollectedPickupsArrayEi");
    WeaponForModel = Fn<int (*)(int)>("_ZN8CPickups14WeaponForModelEi");
    AtomicAlpha = Fn<void (*)(void*, uint8_t)>("_ZN11CTagManager8SetAlphaEP8RpAtomich");
    UpdateNumTagged = Fn<void (*)()>("_ZN11CTagManager15UpdateNumTaggedEv");
    if (!g_pickups || !g_tags || !g_numTags || !g_timeMs || !FindPlayerPed || !GetPed || !GetPedRef || !Remove || !GetRidOfObjects ||
        !AddToCollected || !WeaponForModel) {
        LOGE("pickups: a part of the game is missing, pickups stay each game's own");
        FindPlayerPed = nullptr;
        return;
    }
    bool ok = game::Hook("_ZN7CPickup6UpdateEP10CPlayerPedP8CVehiclei", (void*)HookUpdate, (void**)&o_update) &&
              game::Hook("_ZN8CPickups14GenerateNewOneE7CVectorjhjjbPc", (void*)HookGenerate, (void**)&o_generate);
    if (!ok) {
        LOGE("pickups: the game's pickups are not seen, they stay each game's own");
        FindPlayerPed = nullptr;
        return;
    }
    if (!game::Hook("_ZN11CTagManager8SetAlphaEP7CEntityh", (void*)HookSetAlpha, (void**)&o_setAlpha))
        o_setAlpha = Fn<void (*)(void*, uint8_t)>("_ZN11CTagManager8SetAlphaEP7CEntityh");
    game::Hook("_ZN11CTagManager14SetAlphaInAreaER5CRecth", (void*)HookAlphaInArea, (void**)&o_alphaInArea);
    game::Hook("_ZN8CPickups12PictureTakenEv", (void*)H_pictureTaken, (void**)&o_pictureTaken);
    net::Net().SetHandler(proto::G_PICKUP_EVENT, HandleEvent);
    net::Net().SetHandler(proto::G_PICKUP_CREATE, HandleCreate);
}

// A pickup's object that is none of the object pool's (CPickup::GiveUsAPickUpObject makes it there) is let go before the
// game takes it for one: CPickups::Update fell on 0x100000000 there (19.12, pickup 351, a game alone, once; what wrote
// it is not known, the line names the pickup).
static void DropBadObjects() {
    static auto** pool = (uint8_t**)game::Addr("_ZN6CPools14ms_pObjectPoolE");
    if (!g_pickups || !pool || !*pool) return;
    constexpr uintptr_t kObject = 0x220;  // CObject
    uintptr_t from = Field<uintptr_t>(*pool, 0), to = from + (uintptr_t)Field<int32_t>(*pool, 0x10) * kObject;
    for (int i = 0; i < kNumPickups; ++i) {
        uint8_t* p = Pickup(i);
        uintptr_t o = Field<uintptr_t>(p, 4);
        if (!o || (o >= from && o < to)) continue;
        Field<uintptr_t>(p, 4) = 0;
        static int told = 0;
        if (told++ < 20)
            LOGW("Pickup %d (type %d, model %d, ammo %d) had 0x%llX for its object: let go", i, p[kType], Field<int16_t>(p, kModel),
                 Field<int32_t>(p, kAmmo), (unsigned long long)o);
    }
}

void Update() {
    DropBadObjects();
    if (!FindPlayerPed || !net::Net().Online()) return;
    if (!g_partnerTags.empty() && !(hostStoryRuns && hostStoryRuns())) g_partnerTags.clear();  // a retry wipes them all again
    void* me = FindPlayerPed(0);
    for (auto it = g_give.begin(); me && it != g_give.end();) {
        if (!game::ModelReady(it->model)) {
            ++it;
            continue;
        }
        Cmd(0x01B2).I(GetPedRef(me)).I(it->weapon).I(it->ammo).Run();  // GIVE_WEAPON_TO_CHAR
        game::ModelNotNeeded(it->model);
        LOGI("The host's mission's one-off weapon %d: ours too", it->weapon);
        it = g_give.erase(it);
    }
}

void OnPeerResync(uint8_t) {
    if (!FindPlayerPed) return;
    std::vector<int> alive;
    for (int h : g_announced) {
        int i = h & 0xFFFF;
        if (i >= kNumPickups || Field<uint16_t>(Pickup(i), kRef) != (uint16_t)(h >> 16) || !Type(Pickup(i))) continue;
        SendCreate(Pickup(i));
        alive.push_back(h);
    }
    g_announced = std::move(alive);
}

// The world goes: its pickups with it (the PC's OnGameStarted)
void OnWorldGone() { g_announced.clear(); }

void Clear() {
    g_announced.clear();
    g_partnerTags.clear();
    g_give.clear();
}

}  // namespace coop::pickups
