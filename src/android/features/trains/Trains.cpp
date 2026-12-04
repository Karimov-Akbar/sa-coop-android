#include "features/trains/Trains.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>
#include <set>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/vehicle/StateAge.h"
#include "shared/game/Game.h"
#include "shared/game/Streaming.h"
#include "shared/net/Session.h"

namespace coop::trains {

bool (*hostOnMission)() = nullptr;

namespace {

using game::CVector;
using game::Field;

enum : uint8_t { TRAIN_STATE = 1, TRAIN_GONE = 2, TRAIN_DRIVE = 3, TRAIN_ENTER = 4 };
constexpr int kSpeed = 0x75C, kRail = 0x760, kFlags = 0x770, kTrack = 0x778, kNext = 0x798;
constexpr int kMatrix = 0x18, kArea = 0x4B, kSubclass = 0x738, kDoorLock = 0x684, kSubclassTrain = 6;
constexpr uint16_t kFrontCarriage = 0x8, kClockwise = 0x40, kMissionTrain = 0x20;  // CTrain::DoTrainGenerationAndRemoval keeps a mission's
// CVehicle's driver 0x5A0; CPed's type 0x720 (0 and 1 the players), its intelligence 0x538 (CTaskManager at +8, the
// primary tasks first); CTaskComplexEnterCar's vehicle 0x18 (its constructor)
constexpr int kDriver = 0x5A0, kPedType = 0x720, kIntel = 0x538, kEnterTarget = 0x18, TASK_ENTER_CAR_AS_DRIVER = 701;
constexpr int kTrainModels[] = {449, 537, 538, 569, 570, 590};  // tram, freight, streak and their carriages
constexpr float kSendWithin = 300.0f, kOwnRandomFrom = 220.0f;

using CreateTrainFn = void (*)(CVector, bool, uint32_t, void**, void**, int32_t, int32_t, bool);
CreateTrainFn o_create = nullptr;   // the game's (our copies are made by it directly: not ours)
CreateTrainFn Create = nullptr;
void (*RemoveOne)(void*) = nullptr;       // CTrain::RemoveOneMissionTrain
void (*DisableRandom)(bool) = nullptr;    // CTrain::DisableRandomTrains
void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
void* (*GetVehicle)(int) = nullptr;
const int32_t* g_numNodes = nullptr;      // NumTrackNodes[4]
const uint8_t* const* g_nodes = nullptr;  // pTrackNodes[4]: x, y, z in 1/8 m, 10 bytes each

// The six were never in memory at once on the phone: asked for with KEEP_IN_MEMORY alone, each was unloaded again as one
// nothing uses (five of the six missing every 5 s in the logs of 29.11 and 30.11.2026, a PC host's train never shown). So
// they are held as a mission's (game::HoldModel) until the copy is made or no train has waited for 15 s.
bool g_held[std::size(kTrainModels)] = {};
uint64_t g_heldMs = 0;
void LetModelsGo() {
    for (size_t i = 0; i < std::size(kTrainModels); ++i)
        if (g_held[i]) game::LetModelGo(kTrainModels[i]), g_held[i] = false;
    g_heldMs = 0;
}

std::map<void*, uint8_t> g_kinds;  // ours: engines CTrain::CreateMissionTrain made, and their kind
std::map<void*, uint16_t> g_ids;
uint16_t g_nextId = 1;
uint64_t g_sendMs = 0;
// Where a copy is now is its state's distance moved on by the state's age. Counted from the state's arrival, each
// uneven arrival put the copy back or on by its speed times the difference: a player riding the host's train in
// "Catalyst" saw it and its crates go back and forth (the PC's 29.11). A state carries its sender's clock after its
// fields (a build without it is read as before), and the age is the vehicles' one (StateAge.h).
struct Copy {
    void* engine;
    uint8_t kind;
    float rail, speed;
    uint64_t ms;
    stateage::Clock clock = {};
    uint32_t sent = 0;
    bool timed = false;  // the sender's clock came with the last state
    uint64_t pulledMs = 0;  // our last pull of the copy toward its owner's train (Update)
};
std::map<uint32_t, Copy> g_copies;  // by owner << 16 | its id
bool g_randomOff = false;           // we switched the random trains off
// ours another game's player drives (its copy there): where that game has it, and whether it was a mission's before
struct Driven {
    float rail = 0, speed = 0;
    uint64_t ms = 0;
    bool wasMission = false;
};
std::map<void*, Driven> g_driven;
void* g_entering = nullptr;  // the copy our player last set off into
int (*GetVehicleRef)(void*) = nullptr;

CVector Pos(void* e) {
    auto* m = Field<uint8_t*>(e, kMatrix);
    return m ? *(CVector*)(m + 0x30) : CVector{};
}
std::set<void*> LiveVehicles() {
    std::set<void*> out;
    for (int h : game::PoolHandles("_ZN6CPools15ms_pVehiclePoolE"))
        if (void* v = GetVehicle(h)) out.insert(v);
    return out;
}
bool IsEngine(const std::set<void*>& live, void* t) {
    return t && live.count(t) && Field<int32_t>(t, kSubclass) == kSubclassTrain && (Field<uint16_t>(t, kFlags) & kFrontCarriage);
}

void HookCreate(CVector pos, bool clockwise, uint32_t kind, void** first, void** last, int32_t node, int32_t track, bool mission) {
    o_create(pos, clockwise, kind, first, last, node, track, mission);
    if (first && *first) g_kinds[*first] = (uint8_t)kind;
}

// CTrain::CreateMissionTrain without a node takes the nearest of all four tracks: the owner's own track keeps it there
int NearestNode(int track, const CVector& p) {
    int n = g_numNodes ? g_numNodes[track] : 0;
    const uint8_t* nodes = g_nodes ? g_nodes[track] : nullptr;
    int best = -1;
    float bestD = 1e30f;
    for (int i = 0; nodes && i < n; ++i) {
        auto* xyz = (const int16_t*)(nodes + (size_t)i * 10);
        float dx = xyz[0] / 8.0f - p.x, dy = xyz[1] / 8.0f - p.y, dz = xyz[2] / 8.0f - p.z;
        if (float d = dx * dx + dy * dy + dz * dz; d < bestD) bestD = d, best = i;
    }
    return best;
}

void RemoveCopy(const std::set<void*>& live, const Copy& c) {
    if (IsEngine(live, c.engine) && RemoveOne) RemoveOne(c.engine);
}

void SendOurs() {
    std::set<void*> live = LiveVehicles();
    for (auto it = g_kinds.begin(); it != g_kinds.end();) {
        void* t = it->first;
        auto id = g_ids.find(t);
        if (!IsEngine(live, t)) {
            if (id != g_ids.end()) {
                Writer w(proto::G_TRAIN);
                w.U8(TRAIN_GONE);
                w.U16(id->second);
                net::Net().Send(proto::CH_RELIABLE, w);
                g_ids.erase(id);
            }
            it = g_kinds.erase(it);
            continue;
        }
        if (id == g_ids.end()) id = g_ids.emplace(t, g_nextId++).first;
        CVector p = Pos(t);
        if (players::OthersDistance(p.x, p.y, p.z, 0) > kSendWithin) {
            ++it;
            continue;
        }
        Writer w(proto::G_TRAIN);
        w.U8(TRAIN_STATE);
        w.U16(id->second);
        w.U8(it->second);
        w.I8(Field<int8_t>(t, kTrack));
        w.U8((Field<uint16_t>(t, kFlags) & kClockwise) ? 1 : 0);
        w.F32(Field<float>(t, kRail));
        w.F32(Field<float>(t, kSpeed));
        w.Vec({p.x, p.y, p.z});
        w.U32((uint32_t)NowMs());  // the state's age at the other end (Copy)
        net::Net().Send(proto::CH_STATE, w);
        ++it;
    }
}

bool WeDrive(void* t) {
    void* me = FindPlayerPed(-1);
    return me && (Field<uint8_t>(me, 0x585) & 1) && Field<void*>(me, 0x708) == t && Field<void*>(t, kDriver) == me;
}

void* OursById(const std::set<void*>& live, uint16_t id) {
    for (auto& [t, i] : g_ids)
        if (i == id && IsEngine(live, t)) return t;
    return nullptr;
}

// the other player at the wheel of its copy of our train: where it drives it, or its walk to the cab (the PC's
// HandleDriver: with no word there its copy followed its owner up the step and dropped back)
void HandleDriver(uint8_t from, uint8_t op, uint16_t id, Reader& r) {
    uint8_t owner = r.U8();
    std::set<void*> live = LiveVehicles();
    void* t = r.Ok() && owner == net::Net().MyId() ? OursById(live, id) : nullptr;
    if (!t || WeDrive(t)) return;  // ours at its wheel here: ours drives
    if (op == TRAIN_ENTER) {
        if (players::EnterAsDriver(from, GetVehicleRef(t))) LOGI("Player %d gets into our train %d", from, id);
        return;
    }
    float rail = r.F32(), speed = r.F32();
    if (!r.Ok() || !std::isfinite(rail) || !std::isfinite(speed) || std::fabs(rail) > 1e6f || std::fabs(speed) > 50.0f) return;
    Driven& d = g_driven[t];
    if (!d.ms) {
        d.wasMission = (Field<uint16_t>(t, kFlags) & kMissionTrain) != 0;
        LOGI("Player %d drives our train %d", from, id);
    }
    d.rail = rail, d.speed = speed, d.ms = NowMs();
}

// our player sets off into the cab of a copy: the copy of our player there walks in too
void SendEntering(void* me) {
    auto* intel = Field<uint8_t*>(me, kIntel);
    void* task = nullptr;
    for (int i = 0; intel && i < 5 && !task; ++i) task = Field<void*>(intel, 8 + i * 8);  // the active primary task
    void* target = nullptr;
    if (task && ((int (*)(void*))(*(void***)task)[5])(task) == TASK_ENTER_CAR_AS_DRIVER) target = Field<void*>(task, kEnterTarget);
    if (target == g_entering) return;
    g_entering = target;
    for (auto& [key, c] : g_copies)
        if (target && c.engine == target && Field<int32_t>(target, kDoorLock) == 1) {  // open: no player drives it there
            Writer w(proto::G_TRAIN);
            w.U8(TRAIN_ENTER);
            w.U16((uint16_t)key);
            w.U8((uint8_t)(key >> 16));
            net::Net().Send(proto::CH_RELIABLE, w);
        }
}

void SendDriven(const std::set<void*>& live) {
    for (auto& [key, c] : g_copies)
        if (IsEngine(live, c.engine) && WeDrive(c.engine)) {
            Writer w(proto::G_TRAIN);
            w.U8(TRAIN_DRIVE);
            w.U16((uint16_t)key);
            w.U8((uint8_t)(key >> 16));
            w.F32(Field<float>(c.engine, kRail));
            w.F32(Field<float>(c.engine, kSpeed));
            net::Net().Send(proto::CH_STATE, w);
        }
}

void ForgetDriven() {  // our trains are their own again
    std::set<void*> live = LiveVehicles();
    for (auto& [t, d] : g_driven)
        if (IsEngine(live, t) && !d.wasMission) Field<uint16_t>(t, kFlags) &= ~kMissionTrain;
    g_driven.clear();
    g_entering = nullptr;
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    uint16_t id = r.U16();
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!r.Ok() || !me || from == net::Net().MyId()) return;
    if (op == TRAIN_DRIVE || op == TRAIN_ENTER) return HandleDriver(from, op, id, r);
    if (op != TRAIN_STATE && op != TRAIN_GONE) return;
    uint32_t key = (uint32_t)from << 16 | id;
    auto it = g_copies.find(key);
    std::set<void*> live = LiveVehicles();
    if (op == TRAIN_GONE) {
        if (it != g_copies.end()) RemoveCopy(live, it->second), g_copies.erase(it);
        return;
    }
    uint8_t kind = r.U8();
    int8_t track = r.I8();
    bool clockwise = r.U8() != 0;
    float rail = r.F32(), speed = r.F32();
    Vec3 p = r.Vec();
    bool timed = r.Remaining() >= 4;
    uint32_t sent = timed ? r.U32() : 0;
    if (!r.Ok() || kind > 15 || track < 0 || track > 3) return;  // CTrain's kinds and tracks
    // CTrain::ProcessControl brings the distance back onto the track a length at a time: NaN or a huge one froze it
    if (!std::isfinite(rail) || !std::isfinite(speed) || std::fabs(rail) > 1e6f || std::fabs(speed) > 50.0f) return;
    if (it != g_copies.end() && (it->second.kind != kind || !IsEngine(live, it->second.engine))) {
        RemoveCopy(live, it->second);
        g_copies.erase(it);
        it = g_copies.end();
    }
    if (it == g_copies.end()) {
        static std::map<uint32_t, uint64_t> told;  // why a train is not copied, every 5 s
        auto notYet = [&](const std::string& why) {
            if (uint64_t& at = told[key]; NowMs() - at > 5000)
                at = NowMs(), LOGI("Train %d of player %d (kind %d, track %d): no copy yet, %s", id, from, kind, track, why.c_str());
        };
        CVector at{p.x, p.y, p.z}, mine = Pos(me);
        if (std::hypot(at.x - mine.x, at.y - mine.y) > kSendWithin || Field<int8_t>(me, kArea) != 0) return;
        int node = NearestNode(track, at);
        if (node < 0) return notYet("no such track here");
        std::string missing;  // asked in the background: the copy comes with a later state
        for (size_t i = 0; i < std::size(kTrainModels); ++i) {
            if (game::HoldModel(kTrainModels[i])) g_held[i] = true;
            if (!game::ModelLoaded(kTrainModels[i])) missing += " " + std::to_string(kTrainModels[i]);
        }
        g_heldMs = NowMs();
        if (!missing.empty()) return notYet("its models load:" + missing);
        if (!game::PoolRoom("_ZN6CPools15ms_pVehiclePoolE", game::kKeepVehicles + 8)) return notYet("no room in the vehicle pool");
        void *first = nullptr, *last = nullptr;
        Create(at, clockwise, kind, &first, &last, node, track, true);
        if (!first) return notYet("the game made none");
        live = LiveVehicles();
        for (void* t = first; t && live.count(t); t = Field<void*>(t, kNext)) Field<int32_t>(t, kDoorLock) = 2;  // driven in its game
        it = g_copies.emplace(key, Copy{first, kind, rail, speed, NowMs()}).first;
        LetModelsGo();  // its carriages use them now
        LOGI("Train %d of player %d (kind %d, track %d) copied", id, from, kind, track);
    }
    it->second.rail = rail;
    it->second.speed = speed;
    it->second.ms = NowMs();
    it->second.timed = timed;
    if (timed) stateage::Arrived(it->second.clock, sent, it->second.ms), it->second.sent = sent;
}

// a partner near the host makes no random trains: the host's game makes them for both
void SwitchRandom(void* me) {
    auto& s = net::Net();
    bool off = false;
    if (!s.IsHost()) {
        int h = players::HandleOf(s.HostId());
        void* host = h >= 0 ? GetPed(h) : nullptr;
        if (host) off = std::hypot(Pos(host).x - Pos(me).x, Pos(host).y - Pos(me).y) < kOwnRandomFrom;
    }
    if (off == g_randomOff || !DisableRandom) return;
    DisableRandom(off);
    g_randomOff = off;
}

// The squeal of braking is the train's own driver's: CAEVehicleAudioEntity::ProcessVehicle adds ProcessPlayerTrainBrakes
// (by pad 0's brake and gas, the train's status the player's) only for this game's player at the wheel, and another
// player braking was never heard here (the PC's 30.10). For the engine another player's copy drives, the game's own
// formula runs with that player's buttons: CPad::GetBrake and GetAccelerate answer its pad's square and cross for that
// call (ProcessPlayerTrainBrakes of this build reads them through the PLT), the train's status the player's meanwhile.
// Its sounds sit in the player engine slot 40 (the bank at the audio's +0xF2 here), ours while we drive an engine of our
// own: then not. Off the copy's train its squeal stops (PlayTrainBrakeSound -1; its sound type +0x1CA, 0 the squeal).
struct TrainPad {
    int16_t brake, gas;
};
const TrainPad* g_trainPad = nullptr;
int16_t (*o_getBrake)(void*) = nullptr;
int16_t H_getBrake(void* pad) { return g_trainPad ? g_trainPad->brake : o_getBrake(pad); }
int16_t (*o_getGas)(void*) = nullptr;
int16_t H_getGas(void* pad) { return g_trainPad ? g_trainPad->gas : o_getGas(pad); }
void (*o_dummyTrain)(void*, void*) = nullptr;
void H_dummyTrain(void* audio, void* params) {
    o_dummyTrain(audio, params);
    static auto playerBrakes = game::Fn<void (*)(void*, void*)>("_ZN21CAEVehicleAudioEntity24ProcessPlayerTrainBrakesER14cVehicleParams");
    static auto brakeSound = game::Fn<void (*)(void*, int16_t, float, float)>("_ZN21CAEVehicleAudioEntity19PlayTrainBrakeSoundEsff");
    static auto bankLoaded = game::Fn<bool (*)(void*, uint16_t, int16_t)>("_ZN16CAEAudioHardware17IsSoundBankLoadedEts");
    static auto loadBank = game::Fn<void (*)(void*, uint16_t, int16_t)>("_ZN16CAEAudioHardware13LoadSoundBankEts");
    static auto* hardware = (void*)game::Addr("AEAudioHardware");
    void* train = params ? Field<void*>(params, 0x10) : nullptr;  // cVehicleParams::m_pVehicle
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!net::Net().Online() || !train || !me || !playerBrakes || !brakeSound || !bankLoaded || !loadBank || !hardware) return;
    if (Field<void*>(train, kDriver) == me) return;  // ours: the game does it right after
    void* mine = (Field<uint8_t>(me, 0x585) & 1) ? Field<void*>(me, 0x708) : nullptr;  // bInVehicle, m_pVehicle
    bool ownEngine = mine && Field<void*>(mine, kDriver) == me;
    proto::WirePad pad;
    if (ownEngine || !(Field<uint16_t>(train, kFlags) & kFrontCarriage) || !players::PadOfDriver(train, pad)) {
        if (Field<int16_t>(audio, 0x1CA) == 0) brakeSound(audio, -1, 1.0f, -100.0f);  // its squeal still on: it stops
        return;
    }
    uint16_t bank = Field<uint16_t>(audio, 0xF2);
    if (!bankLoaded(hardware, bank, 40)) {
        loadBank(hardware, bank, 40);  // heard from the next frames
        return;
    }
    TrainPad tp{(int16_t)((pad.buttons & proto::WirePad::B_SQUARE) ? 255 : 0), (int16_t)((pad.buttons & proto::WirePad::B_CROSS) ? 255 : 0)};
    uint8_t& status = Field<uint8_t>(train, 0x5A);  // the status in the high 5 bits: STATUS_PLAYER is 0
    uint8_t was = status;
    status &= 7;
    g_trainPad = &tp;
    playerBrakes(audio, params);
    g_trainPad = nullptr;
    status = was;
}

}  // namespace

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetVehicle = game::Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    GetVehicleRef = game::Fn<int (*)(void*)>("_ZN6CPools13GetVehicleRefEP8CVehicle");
    Create = game::Fn<CreateTrainFn>("_ZN6CTrain18CreateMissionTrainE7CVectorbjPPS_S2_iib");
    RemoveOne = game::Fn<void (*)(void*)>("_ZN6CTrain21RemoveOneMissionTrainEPS_");
    DisableRandom = game::Fn<void (*)(bool)>("_ZN6CTrain19DisableRandomTrainsEb");
    g_numNodes = (const int32_t*)game::Addr("NumTrackNodes");
    g_nodes = (const uint8_t* const*)game::Addr("pTrackNodes");
    if (!FindPlayerPed || !GetPed || !GetVehicle || !GetVehicleRef || !Create || !RemoveOne || !g_numNodes || !g_nodes) {
        LOGW("Trains: the trains are not known in this build, each game runs its own");
        return;
    }
    game::Hook("_ZN6CTrain18CreateMissionTrainE7CVectorbjPPS_S2_iib", (void*)HookCreate, (void**)&o_create);
    game::Hook("_ZN4CPad8GetBrakeEv", (void*)H_getBrake, (void**)&o_getBrake);
    game::Hook("_ZN4CPad13GetAccelerateEv", (void*)H_getGas, (void**)&o_getGas);
    game::Hook("_ZN21CAEVehicleAudioEntity23ProcessDummyTrainEngineER14cVehicleParams", (void*)H_dummyTrain, (void**)&o_dummyTrain);
    net::Net().SetHandler(proto::G_TRAIN, Handle);
}

