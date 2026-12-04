#include "features/fire/Fire.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Game.h"
#include "shared/net/Session.h"

namespace coop::fire {

bool (*missionSending)() = nullptr;
void (*onRound)(const float*, const float*) = nullptr;
bool (*windowAim)(game::CVector&) = nullptr;

namespace {

using game::CVector;
using game::Field;

constexpr int WEAPON_FLAMETHROWER = 37, WEAPON_SATCHEL = 39;
constexpr float kFlameReach = 7.0f;  // CWeapon::FireAreaEffect lights the ground 3.5-6 m ahead of who fires

// Layouts of 2.11.311, read off its code (23.11.2026):
// CFire (CFire::Extinguish, CFireManager::StartFire, GetNextFreeFire, CreateFxSysForStrength): 0x38 bytes, the flags 0
// (1 active, 2 a script's), the place 4, what burns 0x10, its creator 0x18, the time 0x20, the strength 0x24, the effect
// 0x30; gFireManager holds 60 of them from its start. A burning person's fire at 0x900, a car's at 0x5F8; the entity's
// type in the low bits of 0x5A (2 a vehicle, 3 a person); CPhysical's flags 0x64, bit 19 fireproof (StartFire's test).
// CProjectileInfo (GetProjectileInfo, RemoveDetonatorProjectiles): 32 of 0x38 bytes, the weapon 0, the thrower 8, the
// fuse 0x18, active 0x1C; ms_apProjectile 32 pointers. CPhysical::m_vecMoveSpeed 0x68.
constexpr int kFires = 60, kFireSize = 0x38, kProjectiles = 32, kProjectileSize = 0x38;
constexpr uint32_t kFireProof = 1u << 19;
enum : uint8_t { FIRE_START = 1, FIRE_STOP = 2, FIRE_OUT = 3 };  // OUT: a copy was put out, to the owner
enum : uint8_t { ON_SPOT = 0, ON_VEHICLE = 1, ON_PED = 2, ON_PLAYER = 3 };

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
void* (*GetVehicle)(int) = nullptr;
uint8_t* g_fires = nullptr;        // gFireManager
uint8_t* g_infos = nullptr;        // gaProjectileInfo
void** g_projectiles = nullptr;    // CProjectileInfo::ms_apProjectile
void* g_audio = nullptr;           // AudioEngine
void (*Extinguish)(void*) = nullptr;
void (*CreateFx)(void*, CVector*, void*) = nullptr;
int (*StartScriptFire)(void*, const CVector&, void*, float, uint8_t, int8_t, int) = nullptr;
bool (*RemoveProjectile)(void*) = nullptr;  // CProjectileInfo::RemoveIfThisIsAProjectile
void (*ReportWeapon)(void*, int, int, void*) = nullptr;

CVector PosOf(void* e) {
    auto* m = Field<uint8_t*>(e, 0x18);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 0x08);
}
void SetPos(void* e, const CVector& p) {
    if (auto* m = Field<uint8_t*>(e, 0x18)) *(CVector*)(m + 0x30) = p;
    Field<CVector>(e, 0x08) = p;
}
float Dist(const CVector& a, const CVector& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }
int TypeOf(void* e) { return Field<uint8_t>(e, 0x5A) & 7; }

uint8_t* FireAt(int i) { return g_fires + (size_t)i * kFireSize; }
bool Active(const uint8_t* f) { return f[0] & 1; }
void* Target(const uint8_t* f) { return Field<void*>(f, 0x10); }

// ---------------------------------------------------------------- the others' fires not on our player
std::set<void*> g_theirs;   // fires another player's copy started, or that spread from such (the slots are reused)
void* g_fireNow = nullptr;  // the fire whose CFire::ProcessFire runs: what it starts is its spread
bool g_lighting = false;    // a copy of another game's fire is being lit here

bool TheirsNow(void* creator) { return (creator && players::CopyOf(creator) >= 0) || (g_fireNow && g_theirs.count(g_fireNow)); }

// a ground fire with no creator by a copy with a flamethrower in its hands
bool ByTheirFlamethrower(const CVector& at) {
    for (auto& [id, peer] : net::Net().Peers()) {
        if (id == net::Net().MyId()) continue;
        int h = players::HandleOf(id);
        void* ped = h >= 0 ? GetPed(h) : nullptr;
        if (!ped) continue;
        int slot = Field<int8_t>(ped, 0x8DC);  // CPed::m_nActiveWeaponSlot
        if (slot < 0 || slot >= 13 || Field<int32_t>(ped, 0x730 + slot * 0x20) != WEAPON_FLAMETHROWER) continue;
        CVector p = PosOf(ped);
        if (std::hypot(p.x - at.x, p.y - at.y) < kFlameReach && std::fabs(p.z - at.z) < 4.0f) return true;
    }
    return false;
}

void Mark(void* f, bool theirs) {
    if (!f) return;
    if (theirs) g_theirs.insert(f);
    else g_theirs.erase(f);
}

// CFireManager::StartFire(target, creator, size, unused, lifetime, generations): a fire lit on a ped, a car, an object
void* (*o_startOn)(void*, void*, void*, float, uint8_t, uint32_t, int8_t) = nullptr;
void* HookStartOn(void* mgr, void* target, void* creator, float size, uint8_t unused, uint32_t lifetime, int8_t gens) {
    if (!net::Net().Online() || g_lighting) return o_startOn(mgr, target, creator, size, unused, lifetime, gens);
    bool theirs = TheirsNow(creator);
    void* me = FindPlayerPed(-1);
    if (theirs && target && target == me && !net::Net().FriendlyFire()) return nullptr;  // see the top of Fire.h
    void* f = o_startOn(mgr, target, creator, size, unused, lifetime, gens);
    Mark(f, theirs);
    return f;
}

// CFireManager::StartFire(position, size, unused, creator, lifetime, generations, strength): a fire on the ground
void* (*o_startAt)(void*, CVector, float, uint8_t, void*, uint32_t, int8_t, uint8_t) = nullptr;
void* HookStartAt(void* mgr, CVector at, float size, uint8_t unused, void* creator, uint32_t lifetime, int8_t gens, uint8_t strength) {
    if (!net::Net().Online() || g_lighting) return o_startAt(mgr, at, size, unused, creator, lifetime, gens, strength);
    bool theirs = TheirsNow(creator) || (!creator && !g_fireNow && ByTheirFlamethrower(at));
    void* f = o_startAt(mgr, at, size, unused, creator, lifetime, gens, strength);
    Mark(f, theirs);
    return f;
}

void (*o_process)(void*) = nullptr;
void HookProcess(void* f) {
    void* was = g_fireNow;
    g_fireNow = f;
    o_process(f);
    g_fireNow = was;
}

// ---------------------------------------------------------------- who is who
// what the other games know this entity as, when it is ours to tell of (our player, our people and cars)
bool Describe(void* e, uint8_t& kind, uint16_t& id) {
    if (!e) return false;
    if (TypeOf(e) == 3) {
        if (e == FindPlayerPed(-1)) return kind = ON_PLAYER, id = net::Net().MyId(), true;
        uint16_t n = peds::NetIdOf(e);
        return n && peds::OwnedByUs(n) && (kind = ON_PED, id = n, true);
    }
    if (TypeOf(e) == 2) {
        uint16_t n = vehicles::NetIdOf(e);
        return n && vehicles::OwnedByUs(n) && (kind = ON_VEHICLE, id = n, true);
    }
    return false;
}

// a target every game knows (another player's copy, a copy of a person or a car of another game too)
bool DescribeAny(void* e, uint8_t& kind, uint16_t& id) {
    if (!e || Describe(e, kind, id)) return e != nullptr;
    if (TypeOf(e) == 3) {
        int who = players::CopyOf(e);
        if (who >= 0) return kind = ON_PLAYER, id = (uint16_t)who, true;
        uint16_t n = peds::NetIdOf(e);
        return n && (kind = ON_PED, id = n, true);
    }
    uint16_t n = TypeOf(e) == 2 ? vehicles::NetIdOf(e) : 0;
    return n && (kind = ON_VEHICLE, id = n, true);
}

// another game's: a copy of another player, a copy of its person or car
bool OtherSide(void* e) {
    if (!e) return false;
    if (TypeOf(e) == 3) {
        uint16_t n = peds::NetIdOf(e);
        return players::CopyOf(e) >= 0 || (n && !peds::OwnedByUs(n));
    }
    uint16_t n = TypeOf(e) == 2 ? vehicles::NetIdOf(e) : 0;
    return n && !vehicles::OwnedByUs(n);
}

void* Resolve(uint8_t kind, uint16_t id) {
    if (kind == ON_VEHICLE) return vehicles::VehicleOf(id);
    if (kind == ON_PED) {
        int h = peds::HandleOf(id);
        return h >= 0 ? GetPed(h) : nullptr;
    }
    if (kind == ON_PLAYER) {
        if (id == net::Net().MyId()) return FindPlayerPed(-1);
        int h = id < 256 ? players::HandleOf((uint8_t)id) : -1;
        return h >= 0 ? GetPed(h) : nullptr;
    }
    return nullptr;
}

// ---------------------------------------------------------------- fires (G_FIRE, the PC's Fire.cpp)
// A fire on a player, a person or a car this game owns (a molotov's, a flamethrower's, a burning car) and the fires of our
// story mission or the side job we lead (START_SCRIPT_FIRE) travel; the other game lights the same one on its copy or at
// the spot: it never spreads there and goes out when ours does. A copy our player puts out (water, an extinguisher)
// puts the owner's out too.
struct Sent {
    uint16_t id;
    void* target;
    bool again = false;  // sent once more under its id (a player whose game started over)
};
std::map<uint8_t*, Sent> g_sent;  // our fires the others copied
struct Copy {
    uint8_t* fire;
    uint8_t from;
    void* target;
    CVector at;
    bool script;  // a script's fire on a car here too (the fire job's)
    uint16_t entityId = 0;
    int relit = 0;
};
std::map<uint16_t, Copy> g_copies;  // fires lit here for another game, by its id
struct Pending {
    uint8_t from, kind;
    uint16_t entityId;
    CVector pos;
    float strength;
    bool script;
    uint64_t untilMs;
};
std::map<uint16_t, Pending> g_pending;  // fires on a copy not here yet (the fire job's car comes a little later)
uint16_t g_nextId = 1;
uint64_t g_scanMs = 0;

bool Burns(const Copy& c) {
    if (!Active(c.fire) || Target(c.fire) != c.target) return false;
    return c.target || Dist(Field<CVector>(c.fire, 0x04), c.at) < 0.5f;
}

bool IsCopy(uint8_t* f) {
    for (auto& [id, c] : g_copies)
        if (c.fire == f && Burns(c)) return true;
    return false;
}

// our player could have put it out: near, with a fire truck's cannon or an extinguisher (weapon 42)
bool PlayerFighting(const CVector& at) {
    void* me = FindPlayerPed(-1);
    if (!me || Dist(PosOf(me), at) > 30.0f) return false;
    void* car = (Field<uint8_t>(me, 0x585) & 1) ? Field<void*>(me, 0x708) : nullptr;
    if (car) return Field<int16_t>(car, 0x32) == 407;  // FIRETRUK
    int slot = Field<int8_t>(me, 0x8DC);
    return slot >= 0 && slot < 13 && Field<int32_t>(me, 0x730 + slot * 0x20) == 42;
}

void SendStop(uint16_t id) {
    Writer w(proto::G_FIRE);
    w.U8(FIRE_STOP);
    w.U16(id);
    net::Net().Send(proto::CH_RELIABLE, w);
}

void Scan() {
    bool scripts = missionSending && missionSending();  // our story mission or the side job we lead
    for (int i = 0; i < kFires; ++i) {
        uint8_t* f = FireAt(i);
        auto sent = g_sent.find(f);
        if (!Active(f) || IsCopy(f)) {
            if (sent != g_sent.end()) SendStop(sent->second.id), g_sent.erase(sent);
            continue;
        }
        void* target = Target(f);
        if (sent != g_sent.end() && sent->second.target != target) {
            SendStop(sent->second.id);  // the slot holds another fire now
            g_sent.erase(sent);
            sent = g_sent.end();
        }
        if (sent != g_sent.end() && !sent->second.again) continue;
        uint8_t kind = ON_SPOT;
        uint16_t entityId = 0;
        bool script = f[0] & 2;
        if (target ? !Describe(target, kind, entityId) : !(script && scripts)) continue;
        // the owner in the top bits: two players' fires are kept apart by the id alone
        uint16_t id = sent != g_sent.end() ? sent->second.id : (uint16_t)(((net::Net().MyId() + 1) << 12) | (g_nextId++ & 0x0FFF));
        g_sent[f] = {id, target};
        CVector pos = Field<CVector>(f, 0x04);
        Writer w(proto::G_FIRE);
        w.U8(FIRE_START);
        w.U16(id);
        w.U8(kind);
        w.U16(entityId);
        w.Vec({pos.x, pos.y, pos.z});
        w.F32(Field<float>(f, 0x24));
        w.U8(script && kind == ON_VEHICLE ? 1 : 0);  // START_CAR_FIRE (the fire job's burning car)
        net::Net().Send(proto::CH_RELIABLE, w);
        LOGD("Fire %04X sent (on %d %04X)", id, kind, entityId);
    }
}

void Light(uint8_t from, uint16_t id, uint8_t kind, uint16_t entityId, const CVector& pos, float strength, bool script) {
    uint8_t* fire = nullptr;
    g_lighting = true;
    if (kind == ON_SPOT) {
        fire = (uint8_t*)o_startAt(g_fires, pos, strength, 1, nullptr, 600000, 0, 1);  // no spreading
        if (fire && strength > 1.0f) {  // it lights every fire at strength 1: a mission's big fire too
            Field<float>(fire, 0x24) = strength;
            CVector at = Field<CVector>(fire, 0x04);
            if (CreateFx) CreateFx(fire, &at, nullptr);
        }
    } else {
        void* e = Resolve(kind, entityId);
        if (!e) {
            g_lighting = false;
            g_pending[id] = {from, kind, entityId, pos, strength, script, NowMs() + 10000};
            return;
        }
        if (script && kind == ON_VEHICLE && StartScriptFire) {
            // START_CAR_FIRE as the owner's game lights it: an ordinary fire on a car burns only 3-4 s
            StartScriptFire(g_fires, PosOf(e), e, 0.8f, 1, 0, 1);
        } else {
            uint32_t& flags = Field<uint32_t>(e, 0x64);
            uint32_t was = flags;
            flags = was & ~kFireProof;  // a copy is fireproof (its owner's fire burns it): lifted to light it
            o_startOn(g_fires, e, nullptr, 0.8f, 1, 600000, 0);
            flags = was;
        }
        fire = Field<uint8_t*>(e, TypeOf(e) == 3 ? 0x900 : 0x5F8);
    }
    g_lighting = false;
    if (!fire) return;
    int relit = g_copies.count(id) ? g_copies[id].relit : 0;
    g_copies[id] = {fire, from, Target(fire), Field<CVector>(fire, 0x04), script && kind == ON_VEHICLE, entityId, relit};
    LOGD("Fire %04X of player %d lit (on %d %04X)", id, from, kind, entityId);
}

void Drop(const Copy& c) {
    if (Burns(c)) Extinguish(c.fire);
    if (c.script && !Active(c.fire)) c.fire[0] &= ~2;  // a script's slot keeps its mark when out: no new fire gets it
}

void PutOut(uint16_t id) {
    g_pending.erase(id);
    auto it = g_copies.find(id);
    if (it == g_copies.end()) return;
    Drop(it->second);
    g_copies.erase(it);
}

void PutOutCopiesOf(uint8_t from) {
    for (auto it = g_pending.begin(); it != g_pending.end();) it = it->second.from == from ? g_pending.erase(it) : std::next(it);
    for (auto it = g_copies.begin(); it != g_copies.end();) {
        if (it->second.from != from) {
            ++it;
            continue;
        }
        Drop(it->second);
        it = g_copies.erase(it);
    }
}

void LightPending() {
    for (auto it = g_pending.begin(); it != g_pending.end();) {
        uint16_t id = it->first;
        Pending p = it->second;
        if (NowMs() > p.untilMs) {
            it = g_pending.erase(it);
        } else if (Resolve(p.kind, p.entityId)) {
            it = g_pending.erase(it);
            Light(p.from, id, p.kind, p.entityId, p.pos, p.strength, p.script);
        } else {
            ++it;
        }
    }
}

void PutOutOwn(uint16_t id) {  // the owner's side of FIRE_OUT
    for (auto it = g_sent.begin(); it != g_sent.end(); ++it)
        if (it->second.id == id) {
            if (Active(it->first)) Extinguish(it->first);
            g_sent.erase(it);
            SendStop(id);
            LOGI("Fire %04X put out by another player", id);
            return;
        }
}

void HandleFire(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    uint16_t id = r.U16();
    if (!r.Ok() || !FindPlayerPed(-1) || from == net::Net().MyId()) return;
    if (op == FIRE_STOP) return PutOut(id);
    if (op == FIRE_OUT) return PutOutOwn(id);
    uint8_t kind = r.U8();
    uint16_t entityId = r.U16();
    Vec3 p = r.Vec();
    float strength = r.F32();
    bool script = r.U8() != 0;
    if (!r.Ok() || op != FIRE_START || kind > ON_PLAYER || !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
        !(strength > 0.0f && strength < 10.0f))
        return;
    if (auto it = g_copies.find(id); it != g_copies.end() && it->second.from == from && Active(it->second.fire)) return;
    PutOut(id);
    Light(from, id, kind, entityId, {p.x, p.y, p.z}, strength, script);
}

void FiresUpdate() {
    LightPending();
    std::vector<std::pair<uint16_t, Copy>> relight;
    for (auto it = g_copies.begin(); it != g_copies.end();) {
        if (Burns(it->second)) {
            ++it;
            continue;
        }
        if (PlayerFighting(Field<CVector>(it->second.fire, 0x04))) {
            Writer w(proto::G_FIRE);
            w.U8(FIRE_OUT);
            w.U16(it->first);
            net::Net().Send(proto::CH_RELIABLE, w);
            LOGI("Fire %04X of player %d put out here", it->first, it->second.from);
        } else if (it->second.script && it->second.relit < 20) {
            relight.emplace_back(it->first, it->second);  // the fire job's car burns on while the owner's does
        }
        Drop(it->second);
        it = g_copies.erase(it);
    }
    for (auto& [id, c] : relight) {
        void* car = Resolve(ON_VEHICLE, c.entityId);
        if (!car) continue;
        Light(c.from, id, ON_VEHICLE, c.entityId, PosOf(car), 1.0f, true);
        if (auto it = g_copies.find(id); it != g_copies.end()) it->second.relit = c.relit + 1;
    }
    Scan();
}

// ---------------------------------------------------------------- explosions (G_EXPLOSION)
// A blast (a grenade, a rocket, a Rhino's shell, a bomb, a mission's explosion) goes off in the game of whoever set it
// off, and the others set off the same one in the name of their copy of the creator: its damage there falls on what
// that game owns. A blast here of another game's copy is left out, the real one comes.
bool IsBlast(int type) { return type == 0 || type == 2 || type == 3 || type == 8 || type == 10 || type == 11; }
void (*o_explosion)(void*, void*, int, CVector, uint32_t, uint8_t, float, uint8_t) = nullptr;
bool g_settingOff = false;

void DropCharges(void* creator, const CVector& at, float within);

void HookExplosion(void* victim, void* creator, int type, CVector pos, uint32_t lifetime, uint8_t sound, float shake, uint8_t visible) {
    if (net::Net().Online() && FindPlayerPed(-1) && IsBlast(type) && !g_settingOff) {
        if (OtherSide(creator)) return;
        uint8_t kind = ON_SPOT;
        uint16_t id = 0;
        if (!Describe(creator, kind, id)) kind = ON_SPOT, id = 0;  // nobody's: on the spot
        Writer w(proto::G_EXPLOSION);
        w.U8(kind);
        w.U16(id);
        w.U8((uint8_t)type);
        w.Vec({pos.x, pos.y, pos.z});
        w.U32(lifetime);
        w.U8(sound);
        w.F32(shake);
        w.U8(visible);
        net::Net().Send(proto::CH_RELIABLE, w);
    }
    o_explosion(victim, creator, type, pos, lifetime, sound, shake, visible);
}

void HandleExplosion(uint8_t from, Reader& r) {
    uint8_t kind = r.U8();
    uint16_t id = r.U16();
    int type = r.U8();
    Vec3 p = r.Vec();
    uint32_t lifetime = r.U32();
    uint8_t sound = r.U8();
    float shake = r.F32();
    uint8_t visible = r.U8();
    if (!r.Ok() || from == net::Net().MyId() || !FindPlayerPed(-1) || !IsBlast(type) || !std::isfinite(p.x) ||
        !std::isfinite(p.y) || !std::isfinite(p.z) || !std::isfinite(shake))
        return;
    void* creator = Resolve(kind, id);
    if (kind != ON_SPOT && !creator) return;  // its creator is not here: far away, in another interior
    g_settingOff = true;
    o_explosion(nullptr, creator, type, {p.x, p.y, p.z}, std::min<uint32_t>(lifetime, 60000), sound, shake, visible);
    g_settingOff = false;
    if (type == 0 && creator) DropCharges(creator, {p.x, p.y, p.z}, 3.0f);  // a satchel's real blast: its copy goes
}

// ---------------------------------------------------------------- projectiles (G_PROJECTILE)
// A grenade, a molotov, tear gas, a rocket, a bomb, a satchel charge or a flare flies in the game that threw it, and the
// others throw the same one from the same spot at the same speed in the name of their copy of the thrower: it goes off
// there without harm (another game's blast is left out) and the real blast comes. A copy throws by itself under its
// owner's pad: its projectile here is left out. A satchel's copy lies where it landed until the real blast.
bool Thrown(int weapon) { return (weapon >= 16 && weapon <= 21) || weapon == WEAPON_SATCHEL || weapon == 58; }
uint8_t* InfoAt(int i) { return g_infos + (size_t)i * kProjectileSize; }

void DropCharges(void* creator, const CVector& at, float within) {
    for (int i = 0; g_infos && g_projectiles && i < kProjectiles; ++i) {
        uint8_t* info = InfoAt(i);
        void* obj = g_projectiles[i];
        if (obj && Field<int32_t>(info, 0) == WEAPON_SATCHEL && info[0x1C] && Field<void*>(info, 8) == creator && Dist(PosOf(obj), at) <= within)
            RemoveProjectile(obj);
    }
}

// CWorld::UseDetonator sets off every satchel charge there is: another player's, replayed on its copy, blew up ours too.
// Each sets off its own.
void (*o_detonator)(void*) = nullptr;
void HookDetonator(void* user) {
    uint32_t others = 0;
    for (int i = 0; g_infos && i < kProjectiles; ++i) {
        uint8_t* info = InfoAt(i);
        if (Field<int32_t>(info, 0) == WEAPON_SATCHEL && info[0x1C] && Field<void*>(info, 8) != user) others |= 1u << i, info[0x1C] = 0;
    }
    o_detonator(user);
    for (int i = 0; i < kProjectiles; ++i)
        if (others & (1u << i)) InfoAt(i)[0x1C] = 1;
}

uint32_t ActiveProjectiles() {
    uint32_t mask = 0;
    for (int i = 0; g_infos && i < kProjectiles; ++i)
        if (InfoAt(i)[0x1C]) mask |= 1u << i;
    return mask;
}
void* NewProjectile(uint32_t before) {
    uint32_t added = ActiveProjectiles() & ~before;
    for (int i = 0; i < kProjectiles; ++i)
        if (added & (1u << i)) return g_projectiles[i];
    return nullptr;
}

// a molotov burst in a copy's hand (its way to the hand blocked here): the owner's game says what its throw did
void (*o_removeNotAdd)(void*, int, CVector) = nullptr;
void HookRemoveNotAdd(void* creator, int weapon, CVector pos) {
    if (net::Net().Online() && FindPlayerPed(-1) && OtherSide(creator)) return;
    o_removeNotAdd(creator, weapon, pos);
}

bool (*o_projectile)(void*, int, CVector, float, CVector*, void*) = nullptr;
bool g_throwing = false;
bool HookProjectile(void* creator, int weapon, CVector pos, float force, CVector* dir, void* target) {
    bool shared = net::Net().Online() && FindPlayerPed(-1) && !g_throwing && g_infos && g_projectiles;
    if (shared && OtherSide(creator)) return false;
    // Our passenger's heat-seeking rocket from a window: fired as a person's it comes with no direction (only rocket 19
    // gets one from CWeapon::FireProjectile) and would fly the way its creator faces, which in a car is along the car.
    // Given the way the lean-out aims, it starts along that (CProjectileInfo::AddProjectile builds a person's rocket's
    // matrix from the direction it is given).
    CVector aim;
    if (shared && weapon == 20 && !dir && creator == FindPlayerPed(-1) && windowAim && windowAim(aim)) dir = &aim;
    uint32_t before = shared ? ActiveProjectiles() : 0;
    bool ok = o_projectile(creator, weapon, pos, force, dir, target);
    void* obj = ok && shared && Thrown(weapon) ? NewProjectile(before) : nullptr;
    if (!obj) return ok;
    // A rocket from a car's window (a passenger's launcher, features/driveby). The game lets a rocket pass through its
    // creator alone (CPhysical::m_pEntityIgnoredCollision, 0x180 here: AddProjectile writes it, compared only), and
    // this one begins beside the car its creator sits in, a metre ahead of the gun along that car: it passes through
    // the car instead. On foot nothing changes.
    if ((weapon == 19 || weapon == 20) && TypeOf(creator) == 3 && (Field<uint8_t>(creator, 0x585) & 1) && Field<void*>(creator, 0x708))
        Field<void*>(obj, 0x180) = Field<void*>(creator, 0x708);
    uint8_t kind = ON_SPOT, targetKind = ON_SPOT;
    uint16_t id = 0, targetId = 0;
    if (!Describe(creator, kind, id)) kind = ON_SPOT, id = 0;
    if (!DescribeAny(target, targetKind, targetId)) targetKind = ON_SPOT, targetId = 0;
    CVector at = PosOf(obj), speed = Field<CVector>(obj, 0x68);
    Writer w(proto::G_PROJECTILE);
    w.U8(kind);
    w.U16(id);
    w.U8((uint8_t)weapon);
    w.F32(force);
    w.Vec({at.x, at.y, at.z});
    w.Vec({speed.x, speed.y, speed.z});
    w.U8(targetKind);
    w.U16(targetId);
    net::Net().Send(proto::CH_RELIABLE, w);
    return ok;
}

void HandleProjectile(uint8_t from, Reader& r) {
    uint8_t kind = r.U8();
    uint16_t id = r.U16();
    int weapon = r.U8();
    float force = r.F32();
    Vec3 p = r.Vec(), v = r.Vec();
    uint8_t targetKind = r.U8();
    uint16_t targetId = r.U16();
    if (!r.Ok() || from == net::Net().MyId() || !FindPlayerPed(-1) || !Thrown(weapon) || !g_infos || !g_projectiles ||
        !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || !std::isfinite(v.x) || !std::isfinite(v.y) ||
        !std::isfinite(v.z) || !std::isfinite(force))
        return;
    void* creator = kind == ON_SPOT ? Resolve(ON_PLAYER, from) : Resolve(kind, id);  // a SAM site's: in the sender's name
    if (!creator) return;
    void* target = targetKind == ON_SPOT ? nullptr : Resolve(targetKind, targetId);
    CVector at{p.x, p.y, p.z}, speed{v.x, v.y, v.z}, dir = speed;
    float len = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
    if (len > 0.001f) dir = {dir.x / len, dir.y / len, dir.z / len};
    uint32_t before = ActiveProjectiles();
    g_throwing = true;
    bool ok = o_projectile(creator, weapon, at, force, &dir, target);
    g_throwing = false;
    void* obj = ok ? NewProjectile(before) : nullptr;
    if (!obj) return;
    SetPos(obj, at);  // where and how fast it left the other game, whatever the copy's aim here
    Field<CVector>(obj, 0x68) = speed;
    // the thrower's detonator is looked at once the fuse time is up, and the copy of the thrower can go before the
    // charge: a copy never looks (the PC's CProjectileInfo::Update)
    if (weapon == WEAPON_SATCHEL)
        for (int i = 0; i < kProjectiles; ++i)
            if (g_projectiles[i] == obj) Field<uint32_t>(InfoAt(i), 0x18) = 0;
}

// ---------------------------------------------------------------- water cannons (G_WATER_CANNON)
// A fire truck's or a SWAT van's jet (CWaterCannons::UpdateOne each frame it shoots, its first argument the low half of
// the vehicle's pointer, CAutomobile::FireTruckControl) shoots from the other games' copy of the vehicle too.
struct Jet {
    CVector offset, speed;
    uint64_t ms;
};
std::map<uint16_t, Jet> g_jets;          // the others', by vehicle
std::map<uint16_t, uint64_t> g_jetSent;  // ours: when each was sent
void (*o_cannon)(uint32_t, CVector*, CVector*) = nullptr;
bool g_shooting = false;

void* OurVehicleByKey(uint32_t key) {
    for (int h : game::PoolHandles("_ZN6CPools15ms_pVehiclePoolE")) {
        void* v = GetVehicle(h);
        if (v && (uint32_t)(uintptr_t)v == key) return v;
    }
    return nullptr;
}

void HookCannon(uint32_t vehicle, CVector* start, CVector* speed) {
    o_cannon(vehicle, start, speed);
    if (g_shooting || !net::Net().Online() || !FindPlayerPed(-1)) return;
    void* v = OurVehicleByKey(vehicle);
    uint16_t id = v ? vehicles::NetIdOf(v) : 0;
    if (!id || !vehicles::OwnedByUs(id) || NowMs() - g_jetSent[id] < 66) return;
    g_jetSent[id] = NowMs();
    CVector c = PosOf(v), at{start->x - c.x, start->y - c.y, start->z - c.z};
    Writer w(proto::G_WATER_CANNON);
    w.U16(id);
    w.Vec({at.x, at.y, at.z});
    w.Vec({speed->x, speed->y, speed->z});
    net::Net().Send(proto::CH_STATE, w);
}

void HandleCannon(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    Vec3 at = r.Vec(), v = r.Vec();
    if (!r.Ok() || from == net::Net().MyId() || !std::isfinite(at.x) || !std::isfinite(v.x) ||
        std::sqrt(at.x * at.x + at.y * at.y + at.z * at.z) > 10.0f)
        return;
    g_jets[id] = {{at.x, at.y, at.z}, {v.x, v.y, v.z}, NowMs()};
}

void ShootJets() {
    for (auto it = g_jets.begin(); it != g_jets.end();) {
        void* v = vehicles::VehicleOf(it->first);
        if (NowMs() - it->second.ms > 200 || !v || vehicles::OwnedByUs(it->first)) {  // it stopped shooting
            it = g_jets.erase(it);
            continue;
        }
        CVector c = PosOf(v), start{c.x + it->second.offset.x, c.y + it->second.offset.y, c.z + it->second.offset.z}, speed = it->second.speed;
        g_shooting = true;
        o_cannon((uint32_t)(uintptr_t)v, &start, &speed);
        g_shooting = false;
        ++it;
    }
}

// ---------------------------------------------------------------- the police helicopter's gun (G_HELI_SHOT)
// CHeli::ProcessControl's FireOneInstantHitRound from under its nose fired in its own game only: each round goes over and
// is fired again from the copy (tracer, flash, sound). It names no shooter: here it hurts what this game owns. The
// function has other callers (the game's own instant hits): a round counts as a helicopter's when one is 6 m from its start.
void (*o_round)(CVector*, CVector*, int) = nullptr;
bool g_firing = false;
constexpr int kSubclass = 0x738, TYPE_HELI = 3;

void* HeliAt(const CVector& gun) {
    void* best = nullptr;
    float bestD = 6.0f;
    for (int h : game::PoolHandles("_ZN6CPools15ms_pVehiclePoolE")) {
        void* v = GetVehicle(h);
        if (!v || Field<int32_t>(v, kSubclass) != TYPE_HELI) continue;
        if (float d = Dist(PosOf(v), gun); d < bestD) bestD = d, best = v;
    }
    return best;
}

void HookRound(CVector* start, CVector* end, int damage) {
    o_round(start, end, damage);
    if (g_firing || !net::Net().Online() || !FindPlayerPed(-1)) return;
    if (onRound && start && end) onRound(&start->x, &end->x);  // our boat's guns (shots)
    void* heli = HeliAt(*start);
    uint16_t id = heli ? vehicles::NetIdOf(heli) : 0;
    // a police helicopter's (a ped at its wheel): our player's own Hunter fires its guns another way
    if (!id || !vehicles::OwnedByUs(id) || Field<void*>(heli, 0x5A0) == FindPlayerPed(-1)) return;
    CVector c = PosOf(heli), gun{start->x - c.x, start->y - c.y, start->z - c.z};
    Writer w(proto::G_HELI_SHOT);
    w.U16(id);
    w.Vec({gun.x, gun.y, gun.z});
    w.Vec({end->x, end->y, end->z});
    w.U8((uint8_t)std::clamp(damage, 0, 255));
    net::Net().Send(proto::CH_RELIABLE, w);
}

void HandleHeliShot(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    Vec3 g = r.Vec(), e = r.Vec();
    int damage = r.U8();
    void* heli = r.Ok() && from != net::Net().MyId() && FindPlayerPed(-1) ? vehicles::VehicleOf(id) : nullptr;
    if (!heli || vehicles::OwnedByUs(id) || Field<int32_t>(heli, kSubclass) != TYPE_HELI) return;
    CVector gun{g.x, g.y, g.z}, c = PosOf(heli), start{c.x + gun.x, c.y + gun.y, c.z + gun.z}, end{e.x, e.y, e.z};
    if (!(std::sqrt(gun.x * gun.x + gun.y * gun.y + gun.z * gun.z) < 10.0f) || !(Dist(start, end) < 300.0f)) return;  // NaN too
    g_firing = true;
    o_round(&start, &end, damage);
    g_firing = false;
    if (ReportWeapon && g_audio) ReportWeapon(g_audio, 0x91, 0x1F, heli);  // its gun's sound
}

}  // namespace

