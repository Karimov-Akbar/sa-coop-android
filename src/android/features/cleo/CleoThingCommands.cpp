// The commands about people, vehicles, objects, pickups and models. A thing that is gone answers as nothing would: a script
// asks for it by a number it keeps, and the game's own commands do not look either.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>

#include "features/cleo/CleoThread.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"

namespace coop::cleo {

namespace {

using game::Field;

// CEntity's fields here, then CPhysical's, CPed's and CVehicle's
constexpr int kPlace = 0x8, kTurn = 0x14, kMatrix = 0x18, kSeed = 0x30, kModel = 0x32, kType = 0x5A;
constexpr int kPhysicalFlags = 0x64, kHitCount = 0xE9, kSurface = 0xEA, kHits = 0xF0, kBlow = 0x124, kBlowPlace = 0x13C, kLight = 0x188;
constexpr int kMind = 0x538, kPlayerData = 0x540, kPedMadeBy = 0x548, kState = 0x54C, kMove = 0x550, kPedFade = 0x588, kInCar = 0x585;
constexpr int kHealth = 0x6AC, kMaxHealth = 0x6B0, kPedNeeded = 0x6B8, kPedType = 0x720, kStats = 0x728, kWeapons = 0x730, kSlot = 0x8DC;
constexpr int kTarget = 0x8E0, kPedFire = 0x900, kDiedAt = 0x92C;
constexpr int kHandling = 0x4A8, kFlags = 0x568, kAlarm = 0x59C, kGas = 0x608, kBrake = 0x60C, kCarMadeBy = 0x610, kGear = 0x628, kCarHealth = 0x634;
constexpr int kPulls = 0x640, kPulledBy = 0x638, kCarNeeded = 0x658, kBlownAt = 0x660, kClass = 0x734, kSubclass = 0x738, kCarRadio = 0x247;
constexpr int kMissionThing = 2;

template <typename T>
T Of(const void* thing, int at, T none = {}) {
    return thing ? Field<T>(thing, at) : none;
}
bool Bit(const void* thing, int at, int bit) { return thing && Field<uint8_t>(thing, at) >> bit & 1; }

game::CVector Place(const void* thing) {
    if (!thing) return {};
    const auto* matrix = Field<uint8_t*>(thing, kMatrix);
    return matrix ? Field<game::CVector>(matrix, 0x30) : Field<game::CVector>(thing, kPlace);
}

game::CVector FromThing(const void* thing, const game::CVector& v) {
    if (const void* matrix = Of<void*>(thing, kMatrix)) return Moved(matrix, v);
    game::CVector at = Place(thing);
    float turn = Of<float>(thing, kTurn), c = cosf(turn), s = sinf(turn);
    return {at.x + v.x * c - v.y * s, at.y + v.x * s + v.y * c, at.z + v.z};
}

float Apart2(const game::CVector& a, const game::CVector& b) {
    float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return x * x + y * y + z * z;
}

void OutPlace(Thread& t, const game::CVector& v) {
    for (float f : {v.x, v.y, v.z}) OutF(t, f);
}

// One field of a thing, after the rows of a command's number: from a ped's, a vehicle's or an object's handle
struct FieldOf {
    uint16_t op;
    uint8_t kind;
    char type;  // b a byte, w two, i four bytes, f a float
    int at;
};
constexpr FieldOf kFields[] = {
    {0x0E8E, PED, 'b', kSurface},     {0x0E8F, PED, 'f', kLight},       {0x0E90, VEHICLE, 'b', kSurface}, {0x0E91, VEHICLE, 'f', kLight},
    {0x0EAB, PED, 'i', kState},       {0x0EC8, PED, 'w', kSeed},        {0x0EC9, VEHICLE, 'w', kSeed},    {0x0ECA, OBJECT, 'w', kSeed},
    {0x0ECB, PED, 'i', kMove},        {0x0E12, VEHICLE, 'i', kSubclass}, {0x0D2A, VEHICLE, 'b', kHitCount}, {0x0D2B, PED, 'b', kHitCount},
    {0x0D2C, OBJECT, 'b', kHitCount}, {0x0AB8, VEHICLE, 'b', kGear},
};

void OneField(Thread& t, uint16_t op) {
    const FieldOf& f = *std::find_if(std::begin(kFields), std::end(kFields), [&](const FieldOf& x) { return x.op == op; });
    const void* thing = InThing(t, f.kind);
    int32_t v = !thing ? 0 : f.type == 'b' ? Field<uint8_t>(thing, f.at) : f.type == 'w' ? Field<uint16_t>(thing, f.at) : Field<int32_t>(thing, f.at);
    Out(t, v);
}

const uint8_t* Weapon(const void* ped) {  // the one in its hands: its type, state +4, in the clip +8
    int slot = Of<int8_t>(ped, kSlot, -1);
    return slot >= 0 && slot < 13 ? (const uint8_t*)ped + kWeapons + slot * 0x20 : nullptr;
}

const void* WeaponInfo(int type, int skill) {
    static auto info = game::Fn<void* (*)(int, int8_t)>("_ZN11CWeaponInfo13GetWeaponInfoE11eWeaponTypea");
    return type < 0 || type > 46 || skill < 0 || skill > 3 ? nullptr : info(type, (int8_t)(type >= 22 && type <= 32 ? skill : 1));
}

float MostHealth(const void* ped) {
    static const auto* players = (const uint8_t*)game::Addr("_ZN6CWorld7PlayersE");
    int type = Of<int32_t>(ped, kPedType, 99);
    return type < 2 && players ? (float)players[type * game::kPlayerInfoSize + 0x18B] : Of<float>(ped, kMaxHealth);  // CPlayerInfo::m_nMaxHealth
}

// ---- the things of the pools one after another

bool Busy(const void* thing, int kind, bool passDead) {  // as CLEO passes one by in its search
    if (kind == PED) {
        int state = Field<int32_t>(thing, kState);
        return Field<int32_t>(thing, kPedType) < 2 || (passDead && (state == 54 || state == 55)) || Bit(thing, kPedFade, 3);
    }
    if (kind == VEHICLE) return (passDead && (Field<uint8_t>(thing, kType) >> 3 == 5 || Bit(thing, kFlags + 3, 6))) || Bit(thing, kFlags + 2, 2);
    return Bit(thing, 0x1A6, 6);
}

void InSphere(Thread& t, uint16_t op) {
    int kind = op == 0x0AE1 ? PED : op == 0x0AE2 ? VEHICLE : OBJECT;
    static int after[8] = {};
    game::CVector at = {InF(t), InF(t), InF(t)};
    float r = InF(t);
    bool next = In(t);
    int32_t passDead = kind == OBJECT ? 0 : In(t);
    if (t.ended) return;
    int n = next ? after[kind] : 0;
    void* found = nullptr;
    for (; !found && n < memory::Slots(kind); ++n) {
        void* thing = memory::Slot(kind, n);
        if (!thing || (r < 1000 && Apart2(Place(thing), at) > r * r)) continue;
        if ((kind == PED && passDead == -1) || !Busy(thing, kind, passDead)) found = thing;
    }
    after[kind] = found ? n : 0;
    OutIf(t, memory::HandleOf(found), found);
}

void Next(Thread& t, uint16_t op) {
    int kind = op == 0x0EA7 ? PED : op == 0x0EA8 ? VEHICLE : OBJECT;
    int32_t from = std::max(In(t), 0), n = from;
    void* found = nullptr;
    for (; !found && n < memory::Slots(kind); ++n) found = memory::Slot(kind, n);
    Out(t, found ? n : from);
    OutIf(t, memory::HandleOf(found), found);
}

void Closest(Thread& t, uint16_t) {  // the nearest of what the person sees, none of a mission's
    const void* ped = InThing(t, PED);
    const auto* mind = Of<uint8_t*>(ped, kMind);
    void *car = nullptr, *other = nullptr;
    for (int i = 0; mind && i < 16; ++i) {  // CEntityScanner: 16 of them from 0x10 on
        void* v = Field<void*>(mind, 0x190 + 0x10 + i * 8);
        if (!car && v && Field<uint8_t>(v, kCarMadeBy) != kMissionThing && !Bit(v, kFlags + 2, 2)) car = v;
        void* p = Field<void*>(mind, 0x228 + 0x10 + i * 8);
        if (!other && p && p != ped && !Bit(p, kPedFade, 3)) other = p;
    }
    Out(t, memory::HandleOf(car));
    Out(t, memory::HandleOf(other));
}

void Cop(Thread& t, uint16_t op) {
    static auto sees = game::Fn<bool (*)(void*, void*, bool)>("_ZN4CPed22OurPedCanSeeThisEntityEP7CEntityb");
    void* near = op == 0x0EA5 ? InThing(t, PED) : nullptr;
    game::CVector at = near ? Place(near) : game::CVector{};
    if (op == 0x0EA6) at = {InF(t), InF(t), InF(t)};
    float r = InF(t);
    bool alive = In(t), inCar = In(t), onFoot = In(t), seen = op == 0x0EA5 && In(t);
    void* found = nullptr;
    float best = r >= 1000 ? 1e12f : r * r;
    for (int i = 0; !t.ended && (near || op == 0x0EA6) && i < memory::Slots(PED); ++i) {
        void* p = memory::Slot(PED, i);
        if (!p || p == near || (alive && Field<float>(p, kHealth) <= 0)) continue;
        int model = Field<int16_t>(p, kModel);
        if (Field<int32_t>(p, kPedType) != 6 && !(model >= 280 && model <= 288)) continue;
        if (inCar != onFoot && Bit(p, kInCar, 0) != inCar) continue;
        float d = Apart2(Place(p), at);
        if (d > best || (seen && !(sees && sees(p, near, false)))) continue;
        found = p, best = d;
    }
    OutIf(t, memory::HandleOf(found), found);
}

// ---- how far apart

void Near(Thread& t, uint16_t op) {
    // the kinds of the two, 0 for a place
    static constexpr struct {
        uint8_t a, b;
    } kPairs[] = {{PED, PED}, {PED, VEHICLE}, {PED, OBJECT}, {VEHICLE, OBJECT}, {VEHICLE, VEHICLE}, {OBJECT, OBJECT}, {PED, 0}, {VEHICLE, 0}, {OBJECT, 0}};
    auto pair = kPairs[op - 0x0EE4];
    const void *a = InThing(t, pair.a), *b = pair.b ? InThing(t, pair.b) : nullptr;
    game::CVector to = pair.b ? Place(b) : game::CVector{InF(t), InF(t), InF(t)};
    float r = InF(t);
    If(t, a && (b || !pair.b) && Apart2(Place(a), to) <= r * r);
}

// ---- variables of a script's own for one thing (INIT_EXTENDED_CHAR_VARS)

struct Own {
    int kind;
    int32_t handle;
    std::string of;  // the name the script gave them; AUTO: this thread's
    auto operator<=>(const Own&) const = default;
};
std::map<Own, std::vector<int32_t>> g_own;

void OwnOf(Thread& t, uint16_t op) {
    int n = op - 0x0E14, kind = n < 3 ? PED : n < 6 ? VEHICLE : OBJECT;
    const void* thing = InThing(t, kind);
    Own key{kind, memory::HandleOf(thing), InText(t)};
    for (char& c : key.of) c = (char)toupper((unsigned char)c);
    if (key.of == "AUTO") key.of += std::to_string(t.id);
    int32_t number = In(t);
    auto it = g_own.find(key);
    std::vector<int32_t>* own = thing && it != g_own.end() ? &it->second : nullptr;
    if (n % 3 == 0) {
        bool made = thing && !t.ended && number > 0 && number <= 1000 && (own || g_own.size() < 5000);
        if (made) g_own[key].assign((size_t)number, 0);
        return If(t, made);
    }
    bool has = own && number > 0 && (size_t)number <= own->size();
    if (n % 3 == 1) {
        int32_t v = In(t);
        if (has && !t.ended) (*own)[(size_t)number - 1] = v;
        return If(t, has);
    }
    OutIf(t, has ? (*own)[(size_t)number - 1] : 0, has);
}

// ---- what a person does

int TaskType(void* task) { return task ? (*(int (***)(void*))task)[5](task) : -1; }  // CTask::GetTaskType

void* Task(const void* ped, int type) {
    static auto find = game::Fn<void* (*)(void*, int)>("_ZNK16CPedIntelligence14FindTaskByTypeEi");
    void* mind = Of<void*>(ped, kMind);
    return mind && find ? find(mind, type) : nullptr;
}

void Doing(Thread& t, uint16_t op) {
    const void* ped = InThing(t, PED);
    auto any = [&](std::initializer_list<int> types) { return std::any_of(types.begin(), types.end(), [&](int type) { return Task(ped, type) != nullptr; }); };
    bool yes = false;
    switch (op) {
        case 0x0E42: yes = Task(ped, In(t)); break;
        case 0x0E46: yes = any({1017}); break;                      // TASK_SIMPLE_USE_GUN
        case 0x0E47: yes = any({1016}); break;                      // TASK_SIMPLE_FIGHT
        case 0x0E48: yes = any({208, 209}); break;                  // TASK_COMPLEX_FALL_AND_GET_UP, FALL_AND_STAY_DOWN
        case 0x0E49: yes = any({700, 701}); break;                  // TASK_COMPLEX_ENTER_CAR_AS_PASSENGER, AS_DRIVER
        case 0x0E4A: yes = any({704, 714, 716}); break;             // TASK_COMPLEX_LEAVE_CAR, ANY_CAR, BOAT
        case 0x0E4B: In(t); yes = !ped || any({401}); break;        // TASK_SIMPLE_NAMED_ANIM: a script's animation
        case 0x0E4C: {
            // the root of what it does now, as CLEO+ sorts them: a walk, a drive, a stand, a chat are nothing important
            static const std::set<int> idle = {912, 709, 725, 711, 401, 917, 1201, 1207, 1216, 907, 0, 1, 203, 421, 1214, 1215, 417, 418, 508, 514, 510, 919, 509, 256};
            static const std::set<int> flees = {927, 909, 908, 910, 911};
            static auto active = game::Fn<void* (*)(void*)>("_ZNK12CTaskManager13GetActiveTaskEv");
            int mode = In(t);
            auto* mind = Of<uint8_t*>(ped, kMind);
            int root = mind && active ? TaskType(active(mind + 8)) : -1;
            yes = !ped || (root >= 0 && !idle.count(root) && !(flees.count(root) && Field<int32_t>(ped, kMove) <= 4)) || (mode > 0 && any({401}));
            break;
        }
    }
    If(t, yes);
}

void Clear(Thread& t, uint16_t op) {
    static auto clear = game::Fn<void (*)(void*, bool, bool)>("_ZN16CPedIntelligence10ClearTasksEbb");
    void* mind = Of<void*>(InThing(t, PED), kMind);
    if (mind && clear) clear(mind, op == 0x0E96, op == 0x0E97);
}

// ---- pickups: CPickup of 0x24 bytes: its place in eighths 0x14, model 0x1C, the number of this one 0x1E, type 0x20

constexpr int kPickups = 620;
uint8_t* Pickup(int32_t ref) {
    static auto* first = (uint8_t*)game::Addr("_ZN8CPickups8aPickUpsE");
    int i = ref & 0xFFFF;
    return first && ref != -1 && i < kPickups && Field<uint16_t>(first + i * 0x24, 0x1E) == (uint32_t)ref >> 16 ? first + i * 0x24 : nullptr;
}

void PickupAt(Thread& t, uint16_t) {
    static auto* first = (uint8_t*)game::Addr("_ZN8CPickups8aPickUpsE");
    game::CVector at = {InF(t), InF(t), InF(t)};
    bool available = In(t);
    int32_t found = 0;
    for (int i = 0; first && !found && i < kPickups; ++i) {
        const uint8_t* p = first + i * 0x24;
        const auto* place = &Field<int16_t>(p, 0x14);
        if (Apart2({place[0] / 8.0f, place[1] / 8.0f, place[2] / 8.0f}, at) < 0.25f && (!available || Field<uint8_t>(p, 0x20)))
            found = i | Field<uint16_t>(p, 0x1E) << 16;
    }
    OutIf(t, found, found);
}

// ---- a line through the world: CColPoint: its place 0, its slant 0x10, surfaces 0x20 and 0x23, their light after each, depth 0x28

void Line(Thread& t, uint16_t) {
    static auto cast = game::Fn<bool (*)(const game::CVector&, const game::CVector&, void*, void*&, bool, bool, bool, bool, bool, bool, bool, bool)>(
        "_ZN6CWorld18ProcessLineOfSightERK7CVectorS2_R9CColPointRP7CEntitybbbbbbbb");
    static auto** ignored = (void**)game::Addr("_ZN6CWorld13pIgnoreEntityE");
    game::CVector a = {InF(t), InF(t), InF(t)}, b = {InF(t), InF(t), InF(t)};
    bool f[8];
    for (bool& x : f) x = In(t);
    void* ignore = memory::Thing((uint32_t)In(t));
    auto to = (uint32_t)In(t);
    alignas(8) uint8_t point[0x40] = {};
    void* hit = nullptr;
    bool yes = false;
    auto inWorld = [](const game::CVector& v) { return fabsf(v.x) < 10000 && fabsf(v.y) < 10000 && fabsf(v.z) < 10000; };  // the game goes over every sector of the way
    if (!t.ended && cast && ignored && inWorld(a) && inWorld(b)) {
        *ignored = ignore;
        yes = cast(a, b, point, hit, f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]);
        *ignored = nullptr;
    }
    if (uint8_t* kept = to ? memory::At(to, 0x2C, true) : nullptr) memcpy(kept, point, 0x2C);
    OutPlace(t, yes ? Field<game::CVector>(point, 0) : game::CVector{});
    Out(t, (int32_t)(yes ? memory::OfThing(hit) : 0));
    If(t, yes);
}

uint32_t Read(uint32_t address, int size) {
    int32_t v = 0;
    memory::Read(address, size, v);
    return (uint32_t)v;
}

// Numbers at an address the script holds: a weapon's facts, a colpoint
struct At {
    uint16_t op;
    uint8_t bytes, count, first, second;
};
constexpr At kAt[] = {{0x0E85, 4, 2, 0x0C, 0x10}, {0x0E86, 4, 1, 0x18, 0}, {0x0E87, 4, 1, 0x1C, 0}, {0x0E88, 2, 1, 0x20, 0},
                      {0x0E89, 4, 1, 0x00, 0},    {0x0E8A, 4, 1, 0x14, 0}, {0x0D3C, 1, 1, 0x23, 0}, {0x0D3D, 1, 1, 0x25, 0}, {0x0D3E, 4, 1, 0x28, 0}};

void ReadAt(Thread& t, uint16_t op) {
    const At& a = *std::find_if(std::begin(kAt), std::end(kAt), [&](const At& x) { return x.op == op; });
    auto address = (uint32_t)In(t);
    for (int i = 0; i < a.count; ++i) Out(t, (int32_t)Read(address + (i ? a.second : a.first), a.bytes));
}

const uint8_t* ModelInfo(int32_t model) {
    static auto** infos = (uint8_t**)game::Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    return infos && game::ModelExists(model) ? infos[model] : nullptr;
}

void Dummy(Thread& t, uint16_t op) {  // a place of a vehicle's model: its lamps, its seats, its exhaust
    const void* car = InThing(t, VEHICLE);
    int32_t n = In(t);
    bool world = In(t), mirror = In(t);
    const uint8_t* info = car ? ModelInfo(Field<int16_t>(car, kModel)) : nullptr;
    const auto* places = Of<game::CVector*>(info, 0x90);  // CVehicleModelInfo::m_pVehicleStruct begins with its 15 places
    bool has = places && n >= 0 && n < 15;
    game::CVector v = has ? places[n] : game::CVector{};
    bool any = v.x != 0 || v.y != 0 || v.z != 0;
    if (mirror) v.x = -v.x;
    if (world && has) v = FromThing(car, v);
    OutPlace(t, v);
    If(t, op == 0x0D5F ? has : any);
}

void Make(Thread& t, uint16_t) {  // CREATE_OBJECT_NO_SAVE: a command of the mod's own makes it, and what those make no save keeps
    int32_t model = In(t);
    game::CVector at = {InF(t), InF(t), InF(t)};
    bool offset = In(t), ground = In(t);
    static auto floor = game::Fn<float (*)(float, float)>("_ZN6CWorld19FindGroundZForCoordEff");
    int32_t made = -1;
    if (!t.ended && (model < 0 || game::ModelLoaded(model)) && game::PoolRoom("_ZN6CPools14ms_pObjectPoolE", game::kKeepObjects)) {
        if (ground && floor) at.z = floor(at.x, at.y);
        game::Cmd(offset ? 0x0107 : 0x029B).I(model).F(at.x).F(at.y).F(at.z).Out(&made).Run();
    }
    Out(t, made);
}

}  // namespace

