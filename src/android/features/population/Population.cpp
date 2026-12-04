#include "features/population/Population.h"

#include <cmath>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Game.h"
#include "shared/net/Session.h"

namespace coop::population {

std::function<bool()> hostOnMission;
std::function<uint8_t()> sideSource;
void* (*toyOf)(uint8_t) = nullptr;

namespace {

using game::CVector;
using game::Field;

constexpr float kShareRadius = 60.0f, kShareRadiusOff = 90.0f;  // the host's people (40-55 m around it) cover both
constexpr float kKeepWithin = 100.0f;  // our ground (collision) is loaded about this far around our player
constexpr int kMatrix = 0x18, kArea = 0x4B, kHealth = 0x6AC, kPedFlags2 = 0x588, kTypeStatus = 0x5A;
constexpr int STATUS_WRECKED = 5;

bool g_suppress = false;  // our generation of people and traffic handed over to the host's
bool g_covered = false;   // near the host (wanted or not): the parked cars are the host's
void* (*FindPlayerPed)(int) = nullptr;
void* (*FindPlayerWanted)(int) = nullptr;

CVector Pos(void* e) {
    auto* m = Field<uint8_t*>(e, kMatrix);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 0x08);
}
float Dist2D(const CVector& a, float x, float y) { return std::hypot(a.x - x, a.y - y); }

// the nearest other player in that area within maxDist (2D), its place in x, y and its id
bool NearestRemote(const CVector& p, float maxDist, int8_t area, float& x, float& y, uint8_t* who = nullptr) {
    bool found = false;
    for (auto& [id, peer] : net::Net().Peers()) {
        float px, py, pz;
        int8_t a;
        int mode;
        if (id == net::Net().MyId() || !players::StateOf(id, px, py, pz, a, mode) || a != area) continue;
        if (float d = Dist2D(p, px, py); d < maxDist) {
            maxDist = d, x = px, y = py, found = true;
            if (who) *who = id;
        }
    }
    return found;
}
uint64_t g_carGivenMs = 0;

// ---- interiors (the PC's): the people of an interior come in the game of the player who is there first, the other
// game shows its copies. Ours came in second: none made here (CEntryExit::GenerateAmbientPeds, the attractors'
// CPopulation::GeneratePedsAtAttractors); both through the door at once: the host's game says it made them
// (G_INTERIOR_POP), and ours go.
int32_t* g_currArea = nullptr;  // CGame::currArea: the interior our game is in (or just came into)
bool g_guest = false;
int8_t g_hostPopArea = 0;
CVector g_hostPopAt{};
uint64_t g_hostPopMs = 0;
void* (*GetPed)(int) = nullptr;
void (*RemovePed)(void*) = nullptr;

float Dist3(const CVector& a, float x, float y, float z) { return std::sqrt((a.x - x) * (a.x - x) + (a.y - y) * (a.y - y) + (a.z - z) * (a.z - z)); }

bool OtherPlayerInside(const CVector& at) {
    int area = g_currArea ? *g_currArea : 0;
    if (!net::Net().Online() || area == 0) return false;
    for (auto& [id, peer] : net::Net().Peers()) {
        float x, y, z;
        int8_t a;
        int mode;
        if (id != net::Net().MyId() && players::StateOf(id, x, y, z, a, mode) && a == area && Dist3(at, x, y, z) < 80.0f) return true;
    }
    return false;
}

bool HostPopulated(int8_t area, const CVector& at) {
    return !net::Net().IsHost() && NowMs() - g_hostPopMs < 5000 && g_hostPopArea == area &&
           Dist3(at, g_hostPopAt.x, g_hostPopAt.y, g_hostPopAt.z) < 80.0f;
}

void (*o_ambient)(void*, const CVector&) = nullptr;
void HookAmbient(void* enex, const CVector& at) {
    auto& s = net::Net();
    if (!s.Online() || !g_currArea) return o_ambient(enex, at);
    int8_t area = (int8_t)*g_currArea;  // our player is still at the door outside, `at` is in the interior
    g_guest = OtherPlayerInside(at) || HostPopulated(area, at);
    if (g_guest) {
        LOGI("The interior's people are the other game's: none made here");
        return;
    }
    // the host's mission runs: its interiors hold who its script put there
    if (!s.IsHost() && hostOnMission && hostOnMission()) {
        LOGI("The host's mission runs: no people of our own in this interior");
        return;
    }
    o_ambient(enex, at);
    // two through the door at once: each saw the other still outside. The host says so (and with two or more
    // partners each of them, as the PC's)
    if (s.IsHost() || s.Peers().size() > 1) {
        Writer w(proto::G_INTERIOR_POP);
        w.I8(area);
        w.Vec({at.x, at.y, at.z});
        s.Send(proto::CH_RELIABLE, w);
    }
}

int (*o_attractors)(CVector, float, float, float, float, int, int) = nullptr;
int HookAttractors(CVector at, float r1, float r2, float r3, float r4, int dm, int count) {
    return OtherPlayerInside(at) ? 0 : o_attractors(at, r1, r2, r3, r4, dm, count);
}

// We came in together with the host (or a partner before us), each before the other's state said so: theirs stay, ours go
void HandleInteriorPop(uint8_t from, Reader& r) {
    static auto canDelete = game::Fn<bool (*)(void*)>("_ZN4CPed12CanBeDeletedEv");
    int8_t area = r.I8();
    Vec3 v = r.Vec();
    auto& s = net::Net();
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    // the host's word, or with two or more partners that of one who goes before ours (the PC's PartnerRank: by number)
    size_t partners = 0;
    for (auto& [id, peer] : s.Peers()) partners += id != s.HostId() && id != s.MyId();
    bool theirs = from == s.HostId() || (partners > 1 && from != s.MyId() && from < s.MyId());
    if (!r.Ok() || !theirs || s.IsHost() || !me || !std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) return;
    CVector at{v.x, v.y, v.z};
    g_hostPopArea = area, g_hostPopAt = at, g_hostPopMs = NowMs();
    CVector mine = Pos(me);
    if (g_guest || area == 0 || Field<int8_t>(me, kArea) != area || Dist3(mine, at.x, at.y, at.z) > 80.0f || !GetPed || !RemovePed ||
        !canDelete)
        return;
    int n = 0;
    for (int h : game::PoolHandles("_ZN6CPools11ms_pPedPoolE")) {
        void* ped = GetPed(h);
        if (!ped || ped == me || Field<uint32_t>(ped, 0x720) <= 1 || Field<uint8_t>(ped, 0x548) != 1 ||  // a player, not the game's
            (Field<uint8_t>(ped, 0x585) & 1) || players::CopyOf(ped) >= 0)
            continue;
        uint16_t id = peds::NetIdOf(ped);
        CVector p = Pos(ped);
        if ((id && !peds::OwnedByUs(id)) || Dist3(p, at.x, at.y, at.z) > 80.0f || !canDelete(ped)) continue;
        RemovePed(ped);  // the host's copies of ours go as they vanish (entities/ped)
        ++n;
    }
    g_guest = true;
    LOGI("Came into interior %d with player %d: its game's people stay, ours (%d) go", area, from, n);
}

uint8_t* g_players = nullptr;    // CWorld::Players: CPlayerInfo 0x1D8 each, m_pRemoteVehicle at +0xE0
float* g_fadeAlpha = nullptr;    // TheCamera's fade alpha (CCamera::GetScreenFadeStatus: +0xC28, 255 dark)
uint8_t* g_countPeds = nullptr;  // CPopulation::m_CountDownToPedsAtStart
uint8_t* g_countCars = nullptr;  // CCarCtrl::CountDownToCarsAtStart

// Whose people and cars cover two players together (the PC's UpdateSuppression): the host's, and while a joint side
// activity runs, its leader's (a taxi job's fares, a pimp's clients and a vigilante's targets are the leading game's own:
// led by a partner near the host, the job had none, the PC's #2). A remote-controlled toy: the engine makes the people
// and cars around it (FindPlayerCentreOfWorld), not around its player (the PC's 31.10, both CJs on Zero's roof). Two
// partners together away from the host: the people of the first of them, or the street had both games' at once.
void UpdateSuppression() {
    void* me = FindPlayerPed(-1);
    auto& s = net::Net();
    bool want = false, covered = false;
    uint8_t lead = sideSource ? sideSource() : 0xFF;
    uint8_t source = lead != 0xFF ? lead : s.HostId();
    if (s.Online() && me && source != s.MyId()) {
        float limit = g_suppress || g_covered ? kShareRadiusOff : kShareRadius;
        void* ownToy = g_players ? Field<void*>(g_players, 0xE0) : nullptr;
        CVector ours = Pos(ownToy ? ownToy : me);
        int8_t myArea = Field<int8_t>(me, kArea);
        auto covers = [&](uint8_t id, float& x, float& y) {
            float z;
            int8_t area;
            int mode;
            if (!players::StateOf(id, x, y, z, area, mode) || area != myArea) return false;
            if (void* toy = toyOf ? toyOf(id) : nullptr) {
                CVector t = Pos(toy);
                x = t.x, y = t.y;
            }
            return Dist2D(ours, x, y) < limit;
        };
        float sx = 0, sy = 0;
        covered = covers(source, sx, sy);
        for (auto& [id, peer] : s.Peers()) {
            float x = 0, y = 0;
            if (covered || source != s.HostId() || id == source || id == s.MyId() || id > s.MyId() || !covers(id, x, y)) continue;
            float hx = 0, hy = 0, hz = 0;
            int8_t harea = 0;
            int hmode = -1;
            bool byHost = players::StateOf(s.HostId(), hx, hy, hz, harea, hmode) && harea == myArea && std::hypot(hx - x, hy - y) < limit;
            if (!byHost) covered = true, source = id;  // that one makes its own
        }
        void* wanted = FindPlayerWanted ? FindPlayerWanted(-1) : nullptr;
        want = covered && (!wanted || Field<int32_t>(wanted, 0x2C) == 0);  // CWanted::m_nWantedLevel
        // indoors during the host's mission: its interiors hold who its script put there (the game fills a house's
        // chairs by the density, and "Home Invasion" had people standing about in the partner's house)
        if (!s.IsHost() && myArea != 0 && hostOnMission && hostOnMission()) want = true;
    }
    static bool wantedThere = false;
    if (covered && !want && !wantedThere) LOGI("Our player is wanted near player %d: our traffic and police, that game's parked cars", source);
    wantedThere = covered && !want;
    // a guest in an interior: the first comer's game keeps making its people while that one is inside
    if (s.Online() && me) {
        if (Field<int8_t>(me, kArea) == 0) g_guest = false;
        else want = want || (g_guest && OtherPlayerInside(Pos(me)));
    }
    if (want != g_suppress) LOGI("Population generation %s (player %d's)", want ? "handed over" : "local", want ? source : s.MyId());
    // The engine adds one person a frame at the edge of view: the empty streets around would fill slowly. The countdowns
    // of a game's start (and of a respawn) fill them at once, but they place people 10 m away in view and park cars next
    // to the player: only behind a dark screen, and not indoors (the PC's: the countdown filled the house of "Home
    // Invasion" behind its fades).
    if (g_suppress && !want && me && Field<int8_t>(me, kArea) == 0 && g_fadeAlpha && *g_fadeAlpha > 200.0f && g_countPeds && g_countCars)
        *g_countPeds = 2, *g_countCars = 2;
    g_suppress = want;
    g_covered = covered;
}

void (*o_popUpdate)(bool) = nullptr;
void HookPopUpdate(bool generate) { o_popUpdate(generate && !g_suppress); }

void (*o_randomCars)() = nullptr;
void HookRandomCars() {
    if (!g_suppress) o_randomCars();
}

void (*o_carGenerators)() = nullptr;
void HookCarGenerators() {
    if (!g_suppress && !g_covered) o_carGenerators();
}

// Our person the other player is near stays while our ground is under it; managed from that player's place otherwise
// (the game drops one far from the centre it is given). Fading out (REMOVE_CHAR_ELEGANTLY, the second flags' bit 3): as
// the game does.
void (*o_managePed)(void*, const CVector&) = nullptr;
void HookManagePed(void* ped, const CVector& centre) {
    if (net::Net().Online() && ped && !(Field<uint32_t>(ped, kPedFlags2) & 8)) {
        CVector p = Pos(ped);
        float local = Dist2D(p, centre.x, centre.y), x = 0, y = 0;
        uint8_t who = 0;
        bool remote = NearestRemote(p, local, Field<int8_t>(ped, kArea), x, y, &who);
        // far from our player and clearly nearer the other one: the other game keeps it (the margin keeps it from going
        // back and forth between two players together); past our ground even in view
        if (remote && local > 60.0f && Dist2D(p, x, y) < local - 30.0f && players::Live(who) &&
            peds::QueueGiveAway(ped, who, local >= kKeepWithin))
            return;
        // the other player still needs it (next to it, or in its view: the engine's culling knows only our camera, and off
        // it and over 25 m a person went in 4 s in front of the other player, the PC's) while our ground is under it
        if (local < kKeepWithin && Field<float>(ped, kHealth) > 0.0f &&
            ((remote && Dist2D(p, x, y) < 50.0f) || players::OtherSees(p.x, p.y, p.z, Field<int8_t>(ped, kArea), 60.0f)))
            return;
        if (remote && local < kKeepWithin) {
            CVector there{x, y, p.z};
            return o_managePed(ped, there);
        }
    }
    o_managePed(ped, centre);
}

// our car the other player is near (140 m) stays while our ground is under it; a wreck goes as usual
void (*o_possiblyRemove)(void*) = nullptr;
void HookPossiblyRemove(void* v) {
    void* me = net::Net().Online() && FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (me && v && (Field<uint8_t>(v, kTypeStatus) >> 3) != STATUS_WRECKED) {
        CVector p = Pos(v), mine = Pos(me);
        float x, y;
        uint8_t who = 0;
        if (NearestRemote(p, 140.0f, Field<int8_t>(v, kArea), x, y, &who)) {
            float local = Dist2D(p, mine.x, mine.y);
            if (local < kKeepWithin) return;
            // Past our ground and clearly nearer the other player: to its game, one a second. The game makes its traffic
            // around its camera: one far from our player (a cutscene, the host's scene watched through its camera) made
            // cars "far" at once, which went to the other game and were made again, 299 in 4 minutes into the host's
            // full pool (the PC's #6). Given only with our camera by our player and the other player looking at it.
            static auto* camera = (const uint8_t*)game::Addr("TheCamera");
            auto* cm = camera ? Field<uint8_t*>(camera, kMatrix) : nullptr;
            CVector cam = cm ? *(CVector*)(cm + 0x30) : camera ? Field<CVector>(camera, 0x08) : mine;
            bool camHere = std::sqrt((cam.x - mine.x) * (cam.x - mine.x) + (cam.y - mine.y) * (cam.y - mine.y) +
                                     (cam.z - mine.z) * (cam.z - mine.z)) < 50.0f;
            if (camHere && Dist2D(p, x, y) < local - 40.0f && players::OtherSees(p.x, p.y, p.z, Field<int8_t>(v, kArea), 140.0f) &&
                players::Live(who)) {
                if (NowMs() - g_carGivenMs < 1000) return;  // kept till its turn
                if (vehicles::QueueGiveAway(v, who)) {
                    g_carGivenMs = NowMs();
                    return;
                }
            }
        }
    }
    o_possiblyRemove(v);
}

// Through a door this game deletes all its passers-by (CEntryExit::TransitionFinished -> CPopulation::RemoveAllRandomPeds,
// its only caller here): the street around the other player emptied whenever our player entered a shop, and the
// interior's people vanished for the one who stayed inside when the other walked out (the PC's). Those near the other
// player go to its game first.
void (*o_removeAllRandom)() = nullptr;
void HookRemoveAllRandom() {
    static auto canDelete = game::Fn<bool (*)(void*)>("_ZN4CPed12CanBeDeletedEv");
    void* me = net::Net().Online() && FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    for (int h : me && GetPed && canDelete ? game::PoolHandles("_ZN6CPools11ms_pPedPoolE") : std::vector<int>{}) {
        void* ped = GetPed(h);
        uint16_t id = ped ? peds::NetIdOf(ped) : 0;
        // ours, the game's (PED_GAME), alive, on foot, not fading out, deletable
        if (!ped || ped == me || !id || !peds::OwnedByUs(id) || Field<uint8_t>(ped, 0x548) != 1 || Field<float>(ped, kHealth) <= 0.0f ||
            (Field<uint8_t>(ped, 0x585) & 1) || (Field<uint32_t>(ped, kPedFlags2) & 8) || !canDelete(ped))
            continue;
        // our player is in the new area already while it still stands at the door: a street person is the street's (the
        // PC's AreaOf: interiors lie high above the map, a person up there by our player inside is in our area)
        CVector p = Pos(ped), mine = Pos(me);
        int8_t area = game::TrueArea(ped);
        if (area == 0 && p.z >= 500.0f && Field<int8_t>(me, kArea) != 0 && Dist3(p, mine.x, mine.y, mine.z) < 80.0f)
            area = Field<int8_t>(me, kArea);
        float x, y;
        uint8_t who = 0;
        // at once (the queue's next frame is too late: the game deletes it right after)
        if (NearestRemote(p, 60.0f, area, x, y, &who) && players::Live(who) && peds::CanGiveWithCar(ped)) peds::GiveWithCar(ped, who);
    }
    o_removeAllRandom();
}

// A house's people (InteriorGroup_c::SetupHousePeds, its family about the furniture) and a shop's
// (SetupShopPeds; the PC's one SetupPeds is split in two here, InteriorGroup_c::Update calls both): none while the other
// player is inside (InteriorGroup_c::Update asks again every frame), none during the host's mission.
bool InteriorPeopleOff() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    auto& s = net::Net();
    if (!s.Online() || !me) return false;
    if (!s.IsHost() && hostOnMission && hostOnMission()) return true;
    return OtherPlayerInside(Pos(me));
}
void (*o_housePeds)(void*) = nullptr;
void HookHousePeds(void* group) {
    if (!InteriorPeopleOff()) o_housePeds(group);
}
void (*o_shopPeds)(void*) = nullptr;
void HookShopPeds(void* group) {
    if (!InteriorPeopleOff()) o_shopPeds(group);
}

