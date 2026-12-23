#include "features/props/Props.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <vector>
#include <strings.h>

#include "common/api/protocol/Protocol.h"
#include "common/api/protocol/VehicleWire.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Quat.h"
#include "shared/game/Anim.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/net/Session.h"

namespace coop::props {

bool (*sharedElsewhere)(void*) = nullptr;
bool (*rangeJoined)(uint8_t) = nullptr;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;
using proto::WireQuat;
namespace anim = game::anim;

enum : uint8_t { OP_STATE = 1, OP_GONE = 2, OP_HIT = 3 };
enum : uint8_t { BY_PLAYER = 0, BY_PED = 1 };
enum : uint8_t { HANG_ATTACHED = 0, HANG_HELD = 1, HANG_LOOSE = 2 };
constexpr int TASK_SIMPLE_HOLD_ENTITY = 307, TASK_SIMPLE_PICKUP_ENTITY = 308, TASK_SIMPLE_PUTDOWN_ENTITY = 309;
constexpr uint8_t HOLD_ENTITY_UPDATE_TRANSLATION_ONLY = 0x10;
constexpr uint64_t kLooseKeepMs = 30000;  // a let-go object is followed this long at most
// The mobile layouts (2.11.311): CTaskSimpleHoldEntity (its constructor) entity 0x10, position 0x18, bone 0x24, bone
// flags 0x25, turn 0x28; CTaskManager at CPedIntelligence +8 (5 primary tasks, then 6 secondary ones, 8 bytes each), a
// task's GetSubTask at vtable +0x18, GetTaskType +0x28; CPhysical's attachment 0x150, its offset 0x158, angles 0x164,
// quaternion 0x170 (CPhysical::AttachEntityToEntity); CObject's type 0x1A0 (6 OBJECT_MISSION2, as the PC's copies),
// scale 0x1C0; CEntity's flags 0x28 (bIsVisible 0x80), clump 0x20, area 0x4B, type 0x5A (4 an object)
constexpr int kTaskEntity = 0x10, kTaskOffset = 0x18, kTaskBone = 0x24, kTaskBoneFlags = 0x25, kTaskTurn = 0x28;
constexpr int kAttachedTo = 0x150, kAttachOffset = 0x158, kAttachAngles = 0x164, kAttachQuat = 0x170;
constexpr int kObjType = 0x1A0, kScale = 0x1C0, kEntFlags = 0x28, kClump = 0x20, kArea = 0x4B, kTypeStatus = 0x5A, kMatrix = 0x18;
// ePedNode -> the bone's tag (ConvertPedNode2BoneTag)
constexpr int kNodeBone[19] = {-1, 3, 5, 32, 22, 34, 24, 41, 51, 43, 53, 52, 42, 33, 23, 31, 21, 4, 8};
// the gym's weights: each game makes its own on the bench and rack (GYMBENC, GYMDUMB)
constexpr int kGymWeights[] = {2913, 3071, 3072};  // KMB_BPRESS, KMB_DUMBBELL_R, KMB_DUMBBELL_L
constexpr int kBallModel = 3065;  // the basketball (the PC's)
constexpr int kMoveSpeed = 0x68;  // CPhysical::m_vecMoveSpeed
const int16_t* g_barrier = nullptr;  // MI_ROADWORKBARRIER1: what this build's police roadblock puts up
bool g_anims = false;                // shared/game/Anim bound: the things' own animations

struct Prop {
    uint16_t model = 0;
    uint8_t by = BY_PLAYER;
    uint16_t holder = 0;  // BY_PED: the person's net id
    uint8_t hang = HANG_ATTACHED;
    CVector offset{}, euler{};
    float rot[4] = {0, 0, 0, 0};  // x y z w, raw: an attachment's may be all zero
    uint8_t bone = 0, boneFlags = 0;
    float turn = 0;
    int8_t area = 0;
    bool visible = true;
    float scale = 1.0f;
    int animBlock = -1;    // its own animation (a canopy's opening, steering, landing): this game's IFP block, -1 none
    uint32_t animKey = 0;  // its name's key
    uint16_t animFlags = 0;
    float animTime = 0;
    uint8_t animRev = 0;  // counts the owner's starts of an animation: the same one again is a restart
};

void Write(Writer& w, const Prop& p) {
    w.U16(p.model);
    w.U8(p.by);
    w.U16(p.holder);
    w.U8(p.hang);
    w.Vec({p.offset.x, p.offset.y, p.offset.z});
    w.Vec({p.euler.x, p.euler.y, p.euler.z});
    for (float f : p.rot) w.F32(f);
    w.U8(p.bone);
    w.U8(p.boneFlags);
    w.F32(p.turn);
    w.I8(p.area);
    w.U8(p.visible ? 1 : 0);
    w.F32(p.scale);
    w.U32(p.animBlock >= 0 ? anim::BlockKeyOf(p.animBlock) : 0), w.U32(p.animKey), w.U16(p.animFlags), w.F32(p.animTime);
    w.U8(p.animRev);
}

bool Finite(const CVector& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

bool Read(Reader& r, Prop& p) {
    p.model = r.U16();
    p.by = r.U8();
    p.holder = r.U16();
    p.hang = r.U8();
    Vec3 o = r.Vec(), e = r.Vec();
    p.offset = {o.x, o.y, o.z};
    p.euler = {e.x, e.y, e.z};
    for (float& f : p.rot) f = r.F32();
    p.bone = r.U8();
    p.boneFlags = r.U8();
    p.turn = r.F32();
    p.area = r.I8();
    p.visible = r.U8() != 0;
    p.scale = r.F32();
    p.animBlock = anim::BlockByKey(r.U32());  // -1 too for an IFP this game has not
    p.animKey = r.U32();
    p.animFlags = r.U16();
    p.animTime = r.F32();
    p.animRev = r.U8();
    if (!std::isfinite(p.animTime)) p.animBlock = -1, p.animTime = 0;
    bool rotOk = std::isfinite(p.rot[0]) && std::isfinite(p.rot[1]) && std::isfinite(p.rot[2]) && std::isfinite(p.rot[3]);
    return r.Ok() && p.hang <= HANG_LOOSE && p.by <= BY_PED && p.bone < 19 && Finite(p.offset) && Finite(p.euler) && rotOk &&
           std::isfinite(p.turn) && std::isfinite(p.scale) && p.scale > 0.01f && p.scale < 20.0f;
}

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
void* (*GetObject)(int) = nullptr;
int (*GetObjectRef)(void*) = nullptr;
void (*WorldRemove)(void*) = nullptr;
void (*WorldAdd)(void*) = nullptr;
void (*UpdateRwMatrix)(void*) = nullptr;
void (*UpdateRwFrame)(void*) = nullptr;
void (*Attach)(void*, void*, CVector*, float*) = nullptr;  // CPhysical::AttachEntityToEntity(entity, offset, RtQuat*)
void* (*SkinHierarchy)(void*) = nullptr;                   // GetAnimHierarchyFromSkinClump
int (*HAnimIndex)(void*, int) = nullptr;                   // RpHAnimIDGetIndex
uint8_t* (*HAnimMatrices)(void*) = nullptr;                // RpHAnimHierarchyGetMatrixArray

uint8_t* Mat(void* e) { return Field<uint8_t*>(e, kMatrix); }
CVector Pos(void* e) { return Mat(e) ? *(CVector*)(Mat(e) + 0x30) : Field<CVector>(e, 0x08); }
bool IsObject(void* e) { return e && (Field<uint8_t>(e, kTypeStatus) & 7) == 4; }
bool Visible(void* e) { return (Field<uint32_t>(e, kEntFlags) & 0x80) != 0; }
bool Alive(void* o, int h) { return o && h >= 0 && GetObject(h) == o; }
bool GymWeight(int model) { return std::find(std::begin(kGymWeights), std::end(kGymWeights), model) != std::end(kGymWeights); }
WireQuat RotOf(void* o) {
    uint8_t* m = Mat(o);
    return m ? vehicles::FromAxes({*(CVector*)m, *(CVector*)(m + 0x10), *(CVector*)(m + 0x20)}) : WireQuat{};
}

// ---------------------------------------------------------------- ours
struct Owned {
    void* obj = nullptr;
    int handle = -1;
    Prop sent;
    float animTime = 0;  // its animation's time as last seen
    uint64_t looseMs = 0;
    bool ball = false;  // a basketball in flight: gone from the others once it lies still
};
std::map<uint16_t, Owned> g_owned;
uint16_t g_nextId = 1;
uint64_t g_scanMs = 0;
bool g_resend = false;

struct Copy;
bool IsCopy(void* o);

// every hold task of a person: the active primary task's chain, then every secondary slot's (the gym's dumbbells are two,
// a task each in a slot of its own: the PC's 27.10)
std::vector<void*> HoldTasks(void* ped) {
    std::vector<void*> out;
    auto* intel = Field<uint8_t*>(ped, 0x538);
    if (!intel) return out;
    auto** slots = (void**)(intel + 8);
    auto walk = [&](void* task) {
        for (int depth = 0; task && depth < 16; ++depth) {
            void** vt = *(void***)task;
            int type = ((int (*)(void*))vt[5])(task);  // GetTaskType
            if (type == TASK_SIMPLE_HOLD_ENTITY || type == TASK_SIMPLE_PICKUP_ENTITY || type == TASK_SIMPLE_PUTDOWN_ENTITY)
                out.push_back(task);
            task = ((void* (*)(void*))vt[3])(task);  // GetSubTask
        }
    };
    for (int i = 0; i < 5; ++i)
        if (slots[i]) {
            walk(slots[i]);
            break;
        }
    for (int i = 5; i < 11; ++i) walk(slots[i]);
    return out;
}

bool Differs(const Prop& a, const Prop& b) {
    auto far = [](const CVector& x, const CVector& y, float d) {
        return std::fabs(x.x - y.x) > d || std::fabs(x.y - y.y) > d || std::fabs(x.z - y.z) > d;
    };
    return a.model != b.model || a.by != b.by || a.holder != b.holder || a.hang != b.hang || a.bone != b.bone ||
           a.boneFlags != b.boneFlags || a.visible != b.visible || a.area != b.area || std::fabs(a.scale - b.scale) > 0.01f ||
           std::fabs(a.turn - b.turn) > 0.01f || far(a.offset, b.offset, a.hang == HANG_LOOSE ? 0.05f : 0.005f) ||
           far(a.euler, b.euler, 0.01f) || std::fabs(a.rot[0] - b.rot[0]) + std::fabs(a.rot[1] - b.rot[1]) +
                   std::fabs(a.rot[2] - b.rot[2]) + std::fabs(a.rot[3] - b.rot[3]) > 0.01f || a.animRev != b.animRev;
}

void SendState(uint16_t id, const Prop& p) {
    Writer w(proto::G_PROP);
    w.U8(OP_STATE);
    w.U16(id);
    Write(w, p);
    net::Net().Send(proto::CH_RELIABLE, w);
}

void SendGone(uint16_t id) {
    Writer w(proto::G_PROP);
    w.U8(OP_GONE);
    w.U16(id);
    net::Net().Send(proto::CH_RELIABLE, w);
}

// how it looks: visibility, size and the strongest animation of its own (the PC's ReadLook)
void Look(void* o, Prop& p) {
    p.model = (uint16_t)Field<int16_t>(o, 0x32);
    p.area = Field<int8_t>(o, kArea);
    p.visible = Visible(o);
    p.scale = Field<float>(o, kScale);
    p.animBlock = -1, p.animKey = 0;
    void* clump = g_anims ? Field<void*>(o, kClump) : nullptr;
    if (!anim::HasAnims(clump)) return;
    void* best = nullptr;
    for (void* a = anim::First(clump); a; a = anim::Next(a)) {
        int block = -1;
        if (anim::Delta(a) < 0.0f || !anim::Locate(anim::Hierarchy(a), block)) continue;
        if (best && anim::Amount(a) <= anim::Amount(best)) continue;
        best = a;
        p.animBlock = block;
        p.animKey = anim::NameKey(anim::Hierarchy(a));
    }
    if (best) p.animFlags = anim::Flags(best), p.animTime = anim::Time(best);
}

// the owner's starts of an animation counted (the PC's Update): another one, or the same unlooped one gone back, is a start
void Revise(float& seenTime, const Prop& sent, Prop& p) {
    bool other = p.animBlock != sent.animBlock || p.animKey != sent.animKey;
    bool again = !other && p.animBlock >= 0 && !(p.animFlags & anim::F_LOOPED) && p.animTime + 0.25f < seenTime;
    seenTime = p.animTime;
    p.animRev = (uint8_t)(sent.animRev + (other || again ? 1 : 0));
}

// Lying in the street, as the PC's scan: a police roadblock's barriers (CRoadBlocks::CreateRoadBlockBetween2Points puts
// up temporary objects of one model in this build, the PC's two) are made by the wanted player's game only, and the
// other one had the police cars standing behind nothing; a basketball in flight near our player
bool Loose(void* o, const CVector& mine) {
    int model = Field<int16_t>(o, 0x32);
    CVector at = Pos(o);
    if (model == kBallModel) {
        CVector v = Field<CVector>(o, kMoveSpeed);
        float dx = at.x - mine.x, dy = at.y - mine.y, dz = at.z - mine.z;
        return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z) * 50.0f > 0.5f && dx * dx + dy * dy + dz * dz < 40.0f * 40.0f;
    }
    if (!g_barrier || model != *g_barrier || Field<uint8_t>(o, kObjType) != 3) return false;  // OBJECT_TEMPORARY (copies are 6)
    int8_t area = Field<int8_t>(o, kArea);  // 13: seen in every area (the roadblock's are)
    return players::OthersDistance(at.x, at.y, at.z, area == 13 ? 0 : area) <= 150.0f;
}

void Scan() {
    void* me = FindPlayerPed(-1);
    if (!me) return;
    std::map<void*, std::pair<uint8_t, uint16_t>> holders;  // our player and our people the others have copies of
    holders[me] = {BY_PLAYER, 0};
    for (int h : game::PoolHandles("_ZN6CPools11ms_pPedPoolE")) {
        void* ped = GetPed(h);
        uint16_t id = ped && ped != me ? peds::NetIdOf(ped) : 0;
        if (id && peds::OwnedByUs(id)) holders[ped] = {BY_PED, id};
    }
    std::vector<std::pair<void*, Prop>> found;
    for (auto& [ped, who] : holders)
        for (void* t : HoldTasks(ped)) {
            void* e = Field<void*>(t, kTaskEntity);
            // the host's crate in our hands (mission-objects), our mission's objects as the host (story-sender)
            if (!IsObject(e) || (sharedElsewhere && sharedElsewhere(e)) || IsCopy(e)) continue;
            if (std::any_of(found.begin(), found.end(), [e](const auto& x) { return x.first == e; })) continue;
            Prop p;
            p.by = who.first, p.holder = who.second, p.hang = HANG_HELD;
            p.offset = Field<CVector>(t, kTaskOffset);
            p.bone = Field<uint8_t>(t, kTaskBone);
            p.boneFlags = Field<uint8_t>(t, kTaskBoneFlags);
            p.turn = Field<float>(t, kTaskTurn);
            found.push_back({e, p});
        }
    for (int h : game::PoolHandles("_ZN6CPools14ms_pObjectPoolE")) {
        void* o = GetObject(h);
        if (!o || IsCopy(o) || (sharedElsewhere && sharedElsewhere(o))) continue;
        if (std::any_of(found.begin(), found.end(), [o](const auto& x) { return x.first == o; })) continue;
        auto who = holders.find(Field<void*>(o, kAttachedTo));
        Prop p;
        if (who == holders.end()) {
            if (Field<void*>(o, kAttachedTo) || !Loose(o, Pos(me))) continue;
            p.by = BY_PLAYER, p.hang = HANG_LOOSE;
            p.offset = Pos(o);
            WireQuat q = RotOf(o);
            p.rot[0] = q.x, p.rot[1] = q.y, p.rot[2] = q.z, p.rot[3] = q.w;
            found.push_back({o, p});
            continue;
        }
        p.by = who->second.first, p.holder = who->second.second, p.hang = HANG_ATTACHED;
        p.offset = Field<CVector>(o, kAttachOffset);
        p.euler = Field<CVector>(o, kAttachAngles);
        memcpy(p.rot, (const uint8_t*)o + kAttachQuat, sizeof p.rot);
        found.push_back({o, p});
    }
    uint64_t now = NowMs();
    std::vector<uint16_t> gone;
    for (auto& [id, ow] : g_owned) {
        if (!Alive(ow.obj, ow.handle)) {
            gone.push_back(id);
            continue;
        }
        auto f = std::find_if(found.begin(), found.end(), [&](const auto& x) { return x.first == ow.obj; });
        Prop p;
        if (f != found.end()) {
            p = f->second;
            found.erase(f);
            ow.looseMs = 0;
        } else {  // let go: where it is now
            if (!ow.looseMs) ow.looseMs = now;
            if (now - ow.looseMs > kLooseKeepMs || ow.ball) {
                gone.push_back(id);
                continue;
            }
            p.by = ow.sent.by, p.holder = ow.sent.holder, p.hang = HANG_LOOSE;
            p.offset = Pos(ow.obj);
            WireQuat q = RotOf(ow.obj);
            p.rot[0] = q.x, p.rot[1] = q.y, p.rot[2] = q.z, p.rot[3] = q.w;
        }
        Look(ow.obj, p);
        Revise(ow.animTime, ow.sent, p);
        if (g_resend || Differs(p, ow.sent)) {
            SendState(id, p);
            ow.sent = p;
        }
    }
    for (uint16_t id : gone) {
        SendGone(id);
        g_owned.erase(id);
    }
    for (auto& [o, p] : found) {
        int h = GetObjectRef(o);
        if (h < 0) continue;
        uint16_t id = g_nextId++;
        if (!g_nextId) g_nextId = 1;
        Owned& ow = g_owned[id];
        ow.obj = o, ow.handle = h;
        Look(o, p);
        Revise(ow.animTime, Prop{}, p);
        ow.ball = p.model == kBallModel && p.hang == HANG_LOOSE;
        ow.sent = p;
        SendState(id, p);
        LOGI("Prop %04X: model %d %s", id, p.model, p.hang == HANG_HELD ? "held" : p.hang == HANG_ATTACHED ? "attached" : "in the street");
    }
    g_resend = false;
}

// ---------------------------------------------------------------- the others'
struct Copy {
    uint8_t from = 0;
    Prop p;
    uint64_t recvMs = 0;
    void* obj = nullptr;
    int handle = -1;
    int8_t shown = -1;
    int8_t solid = -1;  // the collision set on it (a joint range's target takes our shots)
    bool placed = false;
    CVector vel{};  // LOOSE: its speed from the owner's last two places, per second
    void* animClump = nullptr;    // the clump its animation was put on (a new one when it is built again)
    void* animApplied = nullptr;  // that animation
    uint8_t animRev = 0;
};
std::map<uint32_t, Copy> g_copies;  // (from << 16) | id
std::map<int, void*> g_hiddenOwn;   // our gym weights hidden for a copy: handle -> object

bool IsCopy(void* o) {
    return std::any_of(g_copies.begin(), g_copies.end(), [o](const auto& kv) { return kv.second.obj == o; });
}

// SHRANGE's target parts (TARGET_FRAME..TARGET_HEAD): by their names in the script's list (321..328 in mainv1.scm's,
// 319..326 in main.scm's)
bool RangeModel(int model) {
    static int models[8] = {};
    if (!models[7]) {
        static const char* const kNames[8] = {"TARGET_FRAME",  "TARGET_LLEG", "TARGET_RLEG", "TARGET_LTORSO",
                                              "TARGET_RTORSO", "TARGET_LARM", "TARGET_RARM", "TARGET_HEAD"};
        for (int k = 0; k < 8; ++k) models[k] = game::UsedObjectModel(kNames[k]);
        if (!models[0] || !models[7]) return false;  // asked again: the list is filled at the script's load
    }
    return std::find(std::begin(models), std::end(models), model) != std::end(models);
}

void* HolderOf(const Copy& c) {
    if (c.p.by == BY_PLAYER) {
        int h = players::HandleOf(c.from);
        return h >= 0 ? GetPed(h) : nullptr;
    }
    int h = peds::HandleOf(c.p.holder);
    return h >= 0 && !peds::OwnedByUs(c.p.holder) ? GetPed(h) : nullptr;
}

void Detach(Copy& c) { Cmd(0x0682).I(c.handle).F(0.0f).F(0.0f).F(0.0f).I(0).Run(); }  // DETACH_OBJECT

void Delete(Copy& c) {
    if (Alive(c.obj, c.handle)) {
        if (Field<void*>(c.obj, kAttachedTo)) Detach(c);
        Cmd(0x0108).I(c.handle).Run();  // DELETE_OBJECT
    }
    c.obj = nullptr;
    c.handle = -1;
}

bool Create(Copy& c, void* holder) {
    c.obj = nullptr;
    // a person's or a vehicle's model (another player's mod numbers) breaks CREATE_OBJECT: none then (the PC's IsObjectModel)
    int kind = game::ModelType(c.p.model);
    if (kind == 0 || kind == 6 || kind == 7) return false;
    if (!game::ModelReady(c.p.model)) return false;  // asked again next frame
    if (!game::PoolRoom("_ZN6CPools14ms_pObjectPoolE", game::kKeepObjects)) return false;
    CVector at = holder ? Pos(holder) : c.p.offset;
    int h = -1;
    Cmd(0x029B).I(c.p.model).F(at.x).F(at.y).F(at.z).Out(&h).Run();  // CREATE_OBJECT_NO_OFFSET
    void* o = h >= 0 ? GetObject(h) : nullptr;
    if (!o) return false;
    Field<uint8_t>(o, kObjType) = 6;  // OBJECT_MISSION2: kept out of our saves
    Cmd(0x0382).I(h).I(0).Run();      // SET_OBJECT_COLLISION: only to be seen
    Cmd(0x0550).I(h).I(1).Run();      // FREEZE_OBJECT_POSITION: it goes where this module or its attachment puts it
    game::ModelNotNeeded(c.p.model);
    c.obj = o, c.handle = h, c.shown = -1, c.placed = false;
    return true;
}

// as CTaskSimpleHoldEntity::SetPedPosition: on the bone (its orientation too), or upright and turned with the person
void InHand(void* o, void* ped, const Prop& p) {
    void* clump = Field<void*>(ped, kClump);
    uint8_t *m = Mat(o), *pm = Mat(ped);
    int tag = kNodeBone[p.bone];
    if (!clump || *(const uint8_t*)clump != 2 || !m || !pm || tag < 0 || !SkinHierarchy || !HAnimIndex || !HAnimMatrices) return;
    void* hier = SkinHierarchy(clump);
    int i = hier ? HAnimIndex(hier, tag) : -1;
    const uint8_t* bones = hier ? HAnimMatrices(hier) : nullptr;
    if (i < 0 || !bones) return;
    const auto* b = (const float*)(bones + (size_t)i * 0x40);  // RwMatrix: right, up, at, pos (CMatrix's right, forward, up)
    CVector bright{b[0], b[1], b[2]}, bfwd{b[4], b[5], b[6]}, bup{b[8], b[9], b[10]}, bpos{b[12], b[13], b[14]};
    CVector pright = *(CVector*)pm, pfwd = *(CVector*)(pm + 0x10), pup = *(CVector*)(pm + 0x20);
    auto add = [](const CVector& o0, const CVector& a, float ka, const CVector& b2, float kb, const CVector& c, float kc) {
        return CVector{o0.x + a.x * ka + b2.x * kb + c.x * kc, o0.y + a.y * ka + b2.y * kb + c.y * kc, o0.z + a.z * ka + b2.z * kb + c.z * kc};
    };
    WorldRemove(o);
    if (p.boneFlags & HOLD_ENTITY_UPDATE_TRANSLATION_ONLY) {
        *(CVector*)m = bright, *(CVector*)(m + 0x10) = bfwd, *(CVector*)(m + 0x20) = bup;
        *(CVector*)(m + 0x30) = add(bpos, bright, p.offset.x, bfwd, p.offset.y, bup, p.offset.z);
    } else {
        float c = std::cos(p.turn), s = std::sin(p.turn);
        auto turn = [&](const CVector& v) { return CVector{c * v.x - s * v.y, s * v.x + c * v.y, v.z}; };
        *(CVector*)m = turn(pright), *(CVector*)(m + 0x10) = turn(pfwd), *(CVector*)(m + 0x20) = turn(pup);
        *(CVector*)(m + 0x30) = add(bpos, pright, p.offset.x, pfwd, p.offset.y, pup, p.offset.z);
    }
    UpdateRwMatrix(o);
    UpdateRwFrame(o);
    WorldAdd(o);
}

void Place(void* o, const CVector& pos, const float* rot) {
    uint8_t* m = Mat(o);
    if (!m) return;
    WireQuat q{rot[0], rot[1], rot[2], rot[3]};
    float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (n < 1e-4f) q = WireQuat{};
    else q.x /= n, q.y /= n, q.z /= n, q.w /= n;
    vehicles::Axes a = vehicles::ToAxes(q);
    WorldRemove(o);
    *(CVector*)m = a.right, *(CVector*)(m + 0x10) = a.forward, *(CVector*)(m + 0x20) = a.up, *(CVector*)(m + 0x30) = pos;
    UpdateRwMatrix(o);
    UpdateRwFrame(o);
    WorldAdd(o);
}

// our weights of this model within 3 m of `at`; resting: only those on their bench or rack (tied to an object)
std::vector<int> OwnWeights(int model, const CVector& at, bool resting) {
    std::vector<int> out;
    for (int h : game::PoolHandles("_ZN6CPools14ms_pObjectPoolE")) {
        void* o = GetObject(h);
        if (!o || Field<int16_t>(o, 0x32) != model || IsCopy(o)) continue;
        void* on = Field<void*>(o, kAttachedTo);
        CVector p = Pos(o);
        float d = std::sqrt((p.x - at.x) * (p.x - at.x) + (p.y - at.y) * (p.y - at.y) + (p.z - at.z) * (p.z - at.z));
        if (d <= 3.0f && (!resting || IsObject(on))) out.push_back(h);
    }
    return out;
}

// The copy of the other player's bar or dumbbells in its copy's hands and ours on the rack were two of each (the PC's
// 08.11): ours on the rack hides while such a copy shows near it
void HideOwnWeights() {
    std::vector<int> want;
    for (auto& [k, c] : g_copies)
        if (c.shown == 1 && GymWeight(c.p.model) && Alive(c.obj, c.handle))
            for (int h : OwnWeights(c.p.model, Pos(c.obj), true)) want.push_back(h);
    for (int h : want)
        if (void* o = GetObject(h); o && !g_hiddenOwn.count(h) && Visible(o)) {
            Cmd(0x0750).I(h).I(0).Run();  // SET_OBJECT_VISIBLE
            g_hiddenOwn[h] = o;
        }
    for (auto it = g_hiddenOwn.begin(); it != g_hiddenOwn.end();) {
        if (std::find(want.begin(), want.end(), it->first) != want.end()) {
            ++it;
            continue;
        }
        if (Alive(it->second, it->first)) Cmd(0x0750).I(it->first).I(1).Run();
        it = g_hiddenOwn.erase(it);
    }
}

// its own animation, as PLAY_OBJECT_ANIM starts one, once the IFP is in memory (the PC's Animate)
void Animate(Copy& c) {
    void* clump = g_anims ? Field<void*>(c.obj, kClump) : nullptr;
    // A new one, perhaps in the old one's place, or none: its animation again. None is what a door leaves: its LoadScene
    // deletes the model of every object, and FollowArms went on reading the freed one (22.12)
    if (clump != c.animClump || (c.animApplied && !anim::HasAnims(clump))) c.animClump = clump, c.animApplied = nullptr, c.animRev = 0;
    if (!clump) return;  // not built while far from the camera
    if (c.animRev == c.p.animRev) return;
    void* h = nullptr;
    if (c.p.animBlock >= 0 && !(h = anim::Find(c.p.animBlock, c.p.animKey))) return;  // its IFP loads
    if (!anim::ReadyClump(clump)) {  // an atomic: nothing in it moves
        c.animRev = c.p.animRev;
        return;
    }
    if (c.animApplied)
        for (void* a = anim::First(clump); a; a = anim::Next(a))
            if (anim::Hierarchy(a) == c.animApplied && anim::Delta(a) >= 0.0f) anim::FadeOut(a);
    if (void* a = h ? anim::Blend(clump, h, c.p.animFlags, 8.0f) : nullptr) {
        float t = c.p.animTime + (float)(NowMs() - c.recvMs) / 1000.0f, total = anim::Total(h);
        anim::SetTime(a, (c.p.animFlags & anim::F_LOOPED) && total > 0 ? std::fmod(t, total) : std::min(t, total));
    }
    c.animApplied = h;
    c.animRev = c.p.animRev;
    LOGD("Player %d's prop animation %s/%08X", c.from, anim::BlockName(c.p.animBlock), c.p.animKey);
}

// A pool cue goes with the arms of the one who holds it: POOL2 gives its animation its player's time every frame. By
// itself the copy's cue ran through the strike in a second while its owner still pulled it back (22.12). Right after
// Animate alone: animApplied is then on the model the cue has now.
void FollowArms(Copy& c, void* holder) {
    const char* block = c.p.hang == HANG_HELD && c.animApplied && holder ? anim::BlockName(c.p.animBlock) : nullptr;
    if (!block || strcasecmp(block, "POOL")) return;
    static const auto arms = [] {  // by the cue's: POOL_MED_SHOT_O goes with POOL_MED_SHOT
        std::map<uint32_t, uint32_t> k;
        auto key = game::Fn<uint32_t (*)(const char*)>("_ZN7CKeyGen15GetUppercaseKeyEPKc");
        for (const char* m : {"SHORT_START", "MED_START", "LONG_START", "XLONG_START", "SHORT_SHOT", "MED_SHOT", "LONG_SHOT", "XLONG_SHOT"})
            if (std::string name = std::string("POOL_") + m; key) k[key((name + "_O").c_str())] = key(name.c_str());
        return k;
    }();
    auto pair = arms.find(anim::NameKey(c.animApplied));
    void* move = pair != arms.end() ? anim::Find(c.p.animBlock, pair->second) : nullptr;
    void* person = Field<void*>(holder, kClump);
    if (!move || !anim::HasAnims(person)) return;
    void *cue = nullptr, *body = nullptr;
    for (void* a = anim::First(c.animClump); a; a = anim::Next(a))
        if (anim::Hierarchy(a) == c.animApplied && anim::Delta(a) >= 0.0f) cue = a;
    for (void* a = anim::First(person); a; a = anim::Next(a))
        if (anim::Hierarchy(a) == move && anim::Delta(a) >= 0.0f) body = a;
    if (!cue) return;
    anim::Speed(cue) = body ? 0.0f : 1.0f;
    if (body) anim::SetTime(cue, std::clamp(anim::Time(body), 0.0f, anim::Total(c.animApplied)));
}

void Apply(Copy& c) {
    void* holder = c.p.hang == HANG_LOOSE ? nullptr : HolderOf(c);
    if (c.p.hang != HANG_LOOSE && !holder) {  // its person is not here: nor is the thing
        Delete(c);
        return;
    }
    if (!Alive(c.obj, c.handle) && !Create(c, holder)) return;
    void* o = c.obj;
    Field<int8_t>(o, kArea) = holder ? Field<int8_t>(holder, kArea) : c.p.area;
    if (c.p.hang == HANG_ATTACHED) {
        if (Field<void*>(o, kAttachedTo) != holder) {
            if (Field<void*>(o, kAttachedTo)) Detach(c);
            float none[4] = {0, 0, 0, 0};
            CVector off = c.p.offset;
            if (Attach) Attach(o, holder, &off, none);
        }
        // the owner's hang as it is: the attachment takes the quaternion when it has an imaginary part, else the angles
        Field<CVector>(o, kAttachOffset) = c.p.offset;
        Field<CVector>(o, kAttachAngles) = c.p.euler;
        memcpy((uint8_t*)o + kAttachQuat, c.p.rot, sizeof c.p.rot);
    } else {
        if (Field<void*>(o, kAttachedTo)) Detach(c);
        if (c.p.hang == HANG_HELD) {
            InHand(o, holder, c.p);
        } else if (std::sqrt(c.vel.x * c.vel.x + c.vel.y * c.vel.y + c.vel.z * c.vel.z) > 0.1f) {
            float ahead = std::min(0.2f, (float)(NowMs() - c.recvMs) / 1000.0f);
            Place(o, CVector{c.p.offset.x + c.vel.x * ahead, c.p.offset.y + c.vel.y * ahead, c.p.offset.z + c.vel.z * ahead}, c.p.rot);
        } else if (!c.placed) {
            Place(o, c.p.offset, c.p.rot);
            c.placed = true;
        }
    }
    bool show = c.p.visible && (!holder || Visible(holder));
    if (show && c.p.hang == HANG_LOOSE && GymWeight(c.p.model) && !OwnWeights(c.p.model, Pos(o), false).empty())
        show = false;  // put back on the rack: ours is there
    if (c.shown != (int8_t)show) {
        Cmd(0x0750).I(c.handle).I(show ? 1 : 0).Run();  // SET_OBJECT_VISIBLE
        c.shown = (int8_t)show;
    }
    // the targets of a joint range we joined take our shots (the PC's RangeCopy): each hit goes to the owner (OP_HIT)
    bool solid = show && c.p.hang == HANG_LOOSE && rangeJoined && rangeJoined(c.from) && RangeModel(c.p.model);
    if (c.solid != (int8_t)solid) {
        Cmd(0x0382).I(c.handle).I(solid ? 1 : 0).Run();  // SET_OBJECT_COLLISION
        c.solid = (int8_t)solid;
    }
    Field<float>(o, kScale) = c.p.scale;
    Animate(c);
    FollowArms(c, holder);
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    uint16_t id = r.U16();
    if (!r.Ok() || from == net::Net().MyId() || !FindPlayerPed(-1) || op == OP_HIT) return;
    uint32_t k = ((uint32_t)from << 16) | id;
    if (op == OP_GONE) {
        if (auto it = g_copies.find(k); it != g_copies.end()) {
            Delete(it->second);
            g_copies.erase(it);
        }
        return;
    }
    Prop p;
    if (op != OP_STATE || !Read(r, p)) return;
    Copy& c = g_copies[k];
    bool remake = c.obj && c.p.model != p.model;
    uint64_t now = NowMs();
    float dt = (float)(now - c.recvMs) / 1000.0f;
    if (c.obj && c.p.hang == HANG_LOOSE && p.hang == HANG_LOOSE && dt > 0.03f && dt < 0.5f)
        c.vel = {(p.offset.x - c.p.offset.x) / dt, (p.offset.y - c.p.offset.y) / dt, (p.offset.z - c.p.offset.z) / dt};
    else
        c.vel = {};
    c.from = from, c.p = p, c.recvMs = now, c.placed = false;
    if (remake) Delete(c);
}

// our shot at a solid copy (CObject::ObjectDamage from CWeapon::DoBulletImpact and the rest): it breaks in the owner's
// game, and that hides it here (the PC's PropCopyHit)
void (*o_damage)(void*, float, CVector*, CVector*, void*, int) = nullptr;
void HookDamage(void* o, float damage, CVector* at, CVector* dir, void* damager, int weapon) {
    for (auto& [k, c] : g_copies) {
        if (c.obj != o || c.solid != 1) continue;
        if (damager && FindPlayerPed && damager == FindPlayerPed(-1)) {
            Writer w(proto::G_PROP);
            w.U8(OP_HIT), w.U16((uint16_t)k), w.U8(c.from), w.F32(damage), w.U8((uint8_t)weapon);
            net::Net().Send(proto::CH_RELIABLE, w);
        }
        return;
    }
    o_damage(o, damage, at, dir, damager, weapon);
}

void DeleteCopies(int from) {
    for (auto it = g_copies.begin(); it != g_copies.end();) {
        if (from >= 0 && it->second.from != from) {
            ++it;
            continue;
        }
        Delete(it->second);
        it = g_copies.erase(it);
    }
}

}  // namespace

