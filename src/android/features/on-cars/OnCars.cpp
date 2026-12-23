#include "features/on-cars/OnCars.h"

#include <cmath>
#include <set>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/net/Session.h"

namespace coop::oncars {

bool (*missionSending)() = nullptr;
void (*hostAttached)(bool, uint16_t, float, float, float, int, float, int) = nullptr;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

// a player on a vehicle with no seat for him, not a gunner; hidden inside a plane or a helicopter; seated on a seat of the
// model or on a bench (its pose: players::SetSeatPose)
enum : uint8_t { ATTACH_ABOARD = 1, ATTACH_HIDDEN = 2, ATTACH_SEATED = 4, ATTACH_BENCH = 8 };
constexpr uint16_t kOnTrain = 0xFFFF;  // a train is no shared vehicle: each game has its own
// the mobile CPed: m_pAttachedTo 0x150 (CPed::DettachPedFromEntity clears it), m_nPedType 0x720, bInVehicle bit 0 of
// 0x585 with m_pVehicle 0x708; CEntity's type in the low 3 bits of 0x5A (2 a vehicle)
constexpr int kAttachedTo = 0x150, kPedType = 0x720, kFlags1 = 0x585, kPedVehicle = 0x708, kTypeStatus = 0x5A;
// On a fire truck's ladder: below -900 m CPed::PositionAttachedPed (0x590E9C) takes the ladder's frame (0x8A8, a 544 alone)
// for the vehicle and adds 1000 back ("End of the Line": -1000.16 and -999.25). The 40 m limit dropped Sweet's word there
// (20.12). On a vehicle without the frame the person would stand 1000 m below it.
bool OnLadder(const CVector& offset) { return offset.z < -900.0f; }
bool HasLadder(void* v) { return Field<int16_t>(v, 0x32) == 544 && Field<void*>(v, 0x8A8); }

struct OnCar {
    bool on = false;
    uint8_t kind = 0;  // 2 a person of the network, 3 a player
    uint16_t id = 0, car = 0;
    CVector offset{};
    int32_t heading = 0, weapon = 0;
    float range = 0.0f;
    uint8_t flags = 0;
    uint64_t until = 0;
};
std::vector<OnCar> g_wait;  // the others' word, waiting for the copies

// ours, tied on before the person or the car was known to the others: sent once both are (the PC's HostOnCarUpdate)
struct Unsent {
    int ped;
    void* entity;
    CVector offset;
    uint16_t heading;
    float range;
    int weapon;
};
std::vector<Unsent> g_unsent;
bool g_applying = false;  // our own ATTACH of another game's person: not ours to tell

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;

int PersonHandle(uint8_t kind, uint16_t id) {
    if (kind == 2) return peds::HandleOf(id);
    if (kind == 3 && id != net::Net().MyId()) return players::HandleOf((uint8_t)id);
    return -1;
}

// a vehicle's gun: the attachment gives it with its model in memory or not, and the model brings the gun's animations
// (the PC's 05.11: a crash 25 ms after going on the helicopter of "The Da Nang Thang", the minigun's group not loaded)
bool GunReady(int weapon) {
    int model = -1;
    if (weapon > 0) Cmd(0x0781).I(weapon).Out(&model).Run();  // GET_WEAPONTYPE_MODEL
    return model <= 0 || game::ModelReady(model);
}

bool InCar(void* ped) { return (Field<uint8_t>(ped, kFlags1) & 1) && Field<void*>(ped, kPedVehicle); }

void Handle(uint8_t from, Reader& r) {
    OnCar a;
    a.on = r.U8() != 0;
    a.kind = r.U8();
    a.id = r.U16();
    a.car = r.U16();
    Vec3 o = r.Vec();
    a.heading = r.I32();
    a.range = r.F32();
    a.weapon = r.I32();
    a.flags = r.Remaining() ? r.U8() : 0;
    // 40 m: the AT-400's cockpit is 21 m before its middle (the PC's aboard). A mission's people alone stand on a ladder
    bool ladder = OnLadder({o.x, o.y, o.z});
    if (!r.Ok() || from == net::Net().MyId() || !std::isfinite(o.x) || !std::isfinite(o.y) || !std::isfinite(o.z) ||
        std::fabs(o.x) > 40.0f || std::fabs(o.y) > 40.0f || std::fabs(ladder ? o.z + 1000.0f : o.z) > 40.0f ||
        !std::isfinite(a.range) || a.weapon < 0 || a.weapon > 46 || (a.kind != 2 && a.kind != 3) || (ladder && a.kind == 3))
        return;
    // the host's CJ as its mission's gunner (not riding a vehicle with no seat for him): ours goes beside it (gunner)
    auto& s = net::Net();
    if (a.kind == 3 && a.id == s.HostId() && from == s.HostId() && !s.IsHost() && !(a.flags & ATTACH_ABOARD) && hostAttached)
        hostAttached(a.on, a.car, o.x, o.y, o.z, a.heading, a.range, a.weapon);
    // each game's own train: a person of the network follows its state; a player's copy goes on our carriage (LocalCarriage)
    if (a.on && a.car == kOnTrain && a.kind != 3) return;
    a.offset = {o.x, o.y, o.z};
    a.until = NowMs() + 10000;
    // the latest word on that person: a detach must not run before an attach still waiting for the copy
    std::erase_if(g_wait, [&](const OnCar& w) { return w.kind == a.kind && w.id == a.id; });
    g_wait.push_back(a);
}

// A train is no shared vehicle (kOnTrain): a player's copy rides this game's carriage. The host's CJ rides the mission's one
// ("Catalyst"): in the host's game the one our CJ is tied to, elsewhere the one nearest the host's copy (40 m), as our CJ
// goes on it (gunner's TrainByHost). Till 10.12 the copies stood loose on the carriage, pulled after their owners' spots,
// and the boxes thrown past them hit them (the PC's #191). The vehicle's subclass at 0x738 (6 a train).
void* (*GetVehicle)(int) = nullptr;
int (*GetVehicleRef)(void*) = nullptr;
CVector Pos(void* e) {  // the matrix's position (CEntity 0x18, +0x30), else the placement's (0x08)
    uint8_t* m = Field<uint8_t*>(e, 0x18);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 0x08);
}
void* LocalCarriage() {
    if (!GetVehicleRef) return nullptr;  // no handle to tie the copy to it
    auto& s = net::Net();
    auto train = [](void* v) { return v && (Field<uint8_t>(v, kTypeStatus) & 7) == 2 && Field<int32_t>(v, 0x738) == 6; };
    if (s.IsHost()) {
        void* me = FindPlayerPed(-1);
        void* on = me ? Field<void*>(me, kAttachedTo) : nullptr;
        return train(on) ? on : nullptr;
    }
    int hh = players::HandleOf(s.HostId());
    void* host = hh >= 0 ? GetPed(hh) : nullptr;
    if (!host || !GetVehicle) return nullptr;
    CVector at = Pos(host);
    void* best = nullptr;
    float bestD = 40.0f;
    for (int h : game::PoolHandles("_ZN6CPools15ms_pVehiclePoolE")) {
        void* v = GetVehicle(h);
        if (!train(v)) continue;
        CVector q = Pos(v);
        float d = std::sqrt((q.x - at.x) * (q.x - at.x) + (q.y - at.y) * (q.y - at.y) + (q.z - at.z) * (q.z - at.z));
        if (d < bestD) best = v, bestD = d;
    }
    return best;
}

