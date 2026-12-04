#include "features/map-edits/MapEdits.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <set>
#include <string>
#include <strings.h>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "shared/game/Game.h"
#include "shared/game/Ipl.h"
#include "shared/game/Overlay.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/net/Session.h"

namespace coop::mapedits {

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

// SET_VISIBILITY_OF_CLOSEST_OBJECT_OF_TYPE, SET_USES_COLLISION_OF_CLOSEST_OBJECT_OF_TYPE, SWAP_NEAREST_BUILDING_MODEL:
// the commands a host sends (the PC's HandleMapEdit takes no other)
constexpr uint16_t kOps[] = {0x0363, 0x088D, 0x03B6};
enum : uint8_t { IPL_IN = 0, IPL_OUT = 1, IPL_OUT_FAR = 2, IPL_STATE = 3 };
struct Edit {
    uint16_t op;
    Vec3 at;
    float radius;
    int32_t a, b;
    bool applied = false;
};
std::vector<Edit> g_edits;  // the host's mission's: done whenever we come near (a streamed part comes back unedited)
std::vector<Edit> g_undo;   // done this session with no entry in the swap arrays: undone at its end the other way

// CTheScripts' swap arrays of this build (AddToBuildingSwapArray, AddToInvisibilitySwapArray, UndoBuildingSwaps,
// UndoEntityInvisibilitySettings): 25 x {CBuilding*, the new model +8, the old one +0xC} and 20 x CEntity*. The save
// writes them and the next load does them again; an entity of a streamed part (its IPL index +0x4A) has none.
constexpr int kSwaps = 25, kSwapSize = 16, kHidden = 20;
uint8_t* g_swaps = nullptr;
uint8_t* g_hidden = nullptr;
std::set<int> g_ourSwaps, g_ourHidden;  // entries our edits changed: their values before kept by game::overlay
void (*ReplaceModel)(void*, int) = nullptr;  // CBuilding::ReplaceWithNewModel

// The parts of the map (game::ipl): CIplStore::Save writes "loaded and held", Load brings a part in
// (RequestIplAndIgnore) or takes it out (RemoveIplAndIgnore) by it
std::set<int> g_ourIpls;  // slots the host's word changed: their flags before kept by game::overlay
std::vector<std::pair<std::string, bool>> g_hostIpls;   // the host's state by name (op 3)
std::vector<std::pair<std::string, uint8_t>> g_hostOps;  // the host's ops this session, in order
uint32_t g_restarts = 0;

void* (*FindPlayerPed)(int) = nullptr;
int (*FindIplSlot)(const char*) = nullptr;
void (*IplIn)(int) = nullptr;      // CIplStore::RequestIplAndIgnore
void (*IplOut)(int) = nullptr;     // CIplStore::RemoveIplAndIgnore
void (*IplOutFar)(int) = nullptr;  // CIplStore::RemoveIplWhenFarAway

CVector PosOf(void* e) {
    auto* m = Field<uint8_t*>(e, 0x18);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 0x08);
}

// Our own state of a part kept before the host's word changes it: our saves write it, the session's end brings it back
void IplOp(int slot, uint8_t op) {
    uint8_t* def = game::ipl::Def(slot);
    if (!def) return;
    game::overlay::Keep(def + game::ipl::kFlags, 4);
    g_ourIpls.insert(slot);
    if (op == IPL_IN) IplIn(slot);
    else if (op == IPL_OUT) IplOut(slot);
    else IplOutFar(slot);
}

// as CIplStore::Load would set it from our own save: held in, held out, or the streamer's again
void IplOwnAgain(int slot) {
    uint8_t* def = game::ipl::Def(slot);
    const uint8_t* own = def ? game::overlay::Own(def + game::ipl::kFlags) : nullptr;
    if (!own) return;  // our game restarted since: its own already
    bool loaded = own[0] == 1, held = own[2] == 1;
    uint8_t far = own[3];
    game::overlay::Drop(def + game::ipl::kFlags);
    if (held && loaded) {
        IplIn(slot);
    } else if (held) {
        IplOut(slot);
    } else {
        def[0x2F] = 0;
        def[0x30] = far;
    }
}

// the host's parts by name, as the PC's ApplyIplState: one the host holds in that ours does not hold, in; one it does not
// hold that ours holds, out; a part this game alone has stays its own
void ApplyIplState() {
    if (g_hostIpls.empty()) return;
    int in = 0, out = 0;
    for (int slot = 1; slot < game::ipl::Count(); ++slot) {
        uint8_t* def = game::ipl::Def(slot);
        if (!def) continue;
        std::string name = game::ipl::Name(slot);
        for (auto& [n, hostIn] : g_hostIpls) {
            if (strcasecmp(n.c_str(), name.c_str())) continue;
            bool held = game::ipl::Held(def);
            if (hostIn && !held) IplOp(slot, IPL_IN), ++in;
            else if (!hostIn && held) IplOp(slot, IPL_OUT), ++out;
            break;
        }
    }
    if (in || out) LOGI("The host's map parts by name: %d brought in, %d taken out here", in, out);
}