void Install() {
    using game::Fn;
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetObject = Fn<void* (*)(int)>("_ZN6CPools9GetObjectEi");
    GetObjectRef = Fn<int (*)(void*)>("_ZN6CPools12GetObjectRefEP7CObject");
    WorldRemove = Fn<void (*)(void*)>("_ZN6CWorld6RemoveEP7CEntity");
    WorldAdd = Fn<void (*)(void*)>("_ZN6CWorld3AddEP7CEntity");
    UpdateRwMatrix = Fn<void (*)(void*)>("_ZN7CEntity14UpdateRwMatrixEv");
    UpdateRwFrame = Fn<void (*)(void*)>("_ZN7CEntity13UpdateRwFrameEv");
    Attach = Fn<decltype(Attach)>("_ZN9CPhysical20AttachEntityToEntityEP7CEntityP7CVectorP6RtQuat");
    SkinHierarchy = Fn<decltype(SkinHierarchy)>("_Z29GetAnimHierarchyFromSkinClumpP7RpClump");
    HAnimIndex = Fn<decltype(HAnimIndex)>("_Z17RpHAnimIDGetIndexP16RpHAnimHierarchyi");
    HAnimMatrices = Fn<decltype(HAnimMatrices)>("_Z30RpHAnimHierarchyGetMatrixArrayP16RpHAnimHierarchy");
    g_barrier = (const int16_t*)game::Addr("MI_ROADWORKBARRIER1");
    g_anims = anim::Init();
    if (!g_anims) LOGW("props: the animation functions are missing, things carried show no animation of their own");
    if (!FindPlayerPed || !GetPed || !GetObject || !GetObjectRef || !WorldRemove || !WorldAdd || !UpdateRwMatrix || !UpdateRwFrame) {
        LOGE("props: a function of the game is missing, what people carry stays each game's own");
        FindPlayerPed = nullptr;
        return;
    }
    net::Net().SetHandler(proto::G_PROP, Handle);
    game::Hook("_ZN7CObject12ObjectDamageEfP7CVectorS1_P7CEntity11eWeaponType", (void*)HookDamage, (void**)&o_damage);
}