void* InThing(Thread& t, int kind) {
    int32_t v = In(t);
    if (t.ended) return nullptr;
    void* thing = memory::Thing((uint32_t)v, kind);
    return thing ? thing : memory::OfHandle(kind, v);
}

void ForgetThings() { g_own.clear(); }

void ThingsFrame() {
    static uint32_t looked = 0;
    if (g_own.empty() || Now() - looked < 1000) return;
    looked = Now();
    std::erase_if(g_own, [](const auto& own) { return !memory::OfHandle(own.first.kind, own.first.handle); });
}

void AddThings() {
    // handles and structures
    auto address = [](Thread& t, uint16_t op) { Out(t, (int32_t)memory::OfThing(InThing(t, op == 0x0A96 ? PED : op == 0x0A97 ? VEHICLE : OBJECT))); };
    for (uint16_t op = 0x0A96; op <= 0x0A98; ++op) Add(op, address);
    auto handle = [](Thread& t, uint16_t op) { Out(t, memory::HandleOf(memory::Thing((uint32_t)In(t), op == 0x0AEA ? PED : op == 0x0AEB ? VEHICLE : OBJECT))); };
    for (uint16_t op = 0x0AEA; op <= 0x0AEC; ++op) Add(op, handle);
    for (const FieldOf& f : kFields) Add(f.op, OneField);
    for (const At& a : kAt) Add(a.op, ReadAt);
    Add(0x0E13, [](Thread& t, uint16_t) {
        int type = Of<uint8_t>(memory::Thing((uint32_t)In(t)), kType) & 7;
        Out(t, type == BUILDING ? 1 : type == OBJECT ? 2 : type == PED ? 3 : type == VEHICLE ? 4 : 0);
    });
    Add(0x0D1B, [](Thread& t, uint16_t) {
        Out(t, Of<uint8_t>(memory::Thing((uint32_t)In(t)), kType) & 7);
        Out(t, 0);
    });
    Add(0x0EEE, [](Thread& t, uint16_t) { OutPlace(t, Place(memory::Thing((uint32_t)In(t)))); });
    Add(0x0EEF, [](Thread& t, uint16_t) {
        const void* thing = memory::Thing((uint32_t)In(t));
        const auto* matrix = Of<float*>(thing, kMatrix);
        OutF(t, matrix ? atan2f(-matrix[4], matrix[5]) : Of<float>(thing, kTurn));
    });
    Add(0x0EED, [](Thread& t, uint16_t) {
        const void *a = memory::Thing((uint32_t)In(t)), *b = memory::Thing((uint32_t)In(t));
        float r = InF(t);
        If(t, a && b && Apart2(Place(a), Place(b)) <= r * r);
    });
    for (uint16_t op = 0x0EE4; op <= 0x0EEC; ++op) Add(op, Near);
    for (uint16_t op = 0x0E14; op <= 0x0E1C; ++op) Add(op, OwnOf);
    auto simple = [](Thread& t, uint16_t op) {
        void* thing = InThing(t, op == 0x0E32 ? PED : VEHICLE);
        game::CVector at = {InF(t), InF(t), InF(t)};
        if (!thing || t.ended) return;
        auto* matrix = Field<uint8_t*>(thing, kMatrix);
        (matrix ? Field<game::CVector>(matrix, 0x30) : Field<game::CVector>(thing, kPlace)) = at;
    };
    Add(0x0E32, simple);
    Add(0x0EB4, simple);
    auto hits = [](Thread& t, uint16_t op) {
        const void* thing = InThing(t, op == 0x0D34 ? VEHICLE : op == 0x0D35 ? PED : OBJECT);
        int n = Of<uint8_t>(thing, kHitCount);
        for (int i = 0; i < 6; ++i) Out(t, (int32_t)(i < n ? memory::OfThing(Field<void*>(thing, kHits + i * 8)) : 0));
    };
    for (uint16_t op = 0x0D34; op <= 0x0D36; ++op) Add(op, hits);
    auto proofs = [](Thread& t, uint16_t op) {
        const void* thing = InThing(t, op == 0x0EAC ? PED : op == 0x0EAD ? VEHICLE : OBJECT);
        for (int bit : {2, 3, 7, 4, 5}) Out(t, Bit(thing, kPhysicalFlags + 2, bit));  // bullets, fire, explosions, blows, fists
    };
    for (uint16_t op = 0x0EAC; op <= 0x0EAE; ++op) Add(op, proofs);
    auto air = [](Thread& t, uint16_t op) {
        const void* thing = InThing(t, op == 0x0E92 ? PED : op == 0x0E93 ? VEHICLE : OBJECT);
        If(t, thing && !(Field<uint8_t>(thing, kPhysicalFlags + 1) & 3));  // in the water, on something solid
    };
    for (uint16_t op = 0x0E92; op <= 0x0E94; ++op) Add(op, air);
    auto mission = [](Thread& t, uint16_t op) {
        int kind = op <= 0x0E09 ? VEHICLE : op <= 0x0E0B ? PED : OBJECT;
        void* thing = InThing(t, kind);
        int at = kind == VEHICLE ? kCarMadeBy : kind == PED ? kPedMadeBy : 0x1A0;  // CObject::m_nObjectType: 2 and 6 a mission's
        if (op % 2 == 0) return If(t, thing && (Field<uint8_t>(thing, at) == kMissionThing || (kind == OBJECT && Field<uint8_t>(thing, at) == 6)));
        if (thing) Field<uint8_t>(thing, at) = kMissionThing;
    };
    for (uint16_t op = 0x0E08; op <= 0x0E0D; ++op) Add(op, mission);
    for (uint16_t op = 0x0AE1; op <= 0x0AE3; ++op) Add(op, InSphere);
    for (uint16_t op = 0x0EA7; op <= 0x0EA9; ++op) Add(op, Next);

    // people
    Add(0x0AB5, Closest);
    Add(0x0AD2, [](Thread& t, uint16_t) {
        static auto player = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
        int32_t n = In(t);
        void* target = n >= 0 && n < 2 && player ? Of<void*>(player(n), kTarget) : nullptr;
        bool person = target && (Field<uint8_t>(target, kType) & 7) == PED;
        OutIf(t, person ? memory::HandleOf(target) : 0, person);
    });
    Add(0x0D39, [](Thread& t, uint16_t) { OutF(t, MostHealth(InThing(t, PED))); });
    Add(0x0E5C, [](Thread& t, uint16_t) {
        const void* ped = InThing(t, PED);
        float most = MostHealth(ped);
        OutF(t, most > 0 ? Of<float>(ped, kHealth) / most * 100 : 0);
    });
    Add(0x0E8B, [](Thread& t, uint16_t) { Out(t, Of<int32_t>(Weapon(InThing(t, PED)), 4)); });
    Add(0x0E8C, [](Thread& t, uint16_t) { Out(t, Of<int32_t>(Weapon(InThing(t, PED)), 8)); });
    Add(0x0E26, [](Thread& t, uint16_t) {
        const void* info = WeaponInfo(In(t), 1);
        int32_t type = In(t);
        If(t, info && Field<int32_t>(info, 0) == type);
    });
    Add(0x0E83, [](Thread& t, uint16_t) {
        static auto skill = game::Fn<int8_t (*)(void*, int)>("_ZN4CPed14GetWeaponSkillE11eWeaponType");
        void* ped = InThing(t, PED);
        const uint8_t* weapon = Weapon(ped);
        int type = Of<int32_t>(weapon, 0, -1);
        uint32_t at = memory::OfRecord(memory::WEAPON_INFO, WeaponInfo(type, weapon && skill ? skill(ped, type) : 1));
        OutIf(t, (int32_t)at, at);
    });
    Add(0x0E84, [](Thread& t, uint16_t) {
        int32_t type = In(t), skill = In(t);
        uint32_t at = memory::OfRecord(memory::WEAPON_INFO, WeaponInfo(type, skill));
        OutIf(t, (int32_t)at, at);
    });
    Add(0x0EA4, [](Thread& t, uint16_t) { If(t, Of<void*>(InThing(t, PED), kPedFire)); });
    Add(0x0EA5, Cop);
    Add(0x0EA6, Cop);
    Add(0x0EAA, [](Thread& t, uint16_t) {
        if (void* ped = InThing(t, PED)) Field<int32_t>(ped, kState) = 63;  // PEDSTATE_ARRESTED
    });
    Add(0x0EAF, [](Thread& t, uint16_t) { If(t, Bit(Of<void*>(InThing(t, PED), kPlayerData), 0x49, 4)); });
    Add(0x0EB1, [](Thread& t, uint16_t) { Out(t, Of<int32_t>(Of<void*>(InThing(t, PED), kStats), 0)); });
    Add(0x0EFA, [](Thread& t, uint16_t) { Out(t, Of<int8_t>(Of<void*>(InThing(t, PED), kStats), 0x24)); });
    auto needed = [](Thread& t, uint16_t op) {
        void* thing = InThing(t, op == 0x0ECC ? PED : VEHICLE);
        uint32_t until = Now() + (uint32_t)std::max(In(t), 0);
        if (thing && !t.ended) Field<uint32_t>(thing, op == 0x0ECC ? kPedNeeded : kCarNeeded) = std::max(until, Field<uint32_t>(thing, op == 0x0ECC ? kPedNeeded : kCarNeeded));
    };
    Add(0x0ECC, needed);
    Add(0x0ECD, needed);
    Add(0x0ECE, [](Thread& t, uint16_t) {
        const void* ped = InThing(t, PED);
        int state = Of<int32_t>(ped, kState);
        Out(t, state == 54 || state == 55 ? (int32_t)(Now() - Field<uint32_t>(ped, kDiedAt)) : -1);
    });
    Add(0x0ECF, [](Thread& t, uint16_t) {
        const void* car = InThing(t, VEHICLE);
        Out(t, car && Field<float>(car, kCarHealth) <= 0 ? (int32_t)(Now() - Field<uint32_t>(car, kBlownAt)) : -1);
    });
    Add(0x0E42, Doing);
    for (uint16_t op = 0x0E46; op <= 0x0E4C; ++op) Add(op, Doing);
    Add(0x0E43, [](Thread& t, uint16_t) {
        const void* ped = InThing(t, PED);
        bool has = Task(ped, In(t));
        OutIf(t, has ? (int32_t)memory::kSomething : 0, has);
    });
    Add(0x0E44, [](Thread& t, uint16_t) {
        In(t);
        OutIf(t, -1, false);
    });
    Add(0x0EFF, [](Thread& t, uint16_t) {
        static auto simplest = game::Fn<void* (*)(void*)>("_ZNK12CTaskManager21GetSimplestActiveTaskEv");
        auto* mind = Of<uint8_t*>(InThing(t, PED), kMind);
        void* task = mind && simplest ? simplest(mind + 8) : nullptr;
        Out(t, TaskType(task));
        OutIf(t, task ? (int32_t)memory::kSomething : -1, task);
    });
    Add(0x0E96, Clear);
    Add(0x0E97, Clear);

    // vehicles
    Add(0x0AB7, [](Thread& t, uint16_t) { Out(t, Of<uint8_t>(Of<void*>(InThing(t, VEHICLE), kHandling), 118)); });
    Add(0x0ABD, [](Thread& t, uint16_t) { If(t, Bit(InThing(t, VEHICLE), kFlags + 5, 7)); });
    Add(0x0ABE, [](Thread& t, uint16_t) { If(t, Bit(InThing(t, VEHICLE), kFlags, 4)); });
    Add(0x0ABF, [](Thread& t, uint16_t) {
        void* car = InThing(t, VEHICLE);
        bool on = In(t);
        if (car && !t.ended) Field<uint8_t>(car, kFlags) = (uint8_t)((Field<uint8_t>(car, kFlags) & ~0x10) | (on ? 0x10 : 0));
    });
    Add(0x0ADB, [](Thread& t, uint16_t) {  // the key of the name's text
        const uint8_t* info = ModelInfo(In(t));
        OutText(t, info ? std::string((const char*)info + 0x62, strnlen((const char*)info + 0x62, 8)) : "");
    });
    auto radio = [](Thread& t, uint16_t op) {
        const void* car = op == 0x0CD0 ? InThing(t, VEHICLE) : memory::Thing((uint32_t)In(t), VEHICLE);
        If(t, car && Field<uint8_t>(car, kCarRadio) == 0);
    };
    Add(0x0CD0, radio);
    Add(0x0CD1, radio);
    Add(0x0E00, [](Thread& t, uint16_t) {
        const void* car = InThing(t, VEHICLE);
        uint16_t alarm = Of<uint16_t>(car, kAlarm);
        Out(t, !car ? -1 : !alarm ? 0 : alarm == 0xFFFF ? 1 : 2);
    });
    Add(0x0E61, [](Thread& t, uint16_t) {
        void* car = InThing(t, VEHICLE);
        int32_t mode = In(t);
        if (car && !t.ended && mode >= 0 && mode <= 2) Field<uint16_t>(car, kAlarm) = mode == 0 ? 0 : mode == 1 ? 0xFFFF : 0xFFFE;
    });
    auto towed = [](Thread& t, uint16_t op) {
        int32_t other = memory::HandleOf(Of<void*>(InThing(t, VEHICLE), op == 0x0E59 ? kPulls : kPulledBy));
        OutIf(t, other, other != -1);
    };
    Add(0x0E59, towed);
    Add(0x0E5A, towed);
    Add(0x0E5B, Dummy);
    Add(0x0D5F, Dummy);
    Add(0x0D5E, [](Thread& t, uint16_t) {
        const void* car = InThing(t, VEHICLE);
        Out(t, Of<int32_t>(car, kClass));
        Out(t, Of<int32_t>(car, kSubclass));
    });
    Add(0x0E65, [](Thread& t, uint16_t) {
        float blow = Of<float>(InThing(t, VEHICLE), kBlow);
        OutF(t, blow);
        If(t, blow > 0);
    });
    Add(0x0E66, [](Thread& t, uint16_t) { OutPlace(t, Of<game::CVector>(InThing(t, VEHICLE), kBlowPlace)); });
    Add(0x0EF5, [](Thread& t, uint16_t) { If(t, Bit(InThing(t, VEHICLE), kFlags + 2, 1)); });
    Add(0x0EF6, [](Thread& t, uint16_t) {
        void* car = InThing(t, VEHICLE);
        bool own = In(t);
        if (car && !t.ended) Field<uint8_t>(car, kFlags + 2) = (uint8_t)((Field<uint8_t>(car, kFlags + 2) & ~2) | (own ? 2 : 0));
    });
    Add(0x0EF9, [](Thread& t, uint16_t) { Out(t, Of<uint8_t>(Of<void*>(InThing(t, VEHICLE), kHandling), 222)); });
    Add(0x0EFB, [](Thread& t, uint16_t) { If(t, Bit(Of<void*>(InThing(t, VEHICLE), kHandling), 205, 3)); });
    Add(0x0EFC, [](Thread& t, uint16_t) { Out(t, Of<int32_t>(Of<void*>(InThing(t, VEHICLE), kHandling), 216)); });
    Add(0x0EFD, [](Thread& t, uint16_t) {
        const void* car = InThing(t, VEHICLE);
        OutF(t, Of<float>(car, kGas));
        OutF(t, Of<float>(car, kBrake));
    });

    // the map's target: its blip's number, in the radar's traces of 48 bytes
    Add(0x0AB6, [](Thread& t, uint16_t) {
        static auto* menu = (uint8_t*)game::Addr("gMobileMenu");
        static auto* blips = (uint8_t*)game::Addr("_ZN6CRadar13ms_RadarTraceE");
        static auto floor = game::Fn<float (*)(float, float)>("_ZN6CWorld19FindGroundZForCoordEff");
        int32_t blip = menu && blips ? Field<int32_t>(menu, 0x68) : 0, n = blip & 0xFFFF;
        bool has = blip && n < 250;
        game::CVector at = {};
        if (has) at = {Field<float>(blips + n * 48, 8), Field<float>(blips + n * 48, 12), 0};
        if (has && floor) at.z = floor(at.x, at.y);
        OutPlace(t, at);
        If(t, has);
    });

    // pickups
    Add(0x0E33, PickupAt);
    Add(0x0E34, [](Thread& t, uint16_t) {
        const uint8_t* p = Pickup(In(t));
        OutIf(t, Of<int16_t>(p, 0x1C, -1), p);
    });
    Add(0x0E38, [](Thread& t, uint16_t) {
        bool has = Pickup(In(t));
        OutIf(t, has ? (int32_t)memory::kSomething : 0, has);
    });
    Add(0x0E39, [](Thread& t, uint16_t) {
        const uint8_t* p = Pickup(In(t));
        OutIf(t, p ? p[0x20] : -1, p);
    });

    // the world's walls
    Add(0x0D3A, Line);
    auto vector = [](Thread& t, uint16_t op) {
        uint32_t at = (uint32_t)In(t) + (op == 0x0D3B ? 0x10 : 0);
        for (uint32_t i = 0; i < 3; ++i) Out(t, (int32_t)Read(at + i * 4, 4));
    };
    Add(0x0D3B, vector);
    Add(0x0EE1, vector);
    Add(0x0E6B, [](Thread& t, uint16_t) {  // the light of day in the low half, of night in the high one
        uint32_t light = Read((uint32_t)In(t) + 0x25, 1);
        Out(t, (int32_t)(In(t) ? light >> 4 : light & 15));
    });

    // models
    Add(0x0E7F, [](Thread& t, uint16_t) {
        int32_t model = In(t);
        Out(t, ModelInfo(model) ? game::ModelType(model) : -1);
    });
    Add(0x0D47, [](Thread& t, uint16_t) {
        const uint8_t* info = ModelInfo(In(t));
        OutIf(t, Of<int16_t>(info, 0x24, -1), info);
    });
    Add(0x0D48, [](Thread& t, uint16_t) {
        const uint8_t* info = ModelInfo(In(t));
        OutIf(t, Of<int32_t>(info, 8, -1), info);
    });
    Add(0x0EBA, [](Thread& t, uint16_t) {
        int32_t model = In(t);
        const uint8_t* info = ModelInfo(model);
        if (info && game::ModelType(model) != 7) info = nullptr;
        Out(t, Of<int32_t>(info, 84, -1));
        OutIf(t, Of<int32_t>(info, 88, -1), info);
    });
    Add(0x0E98, [](Thread& t, uint16_t) {
        static auto ask = game::Fn<void (*)(int, int)>("_ZN10CStreaming12RequestModelEii");
        int32_t model = In(t);
        if (!t.ended && ModelInfo(model)) ask(model, 0x1C);  // in memory, a mission's, before the others
    });
    Add(0x0E99, [](Thread&, uint16_t) { game::Cmd(0x038B).Run(); });
    Add(0x0E9C, [](Thread& t, uint16_t) {
        static auto find = game::Fn<void* (*)(const char*, int*)>("_ZN10CModelInfo12GetModelInfoEPKcPi");
        std::string name = InText(t);
        int id = -1;
        bool has = !t.ended && !name.empty() && find && find(name.c_str(), &id);
        OutIf(t, has ? id : -1, has && id > -1);
    });
    Add(0x0E9E, [](Thread& t, uint16_t) {
        int32_t from = In(t), to = In(t), found = -1;
        for (int32_t m = std::max(from, 0); found < 0 && m <= std::min(to, 19999); ++m)
            if (!ModelInfo(m)) found = m;
        OutIf(t, found, found >= 0);
    });
    Add(0x0E01, Make);
}

}  // namespace coop::cleo
