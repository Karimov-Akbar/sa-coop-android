#include "features/garages/Garages.h"
#include "features/garages/GarageNames.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/lang/Lang.h"
#include "shared/ui/chat/Chat.h"
#include "shared/game/Game.h"
#include "shared/net/Session.h"

namespace coop::garages {

bool (*hostOnMission)() = nullptr;
bool (*sceneHere)() = nullptr;

namespace {

using game::CVector;
using game::Field;

constexpr int kMaxGarages = 50, kGarageSize = 0xF4;  // CGarages::aGarages: 12200 bytes, 50 of 0xF4
constexpr int kType = 0x50, kState = 0x51, kFlags = 0x52, kDoorPos = 0x38, kName = 0x48;
constexpr uint8_t kGarageInactive = 0x02, kDoorOpensUp = 0x08, kDoorClosed = 0x40;
enum : uint8_t { DOOR_SHUT = 0, DOOR_OPEN = 1, DOOR_NONE = 2 };  // NONE: the sender's door follows ours
enum : uint8_t { STATE_CLOSED = 0, STATE_OPEN = 1, STATE_CLOSING = 2, STATE_OPENING = 3, STATE_OPEN_WAITING = 4 };
constexpr int kMatrix = 0x18, kArea = 0x4B, kDriver = 0x5A0;

struct Door {
    uint8_t their[proto::kMaxPlayers] = {DOOR_NONE, DOOR_NONE, DOOR_NONE, DOOR_NONE};
    uint8_t sent = 0xFF;    // ours, as last sent
    bool mirroring = false;  // ours follows the other game's
    bool forOther = false;   // a safe house's: held open here for another player
    bool lifted = false;     // and its door lifted while shut, to go down again after
    bool shutOnUs = false;   // a Pay 'n' Spray the other game shut on the car we ride in
};
static_assert(proto::kMaxPlayers == 4, "their's initialiser names each player");
Door g_doors[kMaxGarages];

uint8_t* g_garages = nullptr;  // CGarages::aGarages
void* (*FindPlayerPed)(int) = nullptr;
void* (*FindPlayerVehicle)(int, bool) = nullptr;
void* (*FindPlayerWanted)(int) = nullptr;
void (*Parole)(void*) = nullptr;                    // CWanted::ClearWantedLevelAndGoOnParole
bool (*InsideGarage)(void*, CVector) = nullptr;     // CGarage::IsPointInsideGarage
float (*DistToBox)(void*, float, float) = nullptr;  // CGarage::CalcDistToGarageRectangleSquared
bool (*SlideOpen)(void*) = nullptr;                 // CGarage::SlideDoorOpen
bool (*SlideClosed)(void*) = nullptr;               // CGarage::SlideDoorClosed

uint8_t TypeOf(const uint8_t* g) { return g[kType]; }
bool IsHideout(uint8_t t) { return (t >= 16 && t <= 18) || (t >= 24 && t <= 32) || (t >= 39 && t <= 42) || t == 45; }
// the doors a script opens and shuts (mission garages, the burglary lockup, the script-controlled ones)
bool ScriptDoor(uint8_t t) { return t == 1 || t == 14 || t == 15 || (t >= 19 && t <= 21) || t == 23; }
bool DoorShared(uint8_t t) { return (t >= 2 && t <= 5) || (t >= 36 && t <= 38) || ScriptDoor(t); }  // + bomb shops, sprays, mod shops
std::string NameOf(const uint8_t* g) { return std::string((const char*)g + kName, strnlen((const char*)g + kName, 8)); }

// The host's number of a garage of ours and back, by its name and its place among those of the same name ("sprlae" is
// two): GarageNames.h; -1: the other game has none such
std::vector<std::string> g_hostNames;  // of its save, none known: the numbers are the same
std::vector<std::string> OwnNames() {
    static auto* count = (const int32_t*)game::Addr("_ZN8CGarages10NumGaragesE");
    std::vector<std::string> names;
    for (int i = 0, n = count ? std::clamp(*count, 0, kMaxGarages) : 0; i < n; ++i) names.push_back(NameOf(g_garages + i * kGarageSize));
    return names;
}
int HostGarage(int own) { return g_hostNames.empty() ? own : SameGarage(OwnNames(), own, g_hostNames); }
int OwnGarage(int host) { return g_hostNames.empty() ? host : SameGarage(g_hostNames, host, OwnNames()); }

CVector PosOf(void* e) {
    auto* m = Field<uint8_t*>(e, kMatrix);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 0x08);
}
float Dist(const CVector& a, const CVector& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }

bool RideInside(void* g) {  // our player a passenger of a car in the garage
    void* me = FindPlayerPed(-1);
    void* car = FindPlayerVehicle(-1, false);
    return me && car && Field<void*>(car, kDriver) != me && InsideGarage(g, PosOf(car));
}

// whose game drives the door (the PC's Theirs): the player's whose car is in the garage, else of the players within 30 m
// one in a car before one on foot, the nearer of two alike (the host's when they are about as near); nobody near: each
// game its own. Every game comes to the same answer.
bool Theirs(uint8_t* g, uint8_t from) {
    auto& s = net::Net();
    if (ScriptDoor(TypeOf(g)))
        return (!s.IsHost() && from == s.HostId() && hostOnMission && hostOnMission()) || (from != 0xFF && from == s.SideOwner());
    float x, y, z;
    int8_t area;
    int mode;
    void* me = FindPlayerPed(-1);
    if (!me || !players::StateOf(from, x, y, z, area, mode)) return false;
    void* car = FindPlayerVehicle(-1, false);
    CVector them{x, y, z};
    bool theyRide = mode != 0, theyOut = area != 0;  // the garages are outdoors
    if (car && InsideGarage(g, PosOf(car))) return Field<void*>(car, kDriver) != me;
    if (theyRide && !theyOut && InsideGarage(g, them)) return true;
    CVector c{(Field<float>(g, 0x28) + Field<float>(g, 0x2C)) / 2, (Field<float>(g, 0x30) + Field<float>(g, 0x34)) / 2, Field<float>(g, 0x08)};
    float mine = Field<int8_t>(me, kArea) ? 1e9f : Dist(PosOf(me), c);
    float theirs = theyOut ? 1e9f : Dist(them, c);
    if (mine > 30.0f || theirs > 30.0f) return theirs <= 30.0f;
    if ((car != nullptr) != theyRide) return theyRide;
    return theirs + 5.0f < mine || (std::fabs(mine - theirs) <= 5.0f && from == s.HostId());
}

// another player at the door of a safe house's garage as the game asks of its own (in a car within 10 m, on foot 4 m)
bool OtherPlayerAt(void* g) {
    for (auto& [id, peer] : net::Net().Peers()) {
        float x, y, z;
        int8_t area;
        int mode;
        if (id == net::Net().MyId() || !players::StateOf(id, x, y, z, area, mode) || area != 0) continue;
        float r = mode == 1 ? 10.0f : mode == 0 ? 4.0f : 0.0f;
        if (r > 0.0f && DistToBox(g, x, y) < r * r) return true;
    }
    return false;
}

void (*o_update)(void*, int) = nullptr;

void CountForPartners(const uint8_t* g);  // the safe houses' stores, below
uint8_t* g_updating = nullptr;  // the hideout garage whose CGarage::Update runs now (H_restoreCars)
void HideoutUpdate(uint8_t* g, int id, bool on) {
    if (on && net::Net().IsHost()) CountForPartners(g);
    uint8_t& state = g[kState];
    uint8_t& flags = g[kFlags];
    bool theirs = on && !(flags & kGarageInactive) && OtherPlayerAt(g);
    Door& d = g_doors[id];
    if (theirs != d.forOther) LOGI("Garage %s: %s", NameOf(g).c_str(), theirs ? "open for another player too" : "ours alone again");
    d.forOther = theirs;
    if (theirs && state == STATE_CLOSING) state = STATE_OPENING;
    uint8_t was = state;
    g_updating = g;
    o_update(g, id);
    g_updating = nullptr;
    if (!theirs) {  // lifted for another player while shut: down again (shut, the game leaves the door where it is)
        if (d.lifted && state == STATE_CLOSED && Field<float>(g, kDoorPos) > 0.0f) SlideClosed(g);
        else d.lifted = false;
        return;
    }
    if (was == STATE_OPEN && state == STATE_CLOSING) state = STATE_OPEN;
    else if (state == STATE_CLOSED) SlideOpen(g), d.lifted = true;  // the door alone: its store stays as it is
    if (flags & kDoorOpensUp) flags &= ~kDoorClosed;                 // no wall in it meanwhile
}

void HookUpdate(void* garage, int id) {
    auto* g = (uint8_t*)garage;
    auto& s = net::Net();
    bool on = s.Online() && FindPlayerPed(-1);  // offline too: a door lifted or followed goes back to the game's own
    if (id < 0 || id >= kMaxGarages) return o_update(garage, id);
    if (IsHideout(TypeOf(g))) return HideoutUpdate(g, id, on);
    if (!DoorShared(TypeOf(g))) return o_update(garage, id);
    Door& d = g_doors[id];
    uint8_t& state = g[kState];
    uint8_t remote = DOOR_NONE;
    for (uint8_t i = 0; on && i < proto::kMaxPlayers && remote == DOOR_NONE; ++i)
        if (i != s.MyId() && d.their[i] != DOOR_NONE && Theirs(g, i)) remote = d.their[i];
    bool theirs = remote != DOOR_NONE;
    if (theirs) {
        // the driver's game resprays the car and clears its own player's stars as its Pay 'n' Spray opens again; here the
        // door only follows, and a passenger kept its stars (#135): ours go too as the door opens on the car we ride in
        if (TypeOf(g) == 5 && remote == DOOR_SHUT && RideInside(g)) d.shutOnUs = true;
        if (d.shutOnUs && remote == DOOR_OPEN) {
            d.shutOnUs = false;
            void* wanted = RideInside(g) ? FindPlayerWanted(-1) : nullptr;
            if (wanted && Field<int32_t>(wanted, 0x2C)) {  // CWanted::m_nWantedLevel
                Parole(wanted);
                LOGI("Garage %s: the driver's Pay 'n' Spray resprayed the car we ride in, our stars go too", NameOf(g).c_str());
            }
        }
        if (remote == DOOR_OPEN ? state != STATE_OPEN : state != STATE_CLOSED) state = remote == DOOR_OPEN ? STATE_OPENING : STATE_CLOSING;
        uint8_t& type = g[kType];
        uint8_t own = type;
        type = 19;  // GARAGE_SCRIPT_CONTROLLED: its Update only slides the door
        o_update(garage, id);
        type = own;
    } else {
        d.shutOnUs = false;
        // ours again: left shut, a Pay 'n' Spray or a bomb shop would respray or arm our car wherever it is
        if (d.mirroring && TypeOf(g) >= 2 && TypeOf(g) <= 5 && state != STATE_OPEN && state != STATE_OPENING && state != STATE_OPEN_WAITING)
            state = STATE_OPENING;
        o_update(garage, id);
    }
    if (theirs != d.mirroring) LOGI("Garage %s: its door %s", NameOf(g).c_str(), theirs ? "follows the other game" : "is ours again");
    d.mirroring = theirs;
    uint8_t v = theirs ? DOOR_NONE : (state == STATE_OPEN || state == STATE_OPENING || state == STATE_OPEN_WAITING) ? DOOR_OPEN : DOOR_SHUT;
    if (on && v != d.sent) {
        d.sent = v;
        int host = HostGarage(id);
        if (host < 0) return;
        Writer w(proto::G_GARAGE_DOOR);
        w.U8((uint8_t)host);
        w.U8(v);
        s.Send(proto::CH_RELIABLE, w);
    }
}

// A mission garage shut with our player inside and the host outside (the PC's OutOfShutGarage, 14.11): "Life's a Beach"
// (MUSIC1) and "555 We Tip" (SCRASH3) delete the car we rode in behind the shut door, and the host's CJ is out by then
// or put out right after. Out of the deleted car ours stood where the host was last seen, inside, and a shut garage has
// no way out. After 2 s there: beside the host. With the host inside too it is the mission's own scene.
const int32_t* g_numGarages = nullptr;  // CGarages::NumGarages
void OutOfShutGarage() {
    static uint64_t since = 0;
    auto& s = net::Net();
    void* me = FindPlayerPed(-1);
    float x = 0, y = 0, z = 0;
    int8_t area = 0;
    int mode = -1;
    uint8_t* shut = nullptr;
    if (s.Online() && !s.IsHost() && me && hostOnMission && hostOnMission() && !(sceneHere && sceneHere()) &&
        Field<int8_t>(me, kArea) == 0 && Field<float>(me, 0x6AC) > 0.0f && !players::Dead(s.HostId()) &&
        players::StateOf(s.HostId(), x, y, z, area, mode)) {
        CVector p = PosOf(me);
        int n = g_numGarages ? std::min(*g_numGarages, kMaxGarages) : kMaxGarages;
        for (int i = 0; i < n && !shut; ++i) {
            uint8_t* g = g_garages + i * kGarageSize;
            if (ScriptDoor(TypeOf(g)) && g[kState] == STATE_CLOSED && InsideGarage(g, p) && (area != 0 || !InsideGarage(g, {x, y, z})))
                shut = g;
        }
    }
    if (!shut) {
        since = 0;
        return;
    }
    if (!since) since = NowMs();
    if (NowMs() - since < 2000) return;
    since = 0;
    float h = players::RotationOf(s.HostId());
    float side = mode == 0 ? 1.5f : 2.5f;  // beside its car: a step further
    float tx = x + std::cos(h) * side, ty = y + std::sin(h) * side;
    LOGI("Shut in garage %s with the host outside: beside the host (%.0f m away)", NameOf(shut).c_str(), std::hypot(tx - PosOf(me).x, ty - PosOf(me).y));
    players::MoveTo(tx, ty, z - 1.0f, area);
}

void HandleDoor(uint8_t from, Reader& r) {
    int id = OwnGarage(r.U8());
    uint8_t v = r.U8();
    if (!r.Ok() || from == net::Net().MyId() || from >= proto::kMaxPlayers || id < 0 || id >= kMaxGarages || v > DOOR_NONE) return;
    g_doors[id].their[from] = v;
}

// ---------------------------------------------------------------- the safe houses' stores (see the header)
constexpr size_t kStoredSize = 0x40;
constexpr int kHouses = 20, kCreatedBy = 0x610, kPassengers = 0x5A8;
enum : uint8_t { GARAGE_STORE = 1, GARAGE_KEPT = 2, GARAGE_BRING_OUT = 3, GARAGE_CARS = 4, GARAGE_BACK = 5, GARAGE_COUNT = 6 };
using Record = std::array<uint8_t, kStoredSize>;
uint8_t* g_stores = nullptr;               // CGarages::aCarsInSafeHouse
int (*SafeHouseIndex)(int) = nullptr;      // CGarages::FindSafeHouseIndexForGarageType
void (*StoreCar)(void*, void*) = nullptr;  // CStoredCar::StoreCar(CVehicle*)
void* (*GetVehicle)(int) = nullptr;
void (*o_storeCars)(void*, void*, int) = nullptr;  // CGarage::StoreAndRemoveCarsForThisHideOut
bool (*o_restoreCars)(void*, void*) = nullptr;     // CGarage::RestoreCarsForThisHideOut
int (*o_countCars)(uint8_t) = nullptr;             // CGarages::CountCarsInHideoutGarage

// the partner's game in the host's world: its garages keep nothing of their own
bool Partner() {
    auto& s = net::Net();
    return s.Online() && !s.IsHost() && FindPlayerPed(-1);
}
uint8_t* StoreOf(const uint8_t* g) { return g_stores + (size_t)std::clamp(SafeHouseIndex(TypeOf(g)), 0, kHouses - 1) * 0x100; }
uint8_t IndexOf(const uint8_t* g) { return (uint8_t)HostGarage((int)((g - g_garages) / kGarageSize)); }  // 0xFF: the host has none such
uint8_t* GarageAt(int i) {
    int n = g_numGarages ? std::min(*g_numGarages, kMaxGarages) : 0;
    return i >= 0 && i < n ? g_garages + i * kGarageSize : nullptr;
}
bool Occupied(void* v) {
    if (Field<void*>(v, kDriver)) return true;
    for (int i = 0; i < 8; ++i)
        if (Field<void*>(v, kPassengers + i * 8)) return true;
    return false;
}
bool CopyOf(void* v, uint16_t* id = nullptr) {  // another game's car here
    uint16_t n = vehicles::KnownId(v);
    if (id) *id = n;
    return n && !vehicles::OwnedByUs(n);
}
uint16_t RecordModel(const uint8_t* rec) { return *(const uint16_t*)(rec + 0x12); }  // CStoredCar::m_wModelIndex
std::vector<void*> CarsNow() {
    std::vector<void*> out;
    for (int h : game::PoolHandles("_ZN6CPools15ms_pVehiclePoolE"))
        if (void* v = GetVehicle(h)) out.push_back(v);
    return out;
}

// host: the records the partners' games put in its stores, for this session (they lie in the places like the host's own,
// the host's save keeps them; listed, they stay out of the host's own clear-out)
struct PartnerCar {
    uint8_t owner;
    Record record;
};
std::map<uint8_t*, std::vector<PartnerCar>> g_partnerCars;  // by the store (a house's 4 places)
std::map<int, uint64_t> g_askedMs;                          // partner: our cars (by handle) asked to be kept, when
uint8_t* FreePlace(uint8_t* store) {
    for (int k = 0; k < 4; ++k)
        if (!RecordModel(store + k * kStoredSize)) return store + k * kStoredSize;
    return nullptr;
}
size_t PartnerCount(uint8_t* store) {
    auto it = g_partnerCars.find(store);
    return it == g_partnerCars.end() ? 0 : it->second.size();
}
// The game's own clear-out of a house's garage sees the host's cars only: the partners' records are out of the places
// while it runs (it empties all four first and rebuilds them from the cars inside), back in free places after
void TakePartnersOut(uint8_t* store) {
    auto it = g_partnerCars.find(store);
    if (it == g_partnerCars.end()) return;
    for (int k = 0; k < 4; ++k) {
        uint8_t* place = store + k * kStoredSize;
        for (const PartnerCar& c : it->second)
            if (RecordModel(place) && !memcmp(place, c.record.data(), kStoredSize)) {
                memset(place, 0, kStoredSize);
                break;
            }
    }
}
void PutPartnersBack(uint8_t* store) {
    auto it = g_partnerCars.find(store);
    if (it == g_partnerCars.end()) return;
    for (auto c = it->second.begin(); c != it->second.end();) {
        if (uint8_t* place = FreePlace(store)) {
            memcpy(place, c->record.data(), kStoredSize);
            ++c;
        } else {
            LOGW("A garage's store is full: a car of player %d no longer in it", c->owner);
            c = it->second.erase(c);
        }
    }
}
// the records the game's restore brought out (it clears a place's model for each car it made): off the list too, or the
// next clear-out put them back while their cars stood in the garage, and they came out twice
void ForgetTakenOut(uint8_t* store) {
    auto it = g_partnerCars.find(store);
    if (it == g_partnerCars.end()) return;
    std::erase_if(it->second, [store](const PartnerCar& c) {
        for (int k = 0; k < 4; ++k)
            if (!memcmp(store + k * kStoredSize, c.record.data(), kStoredSize)) return false;
        return true;
    });
}

// The copies of the others' cars in the host's garage as its door shuts: the clear-out skips a mission's cars (its
// m_nCreatedBy 2, StoreAndRemoveCarsForThisHideOut of this build), so they pass for one while it runs. It put them away
// and deleted them while their owners still had them, and each opening brought one more out (the PC's #27).
std::vector<std::pair<void*, uint8_t>> PassCopiesAsMission(uint8_t* g) {
    std::vector<std::pair<void*, uint8_t>> marked;
    for (void* v : CarsNow()) {
        uint8_t& by = Field<uint8_t>(v, kCreatedBy);
        if (!CopyOf(v) || by == 2 || !InsideGarage(g, PosOf(v))) continue;
        marked.push_back({v, by});
        by = 2;  // the counters untouched
    }
    return marked;
}
void Unmark(const std::vector<std::pair<void*, uint8_t>>& marked) {
    for (auto& [v, by] : marked) Field<uint8_t>(v, kCreatedBy) = by;  // within the call: still there
}

// partner: what the clear-out would put away of ours goes to the host's store as the store's own records
void AskToKeep(uint8_t* g) {
    std::vector<std::pair<int, Record>> cars;
    for (int h : game::PoolHandles("_ZN6CPools15ms_pVehiclePoolE")) {
        void* v = GetVehicle(h);
        if (!v || cars.size() >= 4 || CopyOf(v) || Field<uint8_t>(v, kCreatedBy) == 2 || Occupied(v) || !InsideGarage(g, PosOf(v)) ||
            (g_askedMs.count(h) && NowMs() - g_askedMs[h] < 5000))
            continue;
        Record rec{};
        StoreCar(rec.data(), v);
        if (!RecordModel(rec.data())) continue;
        cars.push_back({h, rec});
        g_askedMs[h] = NowMs();
    }
    if (cars.empty()) return;
    Writer w(proto::G_GARAGE);
    w.U8(GARAGE_STORE);
    w.U8(IndexOf(g));
    w.U8((uint8_t)cars.size());
    for (auto& [h, rec] : cars) {
        w.I32(h);
        w.Bytes(rec.data(), kStoredSize);
    }
    net::Net().Send(proto::CH_RELIABLE, w);
    LOGI("Garage %s: %zu car(s) of ours go to the host's store", NameOf(g).c_str(), cars.size());
}

void H_storeCars(void* garage, void* stored, int maxSlot) {
    auto* g = (uint8_t*)garage;
    if (Partner()) return AskToKeep(g);
    if (!net::Net().Online()) return o_storeCars(garage, stored, maxSlot);
    auto* store = (uint8_t*)stored;  // the host's own clear-out: its cars into the places the partners' do not hold
    int theirs = (int)PartnerCount(store);
    TakePartnersOut(store);
    auto marked = PassCopiesAsMission(g);
    o_storeCars(garage, stored, std::max(0, maxSlot - theirs));
    Unmark(marked);
    PutPartnersBack(store);
}

bool H_restoreCars(void* garage, void* stored) {
    // RestoreCarsForThisHideOut reads its store alone, and CGarage::Update of this build calls it with the safe house's
    // index left in x0, not the garage (0x3F36D8): 0 for Grove Street's, and the partner's phone crashed reading the
    // name of a garage at 0 (01.12). The garage is the one whose Update runs; without it the store's own.
    (void)garage;
    uint8_t* g = g_updating;
    for (int k = 0; !g && GarageAt(k); ++k)
        if (IsHideout(TypeOf(GarageAt(k))) && StoreOf(GarageAt(k)) == stored) g = GarageAt(k);
    if (!Partner()) {  // every car kept here comes out, the partners' too (shared garages)
        bool done = o_restoreCars(garage, stored);
        if (net::Net().Online()) ForgetTakenOut((uint8_t*)stored);
        return done;
    }
    if (!g) return true;  // nothing known to ask for: the door opens on what stands in it
    Writer w(proto::G_GARAGE);
    w.U8(GARAGE_BRING_OUT);
    w.U8(IndexOf(g));
    net::Net().Send(proto::CH_RELIABLE, w);
    // 30.11.2026: the host's cars in its garage were seen here only once the host came; nothing told whether ours asked
    LOGI("Garage %s opens here: the host's cars kept in it asked for", NameOf(g).c_str());
    return true;  // nothing to wait for here: the door opens (CGarage::Update asks till all cars are out)
}

// A car at a shut door the partner's game checks against its own stores, not the host's: the door stayed shut on "no
// more room" while the host's store had room. The host's game tells each house's count.
std::array<int8_t, kHouses> g_sentCount, g_hostCount;  // host: as sent; partner: as the host told; -1: not known
void SendCount(const uint8_t* g) {
    int house = SafeHouseIndex(TypeOf(g));
    if (house < 0 || house >= kHouses) return;
    const uint8_t* store = g_stores + (size_t)house * 0x100;
    int n = 0;
    for (int k = 0; k < 4; ++k) n += RecordModel(store + k * kStoredSize) != 0;
    if (n == g_sentCount[house]) return;
    g_sentCount[house] = (int8_t)n;
    Writer w(proto::G_GARAGE);
    w.U8(GARAGE_COUNT);
    w.U8((uint8_t)house);
    w.U8((uint8_t)n);
    net::Net().Send(proto::CH_RELIABLE, w);
}
void CountForPartners(const uint8_t* g) {
    if (g_stores && SafeHouseIndex) SendCount(g);
}
int H_countCars(uint8_t type) {
    int house = SafeHouseIndex(type);
    if (Partner() && house >= 0 && house < kHouses && g_hostCount[house] >= 0) return g_hostCount[house];
    return o_countCars(type);
}

// The host's save takes what its stores hold, and the cars of a garage opened for a partner stand in the partner's game
// meanwhile (the host's own among them, the garages being shared): a host who saved and quit had lost them. For the save
// the copies of them here are records too, out of the stores again right after it.
std::vector<std::pair<uint8_t*, Record>> g_forSave;
bool RecordNear(const uint8_t* store, int model, const CVector& p) {
    for (int k = 0; k < 4; ++k) {
        const uint8_t* rec = store + k * kStoredSize;
        const auto& at = *(const CVector*)rec;  // CStoredCar::m_vPosn
        if (RecordModel(rec) == model && Dist(at, p) < 2.0f) return true;
    }
    return false;
}
void KeepCopiesForSave() {
    for (void* v : CarsNow()) {
        uint16_t id = 0;
        if (!CopyOf(v, &id) || vehicles::ScriptCar(id) || Occupied(v)) continue;
        CVector p = PosOf(v);
        uint8_t* g = nullptr;
        for (int k = 0; !g && GarageAt(k); ++k)
            if (IsHideout(TypeOf(GarageAt(k))) && InsideGarage(GarageAt(k), p)) g = GarageAt(k);
        // its record is there already: the other game put the car away a moment ago, and its copy is not gone yet
        if (!g || RecordNear(StoreOf(g), Field<int16_t>(v, 0x32), p)) continue;
        uint8_t* place = FreePlace(StoreOf(g));
        if (!place) {
            LOGW("Garage %s is full: a car of another player there is not in the save", NameOf(g).c_str());
            continue;
        }
        StoreCar(place, v);
        place[0x10] &= (uint8_t)~0x1Fu;  // m_nStoredCarFlags: the proofs a copy has here alone (vehicles' SetProofs)
        g_forSave.push_back({StoreOf(g), {}});
        memcpy(g_forSave.back().second.data(), place, kStoredSize);
    }
    if (!g_forSave.empty()) LOGI("The save keeps %zu car(s) of garages opened in the other games", g_forSave.size());
}
void (*o_closeBeforeSave)() = nullptr;
void H_closeBeforeSave() {  // CGarages::CloseHideOutGaragesBeforeSave (CGarages::Save and the pause's saves)
    o_closeBeforeSave();
    auto& s = net::Net();
    if (s.Online() && s.IsHost()) KeepCopiesForSave();
}
bool (*o_genericSave)(int) = nullptr;
bool H_genericSave(int slot) {  // CGenericGameStorage::GenericSave: the copies' records out of the stores again
    bool ok = o_genericSave(slot);
    for (auto& [store, rec] : g_forSave)
        for (int k = 0; k < 4; ++k)
            if (uint8_t* place = store + k * kStoredSize; !memcmp(place, rec.data(), kStoredSize)) {
                memset(place, 0, kStoredSize);
                break;
            }
    g_forSave.clear();
    return ok;
}

// What CStoredCar::RestoreCar can make here: it asks the streaming for the model and every part unchecked (a model of a
// mod this game lacks), and CVehicle::SetRemap reads the model's four paintjobs at the index
bool Restorable(const uint8_t* car) {
    if (game::ModelType(RecordModel(car)) != 6) return false;  // a vehicle's model info
    for (int i = 0; i < 15; ++i) {                              // m_awCarMods, -1 for none
        int part = *(const int16_t*)(car + 0x14 + i * 2);
        // a tuning part's model (upgrades 1000-1193, as Vehicles' ApplyLook takes them): another kind of model there
        // went to CVehicle::AddVehicleUpgrade
        if (part != -1 && (part < 1000 || part > 1193 || !game::ModelExists(part))) return false;
    }
    int8_t paintjob = (int8_t)car[0x3A];
    return paintjob >= -1 && paintjob < 4;
}

// host: a partner's record into a free place of the store, and on its list
bool KeepForPartner(uint8_t* store, uint8_t owner, const uint8_t* rec) {
    uint8_t* place = Restorable(rec) ? FreePlace(store) : nullptr;
    if (!place) return false;
    memcpy(place, rec, kStoredSize);
    PartnerCar c{owner, {}};
    memcpy(c.record.data(), rec, kStoredSize);
    g_partnerCars[store].push_back(c);
    return true;
}

// host: the cars handed to a partner's game at its open garage, until that game says what came out (GARAGE_BACK); with
// no word in 30 s, or that player gone, they go back into the store
struct Handed {
    uint8_t to;
    uint8_t* store;
    std::vector<Record> cars;
    uint64_t ms;
};
std::vector<Handed> g_handed;
void TakeBack(const Handed& h, const char* why) {
    int back = 0;
    for (const auto& c : h.cars) back += KeepForPartner(h.store, h.to, c.data());
    LOGI("Garage: %d of %zu car(s) handed to player %d are back in the store (%s)", back, h.cars.size(), h.to, why);
}

void LoadModelNow(int model) {
    static auto request = game::Fn<void (*)(int, int)>("_ZN10CStreaming12RequestModelEii");
    static auto loadAll = game::Fn<void (*)(bool)>("_ZN10CStreaming22LoadAllRequestedModelsEb");
    if (!request || !loadAll || game::ModelLoaded(model)) return;
    request(model, 0x10);  // PRIORITY_REQUEST: the car holds it
    loadAll(false);
}

void HandleGarage(uint8_t from, Reader& r) {
    auto& s = net::Net();
    uint8_t op = r.U8(), index = r.U8();
    if (op == GARAGE_COUNT) {  // index: a house
        uint8_t n = r.U8();
        if (r.Ok() && from == s.HostId() && !s.IsHost() && index < kHouses && n <= 4) g_hostCount[index] = (int8_t)n;
        return;
    }
    uint8_t* g = GarageAt(OwnGarage(index));
    if (!r.Ok() || from == s.MyId() || !g || !IsHideout(TypeOf(g)) || !FindPlayerPed(-1)) return;
    if (op == GARAGE_STORE && s.IsHost()) {
        uint8_t n = r.U8(), *store = StoreOf(g);
        std::vector<int32_t> kept;
        bool full = false;
        for (int i = 0; i < n && i < 4; ++i) {
            int32_t h = r.I32();
            std::vector<uint8_t> rec = r.Bytes(kStoredSize);
            if (!r.Ok() || rec.size() != kStoredSize) break;
            if (KeepForPartner(store, from, rec.data())) kept.push_back(h);
            else full = true;
        }
        Writer w(proto::G_GARAGE);
        w.U8(GARAGE_KEPT);
        w.U8(index);
        w.U8((uint8_t)kept.size());
        for (int32_t h : kept) w.I32(h);
        w.U8(full ? 1 : 0);
        w.U8(from);  // the handles are that game's
        s.Send(proto::CH_RELIABLE, w);
        LOGI("Garage %s keeps %zu car(s) of player %d%s", NameOf(g).c_str(), kept.size(), from, full ? " (no room for more)" : "");
    } else if (op == GARAGE_KEPT && from == s.HostId() && !s.IsHost()) {
        uint8_t n = r.U8();
        std::vector<int32_t> kept;
        for (int i = 0; i < n && i < 4; ++i) kept.push_back(r.I32());
        bool full = r.U8() != 0;
        if (r.U8() != s.MyId() || !r.Ok()) return;
        int gone = 0;
        for (int32_t h : kept) {
            g_askedMs.erase(h);
            void* v = GetVehicle(h);
            if (!v || Occupied(v)) continue;
            game::Cmd(0x00A6).I(h).Run();  // DELETE_CAR: the vehicles' sync tells the host's game it is gone
            ++gone;
        }
        if (full) chat::Add(TR("Гараж хоста заполнен. Машина осталась снаружи.",
                               "The host's garage is full. The vehicle stays outside."), 0xFFC8C8C8);
        LOGI("Garage %s: the host keeps %d car(s) of ours now%s", NameOf(g).c_str(), gone, full ? ", no room for more" : "");
    } else if (op == GARAGE_BRING_OUT && s.IsHost()) {  // every car kept here goes to its game, ours too: out of our store
        uint8_t* store = StoreOf(g);
        std::vector<Record> cars;
        for (int k = 0; k < 4; ++k) {
            uint8_t* place = store + k * kStoredSize;
            if (!RecordModel(place)) continue;
            memcpy(cars.emplace_back().data(), place, kStoredSize);
            memset(place, 0, kStoredSize);
        }
        g_partnerCars.erase(store);
        if (cars.empty()) return;
        g_handed.push_back({from, store, cars, NowMs()});
        Writer w(proto::G_GARAGE);
        w.U8(GARAGE_CARS);
        w.U8(index);
        w.U8(from);  // they come out in that game alone
        w.U8((uint8_t)cars.size());
        for (auto& c : cars) w.Bytes(c.data(), kStoredSize);
        s.Send(proto::CH_RELIABLE, w);
        LOGI("Garage %s opened for player %d: %zu car(s) go out there", NameOf(g).c_str(), from, cars.size());
    } else if (op == GARAGE_CARS && from == s.HostId() && !s.IsHost()) {
        if (r.U8() != s.MyId()) return;
        uint8_t n = r.U8();
        alignas(8) uint8_t cars[4 * kStoredSize] = {}, kept[4 * kStoredSize] = {};  // kept: what cannot come out here
        for (int k = 0; k < n && k < 4; ++k) {
            std::vector<uint8_t> c = r.Bytes(kStoredSize);
            if (c.size() == kStoredSize) memcpy(cars + k * kStoredSize, c.data(), kStoredSize);
        }
        if (!r.Ok()) return;
        for (int k = 0; k < 4; ++k) {
            uint8_t* c = cars + k * kStoredSize;
            if (!RecordModel(c)) continue;
            // CStoredCar::RestoreCar makes nothing of a model not in memory yet (it only asks for it)
            if (Restorable(c)) LoadModelNow(RecordModel(c));
            else std::swap_ranges(c, c + kStoredSize, kept + k * kStoredSize);
        }
        o_restoreCars(g, cars);  // the game's own restore on the host's records: the cars are ours
        Writer w(proto::G_GARAGE);
        w.U8(GARAGE_BACK);
        w.U8(index);
        std::vector<uint8_t*> left;
        for (int k = 0; k < 4; ++k) {
            if (RecordModel(cars + k * kStoredSize)) left.push_back(cars + k * kStoredSize);
            if (RecordModel(kept + k * kStoredSize)) left.push_back(kept + k * kStoredSize);
        }
        w.U8((uint8_t)left.size());  // with none left too: the host waits for this word
        for (uint8_t* c : left) w.Bytes(c, kStoredSize);
        s.Send(proto::CH_RELIABLE, w);
        LOGI("Garage %s: %d car(s) of the host's store out here, %zu back", NameOf(g).c_str(), n - (int)left.size(), left.size());
    } else if (op == GARAGE_BACK && s.IsHost()) {
        uint8_t n = r.U8(), *store = StoreOf(g);
        std::erase_if(g_handed, [&](const Handed& h) { return h.to == from && h.store == store; });  // they came out there
        int back = 0;
        for (int k = 0; k < n && k < 4; ++k) {
            std::vector<uint8_t> c = r.Bytes(kStoredSize);
            if (r.Ok() && c.size() == kStoredSize && KeepForPartner(store, from, c.data())) ++back;
        }
        LOGI("Garage %s: %d car(s) back in the store", NameOf(g).c_str(), back);
    }
}

// a world loaded: what its stores hold is its own
bool (*o_genericLoad)(bool&) = nullptr;
bool H_genericLoad(bool& variablesLoaded) {
    bool ok = o_genericLoad(variablesLoaded);
    g_handed.clear();
    g_partnerCars.clear();
    g_askedMs.clear();
    return ok;
}

}  // namespace

