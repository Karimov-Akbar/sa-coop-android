#include "features/shots/Shots.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "shared/game/Game.h"
#include "shared/net/Session.h"

namespace coop::shots {

namespace {

using game::CVector;
using game::Field;

constexpr uint64_t kWaitMs = 200;     // a bullet is drawn this late: the copy's own shot comes meanwhile
constexpr uint64_t kOwnShotMs = 400;  // a copy that fired itself this recently draws its own
constexpr float kDrawRange = 200.0f;
constexpr int kMaxPerFrame = 8;
// the mobile CEntity's type in the low 3 bits of 0x5A (3 a ped), CVehicle's subclass at 0x738 (3 heli, 4 plane, 5 boat)
constexpr int kTypeStatus = 0x5A, kMatrix = 0x18, kArea = 0x4B, kSubclass = 0x738, kDriver = 0x5A0;
constexpr int kPedVehicle = 0x708, kPedFlags1 = 0x585;  // CPed::m_pVehicle, bInVehicle (bit 0)
constexpr int TYPE_HELI = 3, TYPE_PLANE = 4, TYPE_BOAT = 5;
constexpr int kFixedGuns = 38;                            // a vehicle's round, drawn as a minigun's whole way
constexpr int AE_WEAPON_FIRE = 145, AE_WEAPON_FIRE_PLANE = 149;  // the game's own calls in 2.11.311 (CVehicle::FirePlaneGuns)

struct Bullet {
    Vec3 from, to;
    uint8_t weapon;
};
struct Queued {
    uint8_t player;
    Bullet b;
    uint64_t at;
};
std::vector<Bullet> g_ours;  // this frame's, to send
std::vector<Queued> g_theirs;
std::map<uint8_t, uint64_t> g_copyFired;  // when each player's copy here fired a bullet of its own
std::map<uint8_t, uint64_t> g_soundMs;    // its last shot's sound here: a shotgun's pellets are one shot
std::map<uint8_t, uint64_t> g_traceMs;    // its last shot's trace here: one a shot

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
void (*TraceLine)(CVector*, CVector*, float, uint32_t, uint8_t) = nullptr;  // CBulletTraces::AddTrace: the whole way
void (*TraceShot)(CVector*, CVector*, int, void*) = nullptr;                // a weapon's short piece at random
void (*Gunshot)(void*, void*, CVector&, CVector&, bool) = nullptr;          // Fx_c::TriggerGunshot: the muzzle flash
void (*ReportWeapon)(void*, int, int, void*) = nullptr;                     // CAudioEngine::ReportWeaponEvent
bool (*LineOfSight)(const CVector&, const CVector&, void*, void**, bool, bool, bool, bool, bool, bool, bool, bool) = nullptr;
void* g_fx = nullptr;
void* g_audio = nullptr;

CVector PosOf(void* e) {
    auto* m = Field<uint8_t*>(e, kMatrix);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 0x08);
}
float Dist(const CVector& a, const CVector& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}
void* VehicleOf(void* ped) { return (Field<uint8_t>(ped, kPedFlags1) & 1) ? Field<void*>(ped, kPedVehicle) : nullptr; }
bool IsPed(void* e) { return (Field<uint8_t>(e, kTypeStatus) & 7) == 3; }

void (*o_impact)(void*, void*, void*, CVector*, CVector*, void*, int) = nullptr;
void HookImpact(void* weapon, void* by, void* victim, CVector* start, CVector* end, void* hit, int incremental) {
    o_impact(weapon, by, victim, start, end, hit, incremental);
    if (!net::Net().Online() || !by || !start || !end) return;
    void* me = FindPlayerPed(-1);
    if (by != me && IsPed(by)) {
        int id = players::CopyOf(by);
        if (id < 0) return;
        g_copyFired[(uint8_t)id] = NowMs();
        if (uint64_t& last = g_traceMs[(uint8_t)id]; TraceLine && NowMs() - last >= 50) {
            last = NowMs();
            CVector to = victim && hit ? *(CVector*)hit : *end;  // CColPoint's point: where it stopped
            TraceLine(start, &to, 0.02f, 750u, 150);
        }
        return;
    }
    void* car = me ? VehicleOf(me) : nullptr;
    int sub = car ? Field<int32_t>(car, kSubclass) : -1;
    bool aircraft = car && by == car && (sub == TYPE_HELI || sub == TYPE_PLANE);
    if (!car || (by != me && !aircraft) || (int)g_ours.size() >= kMaxPerFrame) return;
    CVector to = victim && hit ? *(CVector*)hit : *end;
    uint8_t type = aircraft ? kFixedGuns : (uint8_t)Field<int32_t>(weapon, 0x00);  // CWeapon::m_eWeaponType
    g_ours.push_back({{start->x, start->y, start->z}, {to.x, to.y, to.z}, type});
}

void Handle(uint8_t from, Reader& r) {
    int n = std::min<int>(r.U8(), kMaxPerFrame);
    uint64_t at = NowMs() + kWaitMs;
    for (int i = 0; i < n; ++i) {
        Bullet b{r.Vec(), r.Vec(), r.U8()};
        if (!r.Ok() || from == net::Net().MyId()) return;
        bool finite = std::isfinite(b.from.x) && std::isfinite(b.from.y) && std::isfinite(b.from.z) && std::isfinite(b.to.x) &&
                      std::isfinite(b.to.y) && std::isfinite(b.to.z);
        if (finite && b.weapon >= 22 && b.weapon <= 38) g_theirs.push_back({from, b, at});  // the guns: pistol to minigun
    }
}

void Draw(uint8_t id, const Bullet& b) {
    int h = players::HandleOf(id);
    void* ped = h >= 0 ? GetPed(h) : nullptr;
    void* me = FindPlayerPed(-1);
    if (!ped || !me || Field<int8_t>(ped, kArea) != Field<int8_t>(me, kArea) || Dist(PosOf(ped), PosOf(me)) > kDrawRange) return;
    CVector from{b.from.x, b.from.y, b.from.z}, to{b.to.x, b.to.y, b.to.z};
    float len = Dist(from, to);
    if (len < 0.01f || len > 1000.0f || Dist(from, PosOf(ped)) > 30.0f) return;  // from its copy's place
    CVector dir{(to.x - from.x) / len, (to.y - from.y) / len, (to.z - from.z) / len};
    bool fixed = b.weapon == kFixedGuns;
    if (fixed && TraceLine) TraceLine(&from, &to, 0.02f, 750u, 150);
    else if (!fixed && TraceShot) TraceShot(&from, &to, b.weapon, ped);
    if (Gunshot && g_fx) Gunshot(g_fx, nullptr, from, dir, true);
    uint64_t& sound = g_soundMs[id];
    if (NowMs() - sound < 60 || !ReportWeapon || !g_audio) return;
    sound = NowMs();
    // A vehicle's round sounds as the game sounds it (the plane's fire with the M4, from the vehicle): as a minigun's the
    // shared weapon audio started the minigun's loop on the copy, and the loop never stopped (the PC's 09.11)
    void* car = VehicleOf(ped);
    ReportWeapon(g_audio, fixed ? AE_WEAPON_FIRE_PLANE : AE_WEAPON_FIRE, fixed ? 31 : b.weapon, fixed && car ? car : ped);
}

}  // namespace