// Players' copies on a carriage here, their collision off as their players' own (CPed::AttachPedToEntity takes a player's
// off, a ped of the street keeps it, and a copy goes on as a street's ped): "Catalyst"'s boxes fly through the thrower as
// the mission makes them. On again once off the carriage (the PC's KeepRidersCollision).
std::set<int> g_ridersNoCollision;
void KeepRidersCollision() {
    for (auto it = g_ridersNoCollision.begin(); it != g_ridersNoCollision.end();) {
        void* p = GetPed(*it);
        if (p && Field<void*>(p, kAttachedTo)) {
            ++it;
            continue;
        }
        if (p) Cmd(0x0619).I(*it).I(1).Run();  // SET_CHAR_COLLISION: off the train (or the carriage gone under it)
        it = g_ridersNoCollision.erase(it);
    }
}

void Apply() {
    void* me = FindPlayerPed(-1);
    for (auto it = g_wait.begin(); it != g_wait.end();) {
        int h = PersonHandle(it->kind, it->id);
        void* p = h >= 0 ? GetPed(h) : nullptr;
        bool onTrain = it->on && it->car == kOnTrain;
        void* car = !it->on ? nullptr : onTrain ? LocalCarriage() : vehicles::VehicleOf(it->car);
        if (car && OnLadder(it->offset) && !HasLadder(car)) {
            it = g_wait.erase(it);
            continue;
        }
        // on: out of the seat first (the mission took it out in the same frame, the copy follows its state)
        bool ready = p && p != me && (!it->on || (car && !InCar(p) && GunReady(it->weapon)));
        if (ready) {
            // A player's copy goes on as a mission's person does: as a player it took the game's player branch, which
            // sets this game's camera to the gunner's (the PC's 28.10: the partner had the host's crosshair)
            int32_t& type = Field<int32_t>(p, kPedType);
            int32_t was = type;
            if (it->kind == 3) type = 4;  // PED_TYPE_CIVMALE
            g_applying = true;
            if (it->on) {
                if (Field<void*>(p, kAttachedTo)) Cmd(0x0465).I(h).Run();  // said again (its seat changed): off first
                int carHandle = onTrain ? GetVehicleRef(car) : vehicles::HandleOf(it->car);
                Cmd(0x0464).I(h).I(carHandle).F(it->offset.x).F(it->offset.y).F(it->offset.z)
                    .I(it->heading).F(it->range).I(it->weapon).Run();  // ATTACH_CHAR_TO_CAR
            } else if (Field<void*>(p, kAttachedTo)) {
                Cmd(0x0465).I(h).Run();  // DETACH_CHAR_FROM_CAR
            }
            g_applying = false;
            type = was;
            if (onTrain && Field<void*>(p, kAttachedTo)) {
                Cmd(0x0619).I(h).I(0).Run();  // SET_CHAR_COLLISION; on again once off the train (KeepRidersCollision)
                g_ridersNoCollision.insert(h);
            }
            if (it->flags & ATTACH_HIDDEN) Cmd(0x0337).I(h).I(it->on ? 0 : 1).Run();  // SET_CHAR_VISIBLE: inside the aircraft
            // its pose on the model's seat (the PC's SeatPose): 1 a car's seat, 2 a bench, 0 standing
            if (it->kind == 3)
                players::SetSeatPose((uint8_t)it->id, !it->on || !(it->flags & ATTACH_SEATED) ? 0 : (it->flags & ATTACH_BENCH) ? 2 : 1);
            LOGD("Person %u/%04X %s here too", it->kind, it->id, it->on ? "on its vehicle" : "off its vehicle");
        }
        if (ready || NowMs() > it->until) it = g_wait.erase(it);
        else ++it;
    }
}