void Install() {
    g_garages = (uint8_t*)game::Addr("_ZN8CGarages8aGaragesE");
    g_numGarages = (const int32_t*)game::Addr("_ZN8CGarages10NumGaragesE");
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    FindPlayerVehicle = game::Fn<void* (*)(int, bool)>("_Z17FindPlayerVehicleib");
    FindPlayerWanted = game::Fn<void* (*)(int)>("_Z16FindPlayerWantedi");
    Parole = game::Fn<void (*)(void*)>("_ZN7CWanted29ClearWantedLevelAndGoOnParoleEv");
    InsideGarage = game::Fn<bool (*)(void*, CVector)>("_ZN7CGarage19IsPointInsideGarageE7CVector");
    DistToBox = game::Fn<float (*)(void*, float, float)>("_ZN7CGarage32CalcDistToGarageRectangleSquaredEff");
    SlideOpen = game::Fn<bool (*)(void*)>("_ZN7CGarage13SlideDoorOpenEv");
    SlideClosed = game::Fn<bool (*)(void*)>("_ZN7CGarage15SlideDoorClosedEv");
    if (!g_garages || !FindPlayerPed || !FindPlayerVehicle || !FindPlayerWanted || !Parole || !InsideGarage || !DistToBox || !SlideOpen ||
        !SlideClosed)
        return;
    if (game::Hook("_ZN7CGarage6UpdateEi", (void*)HookUpdate, (void**)&o_update)) net::Net().SetHandler(proto::G_GARAGE_DOOR, HandleDoor);
    g_stores = (uint8_t*)game::Addr("_ZN8CGarages16aCarsInSafeHouseE");
    SafeHouseIndex = game::Fn<int (*)(int)>("_ZN8CGarages31FindSafeHouseIndexForGarageTypeEi");
    StoreCar = game::Fn<void (*)(void*, void*)>("_ZN10CStoredCar8StoreCarEP8CVehicle");
    GetVehicle = game::Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    g_sentCount.fill(-1);
    g_hostCount.fill(-1);
    if (!g_stores || !SafeHouseIndex || !StoreCar || !GetVehicle) {
        LOGW("Garages: the safe houses' stores are not known in this build, each game keeps its own");
        return;
    }
    bool ok = game::Hook("_ZN7CGarage32StoreAndRemoveCarsForThisHideOutEP10CStoredCari", (void*)H_storeCars, (void**)&o_storeCars) &&
              game::Hook("_ZN7CGarage25RestoreCarsForThisHideOutEP10CStoredCar", (void*)H_restoreCars, (void**)&o_restoreCars) &&
              game::Hook("_ZN8CGarages24CountCarsInHideoutGarageEh", (void*)H_countCars, (void**)&o_countCars);
    game::Hook("_ZN8CGarages29CloseHideOutGaragesBeforeSaveEv", (void*)H_closeBeforeSave, (void**)&o_closeBeforeSave);
    game::Hook("_ZN19CGenericGameStorage11GenericSaveEi", (void*)H_genericSave, (void**)&o_genericSave);
    game::Hook("_ZN19CGenericGameStorage11GenericLoadERb", (void*)H_genericLoad, (void**)&o_genericLoad);
    if (ok) net::Net().SetHandler(proto::G_GARAGE, HandleGarage);
}