// This game judges a new person's or car's spot by its own camera alone: the other player nearby saw people appear 5-45 m
// in front of it and cars just ahead, the police "out of nowhere" (the PC's 27.10). A spot in its view waits for the next
// try, as one in ours. CPedPlacement::IsPositionClearForPed is asked by others too: only CPopulation::AddToPopulation's
// two calls give up on "not clear" (the PC's two call sites), told by the caller's place.
int g_skipped[2] = {};  // spots skipped for the other player's view: people, cars (logged every 10 s)
uint64_t g_skippedMs = 0;
uintptr_t g_addToPopulation = 0;
size_t g_addToPopulationSize = 0;
bool SeenByOther(const CVector& p, float within) {
    void* me = net::Net().Online() && FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me || !players::OtherSees(p.x, p.y, p.z, Field<int8_t>(me, kArea), within)) return false;
    ++g_skipped[within > 50.0f ? 1 : 0];
    if (NowMs() - g_skippedMs > 10000) {
        LOGD("Spots in the other player's view skipped: %d for people, %d for cars", g_skipped[0], g_skipped[1]);
        g_skipped[0] = g_skipped[1] = 0;
        g_skippedMs = NowMs();
    }
    return true;
}
bool (*o_clearForPed)(const CVector&, float, int, void**, bool, bool, bool) = nullptr;
bool HookClearForPed(const CVector& p, float r, int n, void** out, bool cars, bool peds, bool objects) {
    auto from = (uintptr_t)__builtin_return_address(0);
    bool population = g_addToPopulation && from >= g_addToPopulation && from < g_addToPopulation + g_addToPopulationSize;
    return !(population && SeenByOther(p, 42.5f)) && o_clearForPed(p, r, n, out, cars, peds, objects);
}
// CCarCtrl::GenerateCarCreationCoors2: the spot of a random car, the police, an ambulance or a fire engine
// (GenerateOneRandomCar, GenerateOneEmergencyServicesCar) and a gang war's wave (CGangWars::CreateAttackWave): all its
// callers here, as the PC's three
bool (*o_carCoors)(CVector, float, float, float, bool, float, float, CVector*, void*, void*, float*, bool, bool) = nullptr;
bool HookCarCoors(CVector at, float r, float dx, float dy, bool anyDir, float a6, float a7, CVector* out, void* node1, void* node2,
                  float* dist, bool invert, bool room) {
    return o_carCoors(at, r, dx, dy, anyDir, a6, a7, out, node1, node2, dist, invert, room) && !(out && SeenByOther(*out, 90.0f));
}