void Install() {
    using game::Fn;
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetVehicle = Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    if (!FindPlayerPed || !GetPed || !GetVehicle) return;
    game::Hook("_ZN12CFireManager9StartFireEP7CEntityS1_fhja", (void*)HookStartOn, (void**)&o_startOn);
    game::Hook("_ZN12CFireManager9StartFireE7CVectorfhP7CEntityjah", (void*)HookStartAt, (void**)&o_startAt);
    game::Hook("_ZN5CFire11ProcessFireEv", (void*)HookProcess, (void**)&o_process);
    g_fires = (uint8_t*)game::Address(game::Unexported::FIRE_MANAGER);
    g_infos = (uint8_t*)game::Address(game::Unexported::PROJECTILE_INFO);
    g_projectiles = (void**)game::Addr("_ZN15CProjectileInfo15ms_apProjectileE");
    g_audio = (void*)game::Addr("AudioEngine");
    Extinguish = Fn<void (*)(void*)>("_ZN5CFire10ExtinguishEv");
    CreateFx = Fn<void (*)(void*, CVector*, void*)>("_ZN5CFire22CreateFxSysForStrengthEP5RwV3dP11RwMatrixTag");
    StartScriptFire = Fn<int (*)(void*, const CVector&, void*, float, uint8_t, int8_t, int)>(
        "_ZN12CFireManager15StartScriptFireERK7CVectorP7CEntityfhai");
    RemoveProjectile = Fn<bool (*)(void*)>("_ZN15CProjectileInfo25RemoveIfThisIsAProjectileEP7CObject");
    ReportWeapon = Fn<void (*)(void*, int, int, void*)>("_ZN12CAudioEngine17ReportWeaponEventEi11eWeaponTypeP9CPhysical");
    auto& s = net::Net();
    if (g_fires && o_startOn && o_startAt && Extinguish) s.SetHandler(proto::G_FIRE, HandleFire);
    if (game::Hook("_ZN10CExplosion12AddExplosionEP7CEntityS1_14eExplosionType7CVectorjhfh", (void*)HookExplosion, (void**)&o_explosion))
        s.SetHandler(proto::G_EXPLOSION, HandleExplosion);
    if (g_infos && g_projectiles && RemoveProjectile &&
        game::Hook("_ZN15CProjectileInfo13AddProjectileEP7CEntity11eWeaponType7CVectorfPS3_S1_", (void*)HookProjectile, (void**)&o_projectile)) {
        game::Hook("_ZN15CProjectileInfo12RemoveNotAddEP7CEntity11eWeaponType7CVector", (void*)HookRemoveNotAdd, (void**)&o_removeNotAdd);
        game::Hook("_ZN6CWorld12UseDetonatorEP7CEntity", (void*)HookDetonator, (void**)&o_detonator);
        s.SetHandler(proto::G_PROJECTILE, HandleProjectile);
    }
    if (game::Hook("_ZN13CWaterCannons9UpdateOneEjP7CVectorS1_", (void*)HookCannon, (void**)&o_cannon))
        s.SetHandler(proto::G_WATER_CANNON, HandleCannon);
    if (game::Hook("_Z22FireOneInstantHitRoundP7CVectorS0_i", (void*)HookRound, (void**)&o_round)) s.SetHandler(proto::G_HELI_SHOT, HandleHeliShot);
}