bool ValidName(const std::string& name) {
    if (name.empty() || name.size() > 31) return false;
    for (char c : name)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}

void HostIplOp(const std::string& name, uint8_t op) {
    int slot = FindIplSlot(name.c_str());
    if (slot <= 0) return LOGW("The host's map part %s: not in this game", name.c_str());
    IplOp(slot, op);
    for (auto& [n, in] : g_hostIpls)  // the state by name is older than this
        if (!strcasecmp(n.c_str(), name.c_str())) in = op == IPL_IN;
}

void HandleIpl(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    auto& s = net::Net();
    if (op == IPL_STATE) {
        std::vector<std::pair<std::string, bool>> parts(std::min<int>(r.U16(), 4096));
        for (auto& [name, in] : parts) name = r.Str(18), in = r.U8() != 0;
        if (!r.Ok() || from != s.HostId() || s.IsHost() || !FindPlayerPed(-1)) return;
        // a name of another game's mod map may hold other letters: that part alone is left out
        parts.erase(std::remove_if(parts.begin(), parts.end(), [](const auto& p) { return !ValidName(p.first); }), parts.end());
        g_hostIpls = std::move(parts);
        ApplyIplState();
        return;
    }
    if (op > IPL_OUT_FAR) return;
    std::string name = r.Str(32);
    if (!r.Ok() || from != s.HostId() || s.IsHost() || !ValidName(name) || !FindPlayerPed(-1)) return;
    HostIplOp(name, op);
    g_hostOps.push_back({name, op});
    LOGI("The host's map part %s %s here", name.c_str(), op == IPL_IN ? "comes in" : "goes");
}

void HandleMapEdit(uint8_t from, Reader& r) {
    uint16_t op = r.U16();
    Vec3 at = r.Vec();
    float radius = r.F32();
    int32_t a = r.I32(), b = r.I32();
    bool known = false;
    for (uint16_t k : kOps) known |= k == op;
    if (!r.Ok() || from != net::Net().HostId() || net::Net().IsHost() || !known || !(radius > 0.0f && radius < 200.0f) ||
        !std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z) || !game::ModelExists(a) ||
        (op == 0x03B6 && !game::ModelExists(b)))
        return;
    // the same thing edited at the same spot again replaces the older (the gate shut again)
    for (auto it = g_edits.begin(); it != g_edits.end();)
        it = it->op == op && it->a == a && std::fabs(it->at.x - at.x) + std::fabs(it->at.y - at.y) + std::fabs(it->at.z - at.z) < 1.0f
                 ? g_edits.erase(it)
                 : std::next(it);
    g_edits.push_back({op, at, radius, a, b});
    LOGI("The host's mission edits the map: %04X at %.1f,%.1f (model %d, %d)", op, at.x, at.y, a, b);
}

bool SameEdit(const Edit& x, const Edit& y) {
    return x.op == y.op && x.a == y.a && x.b == y.b && std::fabs(x.at.x - y.at.x) + std::fabs(x.at.y - y.at.y) + std::fabs(x.at.z - y.at.z) < 1.0f;
}

// The host's edit done here, its swap entries' values before kept (our saves write them, the session's end undoes them)
void Run(const Edit& e) {
    uint8_t swaps[kSwaps * kSwapSize], hidden[kHidden * 8];
    if (g_swaps) memcpy(swaps, g_swaps, sizeof swaps);
    if (g_hidden) memcpy(hidden, g_hidden, sizeof hidden);
    Cmd(e.op).F(e.at.x).F(e.at.y).F(e.at.z).F(e.radius).I(e.a).I(e.b).Run();
    bool entry = false;
    for (int i = 0; g_swaps && i < kSwaps; ++i)
        if (memcmp(g_swaps + i * kSwapSize, swaps + i * kSwapSize, kSwapSize)) {
            game::overlay::KeepAs(g_swaps + i * kSwapSize, swaps + i * kSwapSize, kSwapSize);
            g_ourSwaps.insert(i), entry = true;
        }
    for (int i = 0; g_hidden && i < kHidden; ++i)
        if (memcmp(g_hidden + i * 8, hidden + i * 8, 8)) {
            game::overlay::KeepAs(g_hidden + i * 8, hidden + i * 8, 8);
            g_ourHidden.insert(i), entry = true;
        }
    if (entry) return;
    for (const Edit& u : g_undo)
        if (SameEdit(u, e)) return;
    g_undo.push_back(e);  // a streamed part's entity, a collision: undone the other way
}