void Update() {
    if (!FindPlayerPed || !net::Net().Online() || !FindPlayerPed(-1)) return;
    if (NowMs() - g_scanMs >= 100) {
        g_scanMs = NowMs();
        Scan();
    }
    for (auto& [k, c] : g_copies) Apply(c);
    HideOwnWeights();
}

void* HeldCopy(uint8_t player) {
    for (auto& [k, c] : g_copies)
        if (c.from == player && c.p.by == BY_PLAYER && c.p.hang == HANG_HELD && Alive(c.obj, c.handle)) return c.obj;
    return nullptr;
}

void OnPeerResync(uint8_t id) {
    g_resend = true;
    DeleteCopies(id);
}

void OnPeerLeave(uint8_t id) { DeleteCopies(id); }

// The world goes: its objects with it (the PC's OnGameShutdown: nothing to touch while the world loads)
void OnWorldGone() {
    g_copies.clear();
    g_owned.clear();
    g_hiddenOwn.clear();
}

void Clear() {
    if (FindPlayerPed && FindPlayerPed(-1)) {
        DeleteCopies(-1);
        HideOwnWeights();  // no copies: ours on the racks show again
    }
    g_copies.clear();
    g_owned.clear();
    g_hiddenOwn.clear();
}

}  // namespace coop::props
