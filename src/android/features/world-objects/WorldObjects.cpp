#include "features/world-objects/WorldObjects.h"

#include <strings.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/api/protocol/VehicleWire.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Quat.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Game.h"
#include "shared/game/Streaming.h"
#include "shared/net/Session.h"

namespace coop::worldobjects {

namespace {

using game::CVector;
using game::Field;
using proto::WireQuat;

constexpr float kRange = 150.0f;             // objects this far from our player are looked at
constexpr uint64_t kKeepMs = 5 * 60 * 1000;  // a record still applies to objects made again this long
constexpr uint64_t kFollowMs = 1500;         // the other game's moves stop: it lies still (or the message got lost)
constexpr int kMaxSendsPerScan = 16;         // an explosion knocks dozens loose at once
enum : uint8_t { F_MOVED = 1, F_MOVING = 2 };

// The mobile CObject (its constructor, destructor, CObjectData::SetObjectData, CObject::ObjectDamage and
// SetRelatedDummy in 2.11.311): the PC's fields from m_nObjectType on sit 0x64 further. Control code list 0x198, type
// 0x1A0 (1 the map's), object flags 0x1A4 (bHasBrokenGlass 0x10, bIsLampPost 0x100), special collision response 0x1A9,
// last weapon 0x1AC, object info 0x1C4 (0x58 each here, m_bCausesExplosion 0x1F), map entry 0x1E8 (a registered
// reference). CEntity: flags 0x28 (bUsesCollision 1, bIsStatic 4, bIsVisible 0x80, m_bRenderDamaged 0x200), model
// 0x32, part of the map 0x4A, area 0x4B; CPhysical: speed 0x68, turn 0x74.
constexpr int kControlCode = 0x198, kObjType = 0x1A0, kObjFlags = 0x1A4, kSpecialCol = 0x1A9, kLastWeapon = 0x1AC;
constexpr int kObjInfo = 0x1C4, kDummy = 0x1E8;
constexpr int kEntFlags = 0x28, kModel = 0x32, kIplIndex = 0x4A, kMatrix = 0x18;
constexpr int kMoveSpeed = 0x68, kTurnSpeed = 0x74, kPedFlags1 = 0x585;

struct Thing {
    uint16_t model = 0;
    CVector origin{};      // where its map entry puts it: the same in both games
    uint8_t stage = 0;     // 0 whole, 1 damaged (its damaged model, a cracked window), 2 broken (smashed, in pieces)
    bool moved = false, moving = false;
    CVector pos{}, speed{}, turn{};
    WireQuat rot;
    uint8_t weapon = 0;      // what broke it: the same proofs decide in the other game
    bool remote = false;     // the other game's: this one follows
    bool byCopy = false;     // its first change here was a copy's of another game's car or person: not ours
    bool following = false;  // our copy plays the other game's moves
    uint64_t updatedMs = 0, sentMs = 0, appliedMs = 0, seenMs = 0;
    int ref = -1;       // the object's handle as it was recorded here: another one is the object made again
    bool open = false;  // a gate, the other game's: it stands open there (its last move was away from its shut place)
};
std::vector<Thing> g_things;
// A script takes a part of the map out (REMOVE_IPL, CIplStore::RemoveIplAndIgnore): when the part comes back its objects
// are new, and a record made before is not theirs ("Are You Going To San Fierro?" burns its weed again at every start)
std::map<uint8_t, uint64_t> g_partOutMs;
uint64_t g_scanMs = 0, g_statsMs = 0;
int g_sent = 0, g_received = 0;

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetObject)(int) = nullptr;
void* (*GetVehicle)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
void (*WorldRemove)(void*) = nullptr;
void (*WorldAdd)(void*) = nullptr;
void (*SetIsStatic)(void*, bool) = nullptr;
void (*UpdateRwMatrix)(void*) = nullptr;
void (*UpdateRwFrame)(void*) = nullptr;
bool (*IsObjectGlass)(void*) = nullptr;
void (*WindowHit)(void*, float, CVector, CVector, bool) = nullptr;  // CGlass::WindowRespondsToCollision
void (*ObjectDamage)(void*, float, CVector*, CVector*, void*, int) = nullptr;
void (*o_removePart)(int) = nullptr;

void HookRemovePart(int slot) {
    o_removePart(slot);
    if (net::Net().Online() && slot > 0 && slot < 256) g_partOutMs[(uint8_t)slot] = NowMs();
}

uint8_t* Mat(void* e) { return Field<uint8_t*>(e, kMatrix); }
CVector Pos(void* e) { return Mat(e) ? *(CVector*)(Mat(e) + 0x30) : Field<CVector>(e, 0x08); }
float Dist(const CVector& a, const CVector& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}
uint32_t& Flags(void* e) { return Field<uint32_t>(e, kEntFlags); }

// The gates of the K.A.C.C. depot and of the military base: gates_script.scm (GATEOS, the same here as the PC's) runs on
// each one by our player, slides it open before a military vehicle or on a mission's word, and shut once he is 20 m away.
// Taken for an object made anew, a gate on its way was put back ten times a second where the last look had found it and
// never opened (#204 of the PC mod). Each game's own script moves its gate, and one that stands open in the other game is
// opened by ours while our player is near. The script's locals (CRunningScript +0x6C): 0 the object, 1 its step (0 shut,
// 1 told to open ... 4 open, 5 closing).
std::map<int, int32_t*> g_gateSteps;  // by the gate's handle, this look
std::set<int> g_gateModels;           // the models seen with that script: never put back by a record
void FindGates() {
    static auto* active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    g_gateSteps.clear();
    for (void* script = active ? *active : nullptr; script; script = Field<void*>(script, 0x00)) {
        if (strncasecmp(&Field<char>(script, 0x10), "gateos", 8)) continue;
        auto* locals = &Field<int32_t>(script, 0x6C);
        if (void* o = GetObject(locals[0])) g_gateSteps[locals[0]] = &locals[1], g_gateModels.insert(Field<int16_t>(o, kModel));
    }
}

// its map entry: the reference the game keeps (cleared when the entry goes), of the same model
void* Dummy(void* o) {
    void* d = Field<void*>(o, kDummy);
    return d && Field<int16_t>(d, kModel) == Field<int16_t>(o, kModel) ? d : nullptr;
}

// what is the players' to break and move: not what the game moves itself or what explodes in the breaker's name
bool Shared(void* o) {
    if (Field<uint8_t>(o, kObjType) != 1 || !Mat(o) || !Dummy(o)) return false;
    if (Field<void*>(o, kControlCode)) return false;  // garage doors, crossings, cranes, sam sites...
    uint8_t special = Field<uint8_t>(o, kSpecialCol);
    if (special >= 6 && special <= 9) return false;  // swinging and locked doors, hanging things, pool balls
    int model = Field<int16_t>(o, kModel);
    if (model == 2964 || model == 3094) return false;  // pool tables: the pool game moves them
    void* info = Field<void*>(o, kObjInfo);
    return !info || !Field<uint8_t>(info, 0x1F);  // m_bCausesExplosion: CObject::Explode names this game's player
}

uint8_t StageOf(void* o) {
    uint32_t f = Flags(o);
    if (!(f & 1) && !(f & 0x80)) return 2;  // no collision and not drawn: smashed, in pieces, shattered
    if ((f & 0x200) || (Field<uint32_t>(o, kObjFlags) & 0x10)) return 1;  // damaged model, broken glass
    return 0;
}
bool Moving(void* o) { return !(Flags(o) & 4); }  // not static: knocked loose

bool Turned(void* o, void* d) {
    if (Field<uint32_t>(o, kObjFlags) & 0x100) return false;  // bIsLampPost: poles and trees sway in the wind
    const uint8_t* m = Mat(o);
    const auto& up = *(const CVector*)(m + 0x20);
    const auto& fwd = *(const CVector*)(m + 0x10);
    if (const uint8_t* dm = Mat(d)) {
        const auto& dup = *(const CVector*)(dm + 0x20);
        const auto& dfwd = *(const CVector*)(dm + 0x10);
        return up.x * dup.x + up.y * dup.y + up.z * dup.z < 0.999f || fwd.x * dfwd.x + fwd.y * dfwd.y + fwd.z * dfwd.z < 0.999f;
    }
    // an entry with no matrix: its heading (CPlaceable's simple transform, 0x14) against the object's
    float a = std::remainder(std::atan2(-fwd.x, fwd.y) - Field<float>(d, 0x14), 6.2831853f);
    return up.z < 0.999f || std::fabs(a) > 0.045f;
}

Thing* Find(uint16_t model, const CVector& origin) {
    for (Thing& t : g_things)
        if (t.model == model && Dist(t.origin, origin) < 0.1f) return &t;
    return nullptr;
}

void Send(const Thing& t, bool reliable) {
    Writer w(proto::G_WORLD_OBJ);
    w.U16(t.model);
    w.Vec({t.origin.x, t.origin.y, t.origin.z});
    w.U8(t.stage);
    w.U8((t.moved ? F_MOVED : 0) | (t.moving ? F_MOVING : 0));
    w.U8(t.weapon);
    if (t.moved) {
        w.Vec({t.pos.x, t.pos.y, t.pos.z});
        t.rot.Write(w);
        w.Vec({t.speed.x, t.speed.y, t.speed.z});
        w.Vec({t.turn.x, t.turn.y, t.turn.z});
    }
    net::Net().Send(reliable ? proto::CH_RELIABLE : proto::CH_STATE, w);
    ++g_sent;
}

// to a pose: out of the world and back (the sector lists, and the moving list a loose object is on)
void Place(void* o, const CVector& pos, const WireQuat& rot, bool loose, const CVector& speed, const CVector& turn) {
    WorldRemove(o);
    if (Moving(o) != loose) SetIsStatic(o, !loose);
    vehicles::Axes a = vehicles::ToAxes(rot);
    uint8_t* m = Mat(o);
    *(CVector*)m = a.right, *(CVector*)(m + 0x10) = a.forward, *(CVector*)(m + 0x20) = a.up;
    *(CVector*)(m + 0x30) = pos;
    UpdateRwMatrix(o);
    UpdateRwFrame(o);
    Field<CVector>(o, kMoveSpeed) = loose ? speed : CVector{};
    Field<CVector>(o, kTurnSpeed) = loose ? turn : CVector{};
    WorldAdd(o);
}

// as the other game broke it: the same damage path shows the same pieces
void Break(void* o, uint8_t stage, uint8_t weapon) {
    CVector p = Pos(o);
    if (IsObjectGlass(o)) {  // windows break in CGlass, not in ObjectDamage
        if (stage >= 2) WindowHit(o, 1000.0f, CVector{}, p, false);
        else Field<uint32_t>(o, kObjFlags) |= 0x10;  // cracked
        return;
    }
    CVector up{0, 0, 1};
    for (int i = 0; i < 2 && StageOf(o) < stage; ++i)  // a model that changes first and then smashes takes two
        ObjectDamage(o, 10000.0f, &p, &up, nullptr, weapon);
    if (stage >= 2 && StageOf(o) < 2) Flags(o) &= ~(1u | 0x80u);  // nothing to break into (or proof here): just gone
}

// a copy here in the state the record has; while the other game moves it, our physics carries it on between its poses
void CatchUp(void* o, Thing& t, bool driven) {
    // made again long after it broke: gone as it was left, without breaking once more (the PC's 30.10)
    if (StageOf(o) < t.stage && t.stage >= 2 && NowMs() - t.updatedMs > 2000) Flags(o) &= ~(1u | 0x80u);
    else if (StageOf(o) < t.stage) Break(o, t.stage, t.weapon);
    if (!t.moved || StageOf(o) >= 2) return;
    if (driven) {
        if (t.appliedMs != t.updatedMs || !t.following) Place(o, t.pos, t.rot, true, t.speed, t.turn);
    } else if (t.following || Moving(o) || Dist(Pos(o), t.pos) > 0.1f) {
        Place(o, t.pos, t.rot, false, {}, {});  // where it lies
    }
    t.appliedMs = t.updatedMs;
    t.following = driven;
}

// What touched a thing at its first change here: the nearest car within 8 m or person on foot within 2 m, a copy of
// another game's or this game's own
bool CopyNear(const CVector& at) {
    float best = 1e9f;
    bool copy = false;
    for (int h : game::PoolHandles("_ZN6CPools15ms_pVehiclePoolE")) {
        void* v = GetVehicle(h);
        float d = v ? Dist(Pos(v), at) : 1e9f;
        if (d >= 8.0f || d >= best) continue;
        best = d;
        uint16_t id = vehicles::KnownId(v);
        copy = id && !vehicles::OwnedByUs(id);
    }
    for (int h : game::PoolHandles("_ZN6CPools11ms_pPedPoolE")) {
        void* p = GetPed(h);
        float d = p && !(Field<uint8_t>(p, kPedFlags1) & 1) ? Dist(Pos(p), at) : 1e9f;
        if (d >= 2.0f || d >= best) continue;
        best = d;
        uint16_t id = peds::NetIdOf(p);
        copy = players::CopyOf(p) >= 0 || (id && !peds::OwnedByUs(id));
    }
    return copy;
}

WireQuat RotationOf(void* o) {
    uint8_t* m = Mat(o);
    return vehicles::FromAxes({*(CVector*)m, *(CVector*)(m + 0x10), *(CVector*)(m + 0x20)});
}

// a gate of GATEOS (above): ours goes to the others as it moves, and the other game's open one opens ours
void LookAtGate(void* o, int handle, Thing*& t, uint16_t model, const CVector& origin, const CVector& at, const CVector& player) {
    auto it = g_gateSteps.find(handle);
    if (it == g_gateSteps.end()) return;  // no script on it: our player is not by it
    int32_t& step = *it->second;
    bool moved = Dist(at, origin) > 0.05f;
    if (step == 0 && t && t->open && std::fabs(player.x - at.x) < 18.0f && std::fabs(player.y - at.y) < 18.0f) {
        step = 1;
        t->remote = false, t->moved = moved, t->pos = at;
        LOGI("The gate at %.1f,%.1f stands open in the other game: opened here too", origin.x, origin.y);
        return;
    }
    if (!t && !moved) return;
    if (!t) {
        g_things.push_back({});
        t = &g_things.back();
        t->model = model;
        t->origin = origin;
    }
    if (step == 0 && t->remote) return;  // shut here: nothing of ours to say
    if (moved == t->moved && (!moved || Dist(at, t->pos) <= 0.1f)) return;
    t->remote = false, t->moved = moved, t->moving = false, t->pos = at, t->rot = RotationOf(o);
    t->speed = t->turn = CVector{};
    t->updatedMs = t->sentMs = NowMs();
    Send(*t, true);
}

void Scan() {
    void* me = FindPlayerPed(-1);
    if (!me) return;
    FindGates();
    CVector mp = Pos(me);
    uint64_t now = NowMs();
    int sends = 0;
    for (int h : game::PoolHandles("_ZN6CPools14ms_pObjectPoolE")) {
        void* o = GetObject(h);
        if (!o || !Shared(o)) continue;
        CVector at = Pos(o);
        if (std::hypot(at.x - mp.x, at.y - mp.y) > kRange) continue;
        void* d = Dummy(o);
        CVector origin = Pos(d);
        uint16_t model = (uint16_t)Field<int16_t>(o, kModel);
        Thing* t = Find(model, origin);
        if (auto out = g_partOutMs.find(Field<uint8_t>(o, kIplIndex)); t && out != g_partOutMs.end() && t->updatedMs <= out->second) {
            g_things.erase(g_things.begin() + (t - g_things.data()));
            t = nullptr;
        }
        if (t) t->seenMs = now;
        if (g_gateModels.count(model)) {
            LookAtGate(o, h, t, model, origin, at, mp);
            continue;
        }
        if (t && t->remote) {
            // the other game moves it right now, or this copy is behind its last word: as there
            bool driven = t->moving && now - t->updatedMs < kFollowMs;
            if (driven || (StageOf(o) <= t->stage && (!Moving(o) || t->following))) {
                CatchUp(o, *t, driven);
                continue;
            }
        } else if (t && !Moving(o) &&
                   (StageOf(o) < t->stage || (t->moved && !t->moving && h != t->ref && Dist(at, t->pos) > 0.1f))) {
            CatchUp(o, *t, false);  // ours, made again since (streamed out and in): as it was left
            t->ref = h;
            continue;
        }
        uint8_t stage = StageOf(o);
        bool moving = Moving(o) && stage < 2, moved = moving || Dist(at, origin) > 0.05f || Turned(o, d);
        if (stage == 0 && !moved) continue;  // as the map made it
        if (!t) {
            g_things.push_back({});
            t = &g_things.back();
            t->model = model;
            t->origin = origin;
        }
        bool changed = t->remote || stage != t->stage || moved != t->moved || moving != t->moving ||
                       (moved && !moving && Dist(at, t->pos) > 0.1f);
        // a copy of another game's car or person at it at its first change here clipped it off its owner's way: that
        // game tells its own change if there was one (the PC's 28.10)
        if (!t->remote && !t->byCopy && t->stage == 0 && !t->moved && changed && CopyNear(at)) t->byCopy = true;
        if (t->byCopy && !t->remote) {
            t->stage = stage, t->moved = moved, t->moving = moving, t->pos = at, t->updatedMs = now, t->ref = h;
            continue;
        }
        // on the move ten times a second, turning on the spot by a few degrees once a second, lying still no more
        WireQuat rot = RotationOf(o);
        float dot = std::fabs(rot.x * t->rot.x + rot.y * t->rot.y + rot.z * t->rot.z + rot.w * t->rot.w);
        bool stirring = moving && Dist(at, t->pos) > 0.05f, rocking = moving && !stirring && dot < 0.9995f;
        if (!changed && !(stirring && now - t->sentMs >= 100u) && !(rocking && now - t->sentMs >= 1000u)) continue;
        if (sends >= kMaxSendsPerScan) continue;
        ++sends;
        t->remote = t->following = false;
        t->stage = stage;
        t->moved = moved;
        t->moving = moving;
        t->pos = at;
        t->rot = rot;
        t->speed = Field<CVector>(o, kMoveSpeed);
        t->turn = Field<CVector>(o, kTurnSpeed);
        t->weapon = Field<uint8_t>(o, kLastWeapon);
        t->ref = h;
        t->updatedMs = t->sentMs = now;
        Send(*t, changed);
    }
    g_things.erase(std::remove_if(g_things.begin(), g_things.end(),
                                  [&](const Thing& t) { return now - std::max(t.updatedMs, t.seenMs) > kKeepMs; }),
                   g_things.end());
}

// Each game has a copy of the other player, and that copy pushes things too: the game of the player nearer to it moves
// it, the host's when both are about as near
bool OursToMove(const CVector& at, uint8_t from) {
    void* me = FindPlayerPed(-1);
    float x, y, z;
    int8_t area;
    int mode;
    if (!me || !players::StateOf(from, x, y, z, area, mode)) return false;
    float mine = Dist(Pos(me), at), theirs = Dist(CVector{x, y, z}, at);
    auto& s = net::Net();
    bool tie = s.IsHost() || (from != s.HostId() && s.MyId() < from);
    return mine + 5.0f < theirs || (std::fabs(mine - theirs) <= 5.0f && tie);
}

bool Finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

void Handle(uint8_t from, Reader& r) {
    uint16_t model = r.U16();
    Vec3 o = r.Vec();
    uint8_t stage = r.U8(), flags = r.U8(), weapon = r.U8();
    Vec3 p{}, s{}, tn{};
    WireQuat q;
    if (flags & F_MOVED) {
        p = r.Vec();
        q.Read(r);
        s = r.Vec();
        tn = r.Vec();
    }
    if (!r.Ok() || from == net::Net().MyId() || !FindPlayerPed(-1) || stage > 2 || !game::ModelExists(model) || !Finite(o) ||
        !Finite(p) || !Finite(s) || !Finite(tn))
        return;
    ++g_received;
    CVector origin{o.x, o.y, o.z};
    if ((flags & F_MOVING) && OursToMove(origin, from)) return;  // our physics moves it; where it lies still comes
    Thing* t = Find(model, origin);
    if (!t) {
        g_things.push_back({});
        t = &g_things.back();
        t->model = model;
        t->origin = origin;
    }
    float was = t->moved ? Dist(t->pos, origin) : 0.0f, off = (flags & F_MOVED) ? Dist({p.x, p.y, p.z}, origin) : 0.0f;
    if (std::fabs(off - was) > 0.05f) t->open = off > was;
    t->remote = true;
    t->stage = std::max(t->stage, stage);
    t->moved = (flags & F_MOVED) != 0;
    t->moving = (flags & F_MOVING) != 0;
    t->pos = {p.x, p.y, p.z};
    t->rot = q;
    t->speed = {s.x, s.y, s.z};
    t->turn = {tn.x, tn.y, tn.z};
    t->weapon = weapon;
    t->updatedMs = NowMs();
}

}  // namespace