void Update() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!Create || !net::Net().Online() || !me) return;
    SwitchRandom(me);
    if (g_heldMs && NowMs() - g_heldMs > 15000) LetModelsGo();  // the train went away before its copy was made
    std::set<void*> live = LiveVehicles();
    // where the real train is now: its place and speed as sent, moved on by the time since (a step is 20 ms)
    for (auto it = g_copies.begin(); it != g_copies.end();) {
        Copy& c = it->second;
        if (!IsEngine(live, c.engine) || NowMs() - c.ms > 3000) {
            RemoveCopy(live, c);
            it = g_copies.erase(it);
            continue;
        }
        if (WeDrive(c.engine)) {  // our pad moves it (CTrain::ProcessControl), its owner follows
            c.ms = NowMs();
            ++it;
            continue;
        }
        // open while no player drives it and no story mission of the host's runs (its trains are its own)
        void* drv = Field<void*>(c.engine, kDriver);
        bool locked = (drv && Field<uint32_t>(drv, kPedType) < 2) || (hostOnMission && hostOnMission());
        Field<int32_t>(c.engine, kDoorLock) = locked ? 2 : 1;  // CARLOCK_LOCKED, CARLOCK_UNLOCKED
        Field<float>(c.engine, kSpeed) = c.speed;
        float ms = c.timed ? stateage::Age(c.clock, c.sent, NowMs(), 3.0f) * 1000.0f : (float)(NowMs() - c.ms);
        // The copy goes on at its speed by itself (CTrain::ProcessControl) and is pulled to where the owner's train is
        // over about 0.3 s. Set right on that spot each frame, every state's small error (its rail read up to a frame
        // before its clock) put it forward or back ten times a second: "it shows, but jerks as it goes" (30.11.2026).
        // Far off (the first frame, a lap's wrap of the rail: the same spot) it is set there at once.
        float target = c.rail + c.speed * ms / 20.0f, cur = Field<float>(c.engine, kRail);
        uint64_t now = NowMs();
        float dt = c.pulledMs ? (float)(now - c.pulledMs) : 1000.0f;
        c.pulledMs = now;
        float err = target - cur;
        Field<float>(c.engine, kRail) = std::isfinite(cur) && std::fabs(err) < 20.0f ? cur + err * std::min(1.0f, dt / 300.0f) : target;
        ++it;
    }
    // ours another player drives: where its game has it, kept as a mission's from the clear-out far from our camera (a
    // mission's clean-up releases all mission trains: set every frame)
    for (auto it = g_driven.begin(); it != g_driven.end();) {
        void* t = it->first;
        Driven& d = it->second;
        if (!IsEngine(live, t) || NowMs() - d.ms > 1000) {
            if (IsEngine(live, t) && !d.wasMission) Field<uint16_t>(t, kFlags) &= ~kMissionTrain;
            it = g_driven.erase(it);
            continue;
        }
        Field<uint16_t>(t, kFlags) |= kMissionTrain;
        Field<float>(t, kSpeed) = d.speed;
        Field<float>(t, kRail) = d.rail + d.speed * (float)(NowMs() - d.ms) / 20.0f;
        ++it;
    }
    if (net::Net().Peers().size() < 2) return;
    SendEntering(me);
    if (NowMs() - g_sendMs < 100) return;
    g_sendMs = NowMs();
    SendOurs();
    SendDriven(live);
}

// The world goes: its trains with it (the PC's OnGameStarted); a car made at an old train's address was taken for it, and
// deleted as a copy. CTrain::InitTrains of the next world lets the random trains run again (bDisableRandomTrains 0).
void OnWorldGone() {
    g_copies.clear();
    g_driven.clear();
    g_entering = nullptr;
    g_kinds.clear();
    g_ids.clear();
    g_randomOff = false;
    std::fill(std::begin(g_held), std::end(g_held), false);  // CStreaming::ReInit took every mission's flag back
    g_heldMs = 0;
}

void Clear() {
    ForgetDriven();
    LetModelsGo();
    std::set<void*> live = LiveVehicles();
    for (auto& [key, c] : g_copies) RemoveCopy(live, c);
    g_copies.clear();
    g_ids.clear();
    if (g_randomOff && DisableRandom) DisableRandom(false);
    g_randomOff = false;
}

void OnPeerLeave(uint8_t id) {
    std::set<void*> live = LiveVehicles();
    for (auto it = g_copies.begin(); it != g_copies.end();) {
        if ((it->first >> 16) == id) {
            RemoveCopy(live, it->second);
            it = g_copies.erase(it);
        } else {
            ++it;
        }
    }
}

}  // namespace coop::trains