// ---- ours (the phone hosting the story)
bool IsVehicle(void* e) { return e && (Field<uint8_t>(e, kTypeStatus) & 7) == 2; }

// false: the person or the car is not known to the others yet
bool Send(bool on, void* ped, void* entity, const CVector& offset, uint16_t heading, float range, int weapon) {
    uint8_t kind;
    uint16_t id;
    if (ped == FindPlayerPed(-1)) {
        kind = 3, id = net::Net().MyId();
    } else if (uint16_t n = peds::NetIdOf(ped); n && peds::OwnedByUs(n) && players::CopyOf(ped) < 0) {
        kind = 2, id = n;
    } else {
        return false;
    }
    uint16_t car = vehicles::NetIdOf(entity);  // networked now if it was not
    if (!car) return false;
    Writer w(proto::G_PED_ATTACH);
    w.U8(on ? 1 : 0);
    w.U8(kind);
    w.U16(id);
    w.U16(car);
    w.Vec({offset.x, offset.y, offset.z});
    w.I32(heading);
    w.F32(range);
    w.I32(weapon);
    w.U8(0);
    net::Net().Send(proto::CH_RELIABLE, w);
    LOGD("Our mission's person %u/%04X %s vehicle %04X: sent", kind, id, on ? "on" : "off", car);
    return true;
}