void Install() {
    using game::Fn;
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetObject = Fn<void* (*)(int)>("_ZN6CPools9GetObjectEi");
    GetVehicle = Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    GetPed = Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    WorldRemove = Fn<void (*)(void*)>("_ZN6CWorld6RemoveEP7CEntity");
    WorldAdd = Fn<void (*)(void*)>("_ZN6CWorld3AddEP7CEntity");
    SetIsStatic = Fn<void (*)(void*, bool)>("_ZN7CObject11SetIsStaticEb");
    UpdateRwMatrix = Fn<void (*)(void*)>("_ZN7CEntity14UpdateRwMatrixEv");
    UpdateRwFrame = Fn<void (*)(void*)>("_ZN7CEntity13UpdateRwFrameEv");
    IsObjectGlass = Fn<bool (*)(void*)>("_ZN6CGlass13IsObjectGlassEP7CEntity");
    WindowHit = Fn<decltype(WindowHit)>("_ZN6CGlass25WindowRespondsToCollisionEP7CEntityf7CVectorS2_b");
    ObjectDamage = Fn<decltype(ObjectDamage)>("_ZN7CObject12ObjectDamageEfP7CVectorS1_P7CEntity11eWeaponType");
    if (!FindPlayerPed || !GetObject || !GetVehicle || !GetPed || !WorldRemove || !WorldAdd || !SetIsStatic || !UpdateRwMatrix ||
        !UpdateRwFrame || !IsObjectGlass || !WindowHit || !ObjectDamage) {
        LOGE("map objects: a function of the game is missing, broken posts and fences stay each game's own");
        FindPlayerPed = nullptr;
        return;
    }
    game::Hook("_ZN9CIplStore18RemoveIplAndIgnoreEi", (void*)HookRemovePart, (void**)&o_removePart);
    net::Net().SetHandler(proto::G_WORLD_OBJ, Handle);
}

void Update() {
    if (!FindPlayerPed || !net::Net().Online() || !FindPlayerPed(-1) || NowMs() - g_scanMs < 100) return;
    g_scanMs = NowMs();
    Scan();
    if ((g_sent || g_received) && NowMs() - g_statsMs >= 10000) {
        g_statsMs = NowMs();
        LOGI("World objects: %d messages sent, %d received, %zu known", g_sent, g_received, g_things.size());
        g_sent = g_received = 0;
    }
}

void OnPeerResync(uint8_t) {
    if (!FindPlayerPed) return;
    for (const Thing& t : g_things)
        if (!t.moving) Send(t, true);
}

// The world goes: what was broken comes back in the next one (the PC's OnGameStarted)
void OnWorldGone() {
    for (Thing& t : g_things) t.following = false;
}

void Clear() {
    g_things.clear();
    g_partOutMs.clear();
}

}  // namespace coop::worldobjects