void OnRound(const float* start, const float* end) {
    void* me = FindPlayerPed && net::Net().Online() ? FindPlayerPed(-1) : nullptr;
    void* boat = me ? VehicleOf(me) : nullptr;
    // our boat's guns (CVehicle::FireFixedMachineGuns, the Predator's): the function has other callers (a police
    // helicopter's gun among them), its rounds start at the boat at our wheel
    if (!boat || Field<int32_t>(boat, kSubclass) != TYPE_BOAT || Field<void*>(boat, kDriver) != me ||
        (int)g_ours.size() >= kMaxPerFrame)
        return;
    CVector from{start[0], start[1], start[2]}, to{end[0], end[1], end[2]};
    if (Dist(PosOf(boat), from) > 15.0f) return;
    alignas(8) uint8_t cp[0x40] = {};  // CColPoint: its point first
    void* hit = nullptr;
    if (LineOfSight && LineOfSight(from, to, cp, &hit, true, true, true, true, true, true, false, false) && hit)
        to = *(CVector*)cp;
    g_ours.push_back({{from.x, from.y, from.z}, {to.x, to.y, to.z}, (uint8_t)kFixedGuns});
}

void Install() {
    using game::Fn;
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    TraceLine = Fn<decltype(TraceLine)>("_ZN13CBulletTraces8AddTraceEP7CVectorS1_fjh");
    TraceShot = Fn<decltype(TraceShot)>("_ZN13CBulletTraces8AddTraceEP7CVectorS1_iP7CEntity");
    Gunshot = Fn<decltype(Gunshot)>("_ZN4Fx_c14TriggerGunshotEP7CEntityR7CVectorS3_b");
    ReportWeapon = Fn<decltype(ReportWeapon)>("_ZN12CAudioEngine17ReportWeaponEventEi11eWeaponTypeP9CPhysical");
    LineOfSight = Fn<decltype(LineOfSight)>("_ZN6CWorld18ProcessLineOfSightERK7CVectorS2_R9CColPointRP7CEntitybbbbbbbb");
    g_fx = (void*)game::Addr("g_fx");
    g_audio = (void*)game::Addr("AudioEngine");
    if (!FindPlayerPed || !GetPed) return;
    if (!game::Hook("_ZN7CWeapon14DoBulletImpactEP7CEntityS1_P7CVectorS3_P9CColPointi", (void*)HookImpact, (void**)&o_impact))
        LOGW("bullets: CWeapon::DoBulletImpact could not be hooked, our shots from vehicles stay ours");
    net::Net().SetHandler(proto::G_BULLET, Handle);
}

void Update() {
    if (!net::Net().Online() || !FindPlayerPed) return g_ours.clear();
    if (!g_ours.empty()) {
        Writer w(proto::G_BULLET);
        w.U8((uint8_t)g_ours.size());
        for (const Bullet& b : g_ours) w.Vec(b.from), w.Vec(b.to), w.U8(b.weapon);
        net::Net().Send(proto::CH_STATE, w);
        g_ours.clear();
    }
    uint64_t now = NowMs();
    bool ready = FindPlayerPed(-1) != nullptr;
    for (auto it = g_theirs.begin(); it != g_theirs.end();) {
        if (it->at > now) {
            ++it;
            continue;
        }
        auto fired = g_copyFired.find(it->player);
        bool own = fired != g_copyFired.end() && now - fired->second < kOwnShotMs + kWaitMs;
        if (ready && !own) Draw(it->player, it->b);
        it = g_theirs.erase(it);
    }
}

void OnPeerLeave(uint8_t id) {
    g_copyFired.erase(id), g_soundMs.erase(id), g_traceMs.erase(id);
    g_theirs.erase(std::remove_if(g_theirs.begin(), g_theirs.end(), [id](const Queued& q) { return q.player == id; }), g_theirs.end());
}

void Clear() { g_ours.clear(), g_theirs.clear(), g_copyFired.clear(), g_soundMs.clear(), g_traceMs.clear(); }

}  // namespace coop::shots