// The session's edits undone, ours alone, as the game undoes all of them (UndoBuildingSwaps: the building's old model
// again; UndoEntityInvisibilitySettings: visible and solid again, CEntity's flags +0x28 bits 7 and 0)
void UndoAll() {
    int swaps = 0, hidden = 0, other = 0;
    for (int i : g_ourSwaps) {
        uint8_t* e = g_swaps + i * kSwapSize;
        const uint8_t* own = game::overlay::Own(e);
        if (!own) continue;  // our game restarted since: its own entries
        void* now = Field<void*>(e, 0);
        void* was = *(void* const*)own;
        if (now && now != was && ReplaceModel) ReplaceModel(now, Field<int32_t>(e, 0x0C));  // the map's model again
        if (was && ReplaceModel) ReplaceModel(was, *(const int32_t*)(own + 8));               // our own swap again
        game::overlay::PutBack(e);
        ++swaps;
    }
    for (int i : g_ourHidden) {
        uint8_t* e = g_hidden + i * 8;
        const uint8_t* own = game::overlay::Own(e);
        if (!own) continue;
        void* now = Field<void*>(e, 0);
        void* was = *(void* const*)own;
        if (now && now != was) Field<uint64_t>(now, 0x28) |= 0x81;      // visible and solid again
        if (was && was != now) Field<uint64_t>(was, 0x28) &= ~0x81ull;  // our own hidden one hidden again
        game::overlay::PutBack(e);
        ++hidden;
    }
    for (auto it = g_undo.rbegin(); it != g_undo.rend(); ++it) {  // the latest first
        const Edit& u = *it;
        if (u.op == 0x03B6) Cmd(u.op).F(u.at.x).F(u.at.y).F(u.at.z).F(u.radius).I(u.b).I(u.a).Run();
        else Cmd(u.op).F(u.at.x).F(u.at.y).F(u.at.z).F(u.radius).I(u.a).I(u.b ? 0 : 1).Run();
        ++other;
    }
    int parts = 0;
    for (int slot : g_ourIpls) IplOwnAgain(slot), ++parts;
    if (swaps + hidden + other + parts)
        LOGI("The host's map edits undone here: %d swaps, %d hidden, %d others, %d parts of the map", swaps, hidden, other, parts);
    g_ourSwaps.clear(), g_ourHidden.clear(), g_ourIpls.clear(), g_undo.clear();
}

}  // namespace

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    FindIplSlot = game::Fn<int (*)(const char*)>("_ZN9CIplStore11FindIplSlotEPKc");
    IplIn = game::Fn<void (*)(int)>("_ZN9CIplStore19RequestIplAndIgnoreEi");
    IplOut = game::Fn<void (*)(int)>("_ZN9CIplStore18RemoveIplAndIgnoreEi");
    IplOutFar = game::Fn<void (*)(int)>("_ZN9CIplStore20RemoveIplWhenFarAwayEi");
    ReplaceModel = game::Fn<void (*)(void*, int)>("_ZN9CBuilding19ReplaceWithNewModelEi");
    g_swaps = (uint8_t*)game::Addr("_ZN11CTheScripts17BuildingSwapArrayE");
    g_hidden = (uint8_t*)game::Addr("_ZN11CTheScripts24InvisibilitySettingArrayE");
    net::Net().SetHandler(proto::G_MAP_EDIT, HandleMapEdit);
    // the pool itself is made later, with the game: game::ipl reads it when a part's word comes
    if (FindIplSlot && IplIn && IplOut && IplOutFar) net::Net().SetHandler(proto::G_IPL, HandleIpl);
}

void Update() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me) return;
    if (g_restarts != game::overlay::Restarts()) {  // a save of ours loaded: the host's map over it again
        g_restarts = game::overlay::Restarts();
        g_ourSwaps.clear(), g_ourHidden.clear(), g_ourIpls.clear(), g_undo.clear();
        for (Edit& e : g_edits) e.applied = false;
        if (net::Net().Online() && !net::Net().IsHost()) {
            ApplyIplState();
            for (auto& [name, op] : g_hostOps) HostIplOp(name, op);
        }
    }
    if (g_edits.empty()) return;
    CVector p = PosOf(me);
    for (Edit& e : g_edits) {
        float d = std::sqrt((p.x - e.at.x) * (p.x - e.at.x) + (p.y - e.at.y) * (p.y - e.at.y) + (p.z - e.at.z) * (p.z - e.at.z));
        if (e.applied && d > 300.0f) e.applied = false;  // streamed out: it comes back unedited
        if (e.applied || d > 150.0f) continue;
        e.applied = true;
        Run(e);
        LOGI("The host's map edit %04X at %.1f,%.1f done here", e.op, e.at.x, e.at.y);
    }
}

void MissionEnded() { g_edits.clear(); }  // its gates and buildings stay as it left them, in both games

void Clear() {
    if (FindPlayerPed && FindPlayerPed(-1)) {
        UndoAll();
    } else {  // no world (the menu): the next one loads as saved, and our saves were written with ours
        g_ourSwaps.clear(), g_ourHidden.clear(), g_ourIpls.clear(), g_undo.clear();
    }
    g_edits.clear();
    g_hostIpls.clear();
    g_hostOps.clear();
}

}  // namespace coop::mapedits