bool Sending() { return !g_applying && net::Net().Online() && missionSending && missionSending(); }

void (*o_attach)(void*, void*, CVector, uint16_t, float, int) = nullptr;
void H_attach(void* ped, void* entity, CVector offset, uint16_t heading, float range, int weapon) {
    o_attach(ped, entity, offset, heading, range, weapon);
    if (!ped || !IsVehicle(entity) || !Sending() || Field<void*>(ped, kAttachedTo) != entity) return;
    std::erase_if(g_unsent, [&](const Unsent& u) { return GetPed(u.ped) == ped; });
    if (!Send(true, ped, entity, offset, heading, range, weapon) && GetPedRef)
        g_unsent.push_back({GetPedRef(ped), entity, offset, heading, range, weapon});
}

void (*o_detach)(void*) = nullptr;
void H_detach(void* ped) {
    void* was = ped ? Field<void*>(ped, kAttachedTo) : nullptr;
    o_detach(ped);
    if (!ped || !IsVehicle(was)) return;
    bool unsent = false;
    std::erase_if(g_unsent, [&](const Unsent& u) { return GetPed(u.ped) == ped && (unsent = true); });
    if (!unsent && Sending()) Send(false, ped, was, CVector{}, 0, 0.0f, 0);
}

}  // namespace

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    GetVehicle = game::Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    GetVehicleRef = game::Fn<int (*)(void*)>("_ZN6CPools13GetVehicleRefEP8CVehicle");
    if (!FindPlayerPed || !GetPed) return;
    net::Net().SetHandler(proto::G_PED_ATTACH, Handle);
    if (!game::Hook("_ZN4CPed17AttachPedToEntityEP7CEntity7CVectortf11eWeaponType", (void*)H_attach, (void**)&o_attach) ||
        !game::Hook("_ZN4CPed20DettachPedFromEntityEv", (void*)H_detach, (void**)&o_detach))
        LOGW("The phone as the host: its mission's people on cars are not followed");
}

void Update() {
    if (!net::Net().Online() || !FindPlayerPed || !FindPlayerPed(-1)) return;
    if (!g_wait.empty()) Apply();
    if (!g_ridersNoCollision.empty()) KeepRidersCollision();
    for (auto it = g_unsent.begin(); it != g_unsent.end();) {
        void* ped = GetPed(it->ped);
        if (!ped || Field<void*>(ped, kAttachedTo) != it->entity || !Sending()) {
            it = g_unsent.erase(it);
            continue;
        }
        if (Send(true, ped, it->entity, it->offset, it->heading, it->range, it->weapon)) it = g_unsent.erase(it);
        else ++it;
    }
}

void Clear() {
    g_wait.clear();
    g_unsent.clear();
    for (int h : g_ridersNoCollision)
        if (GetPed && GetPed(h)) Cmd(0x0619).I(h).I(1).Run();  // SET_CHAR_COLLISION: a copy kept past the session
    g_ridersNoCollision.clear();
}

}  // namespace coop::oncars