void Update() {
    if (g_garages && InsideGarage) OutOfShutGarage();
    for (auto it = g_handed.begin(); it != g_handed.end();)
        if (NowMs() - it->ms > 30000) TakeBack(*it, "no word of them"), it = g_handed.erase(it);
        else ++it;
}

void TakeHostNames(std::vector<std::string> names) {
    if (names == g_hostNames || !g_garages) return;
    uint8_t their[256][proto::kMaxPlayers];  // the doors' words that came before the names, by the host's numbers
    memset(their, DOOR_NONE, sizeof their);
    for (int i = 0; i < kMaxGarages; ++i)
        if (int h = HostGarage(i); h >= 0) std::copy(std::begin(g_doors[i].their), std::end(g_doors[i].their), their[h]);
    g_hostNames = std::move(names);
    int moved = 0;
    for (int i = 0; i < kMaxGarages; ++i) {
        int h = HostGarage(i);
        moved += h != i;
        if (h >= 0) std::copy(std::begin(their[h]), std::end(their[h]), g_doors[i].their);
        else std::fill(std::begin(g_doors[i].their), std::end(g_doors[i].their), DOOR_NONE);
        g_doors[i].sent = 0xFF;
    }
    if (moved) LOGI("The host has %zu garages: %d of ours go by another number there", g_hostNames.size(), moved);
}

void OnPeerJoin() {
    for (Door& d : g_doors) d.sent = 0xFF;
    g_sentCount.fill(-1);  // the stores' counts go to it again
}

void OnPeerLeave(uint8_t id) {
    for (const Handed& h : g_handed)
        if (h.to == id) TakeBack(h, "its player left");
    std::erase_if(g_handed, [id](const Handed& h) { return h.to == id; });
    if (id >= proto::kMaxPlayers) return;
    for (Door& d : g_doors) d.their[id] = DOOR_NONE;
}

// The world goes: what its stores hold is the next world's own (the PC's OnGameStarted)
void OnWorldGone() {
    g_handed.clear();
    g_partnerCars.clear();
    g_askedMs.clear();
    g_forSave.clear();
}

void Clear() {
    for (Door& d : g_doors) d = Door{};
    for (const Handed& h : g_handed) TakeBack(h, "the session ended");
    g_handed.clear();
    g_partnerCars.clear();  // their records stay in the stores, the host's now (as a loaded world's are)
    g_askedMs.clear();
    g_sentCount.fill(-1);
    g_hostCount.fill(-1);
    g_hostNames.clear();
}

}  // namespace coop::garages