void Update() {
    if (!net::Net().Online() || !FindPlayerPed || !FindPlayerPed(-1)) return;
    if (o_cannon) ShootJets();
    if (NowMs() - g_scanMs < 200 || !g_fires || !Extinguish) return;
    g_scanMs = NowMs();
    if (g_infos && g_projectiles && RemoveProjectile) DropCharges(nullptr, CVector{}, 1e9f);  // their thrower's copy is gone
    FiresUpdate();
}

void OnPeerJoin() {
    for (auto& [f, s] : g_sent) s.again = true;  // the next scan sends them again, under their ids
}

void OnPeerLeave(uint8_t id) {
    if (g_fires && Extinguish) PutOutCopiesOf(id);
}

// The world goes: its fires with it (CFireManager::Shutdown); the slots are other fires' in the next world, which ours put
// out as copies (the PC's Forget)
void OnWorldGone() {
    g_copies.clear(), g_pending.clear(), g_sent.clear(), g_theirs.clear(), g_jets.clear(), g_jetSent.clear();
    g_fireNow = nullptr;
}

void Clear() {
    // the copied cars stay as this game's: a script's fire on one would burn for good, the others' fires go too
    if (g_fires && Extinguish && FindPlayerPed && FindPlayerPed(-1))
        for (auto& [id, c] : g_copies) Drop(c);
    g_copies.clear(), g_pending.clear(), g_sent.clear(), g_theirs.clear(), g_jets.clear(), g_jetSent.clear();
}

}  // namespace coop::fire