// A car generator makes its car out of its own player's way (CCarGenerator::CheckIfWithinRangeOfAnyPlayers) and nobody
// else's: the burglary van came up 2 m from the other player, inside the van of their joint burglary there, the two blew
// up and the job failed (the PC's 03.11). Its car waits while the other player is by its spot or sees it, as a random
// car's spot does. CCarGenerator's place: three int16 eighths of a metre from +0x04 (CompressedLargeVector), as the PC's.
bool (*o_carGenBlockage)(void*, int) = nullptr;
bool HookCarGenBlockage(void* gen, int model) {
    if (o_carGenBlockage(gen, model)) return true;
    if (!net::Net().Online() || !FindPlayerPed || !FindPlayerPed(-1)) return false;
    CVector at{Field<int16_t>(gen, 0x04) / 8.0f, Field<int16_t>(gen, 0x06) / 8.0f, Field<int16_t>(gen, 0x08) / 8.0f};
    float x, y;
    if (!NearestRemote(at, 20.0f, 0, x, y) && !SeenByOther(at, 90.0f)) return false;
    static uint64_t toldMs = 0;
    if (NowMs() - toldMs > 30000) toldMs = NowMs(), LOGI("A car generator's car (model %d) waits: the other player is by its spot or sees it", model);
    return true;
}

}  // namespace

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    FindPlayerWanted = game::Fn<void* (*)(int)>("_Z16FindPlayerWantedi");
    if (!FindPlayerPed) return;
    bool ok = game::Hook("_ZN11CPopulation6UpdateEb", (void*)HookPopUpdate, (void**)&o_popUpdate);
    ok &= game::Hook("_ZN8CCarCtrl18GenerateRandomCarsEv", (void*)HookRandomCars, (void**)&o_randomCars);
    ok &= game::Hook("_ZN17CTheCarGenerators7ProcessEv", (void*)HookCarGenerators, (void**)&o_carGenerators);
    ok &= game::Hook("_ZN11CPopulation9ManagePedEP4CPedRK7CVector", (void*)HookManagePed, (void**)&o_managePed);
    ok &= game::Hook("_ZN8CCarCtrl21PossiblyRemoveVehicleEP8CVehicle", (void*)HookPossiblyRemove, (void**)&o_possiblyRemove);
    g_currArea = (int32_t*)game::Addr("_ZN5CGame8currAreaE");
    GetPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    RemovePed = game::Fn<void (*)(void*)>("_ZN11CPopulation9RemovePedEP4CPed");
    ok &= game::Hook("_ZN10CEntryExit19GenerateAmbientPedsERK7CVector", (void*)HookAmbient, (void**)&o_ambient);
    ok &= game::Hook("_ZN11CPopulation24GeneratePedsAtAttractorsE7CVectorffffii", (void*)HookAttractors, (void**)&o_attractors);
    net::Net().SetHandler(proto::G_INTERIOR_POP, HandleInteriorPop);
    g_players = (uint8_t*)game::Addr("_ZN6CWorld7PlayersE");
    if (auto* camera = (uint8_t*)game::Addr("TheCamera")) g_fadeAlpha = (float*)(camera + 0xC28);
    g_countPeds = (uint8_t*)game::Addr("_ZN11CPopulation24m_CountDownToPedsAtStartE");
    g_countCars = (uint8_t*)game::Addr("_ZN8CCarCtrl22CountDownToCarsAtStartE");
    g_addToPopulation = game::Addr("_ZN11CPopulation15AddToPopulationEffff");
    g_addToPopulationSize = 3944;  // its size in this build's symbols
    ok &= game::Hook("_ZN11CPopulation19RemoveAllRandomPedsEv", (void*)HookRemoveAllRandom, (void**)&o_removeAllRandom);
    ok &= game::Hook("_ZN15InteriorGroup_c14SetupHousePedsEv", (void*)HookHousePeds, (void**)&o_housePeds);
    ok &= game::Hook("_ZN15InteriorGroup_c13SetupShopPedsEv", (void*)HookShopPeds, (void**)&o_shopPeds);
    ok &= game::Hook("_ZN13CPedPlacement21IsPositionClearForPedERK7CVectorfiPP7CEntityhhh", (void*)HookClearForPed, (void**)&o_clearForPed);
    ok &= game::Hook("_ZN8CCarCtrl25GenerateCarCreationCoors2E7CVectorfffbffPS0_P12CNodeAddressS3_Pfbb", (void*)HookCarCoors,
                     (void**)&o_carCoors);
    ok &= game::Hook("_ZN13CCarGenerator16CheckForBlockageEi", (void*)HookCarGenBlockage, (void**)&o_carGenBlockage);
    if (!ok) LOGW("population: some of the game's calls could not be hooked");
}

void Update() {
    if (FindPlayerPed) UpdateSuppression();
}

void Clear() {
    if (g_suppress) LOGI("Population generation our own");
    g_suppress = g_covered = g_guest = false;
    g_hostPopMs = 0;
}

}  // namespace coop::population
