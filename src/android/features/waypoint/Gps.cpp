// The road route on the radar (Gps.h), the PC's Gps.cpp with this build's layouts:
//  * CPathFind (CPathFind::FindNodeClosestInRegion, MakeRequestForNodesToBeLoaded, ReleaseRequestedNodes): the areas'
//    nodes at 0x1008 (72 pointers), their numbers at 0x1FC8 and the cars' (they come first) at 0x20E8, the request of
//    areas to load at 0x4C90 (pending) and its rectangle at 0x4C94 (min x, max x, min y, max y); a node 0x28 bytes (the
//    PC's 0x1C with 64-bit links), its position at 0x10 (int16 x, y, z in eighths of a metre), its flood fill 0x1F, a water
//    node's bit 7 at 0x20;
//  * CPathFind::DoPathSearch and FindNodeClosestToCoors take CVector by value and CNodeAddress (area, node: two shorts)
//    in a register, as CCarCtrl::PickNextNodeToChaseCar calls them;
//  * the HUD radar: CRadar::DrawMap is called by CHud::DrawRadar alone (the menu's map draws its own), its circle is the
//    unit one (CRadar::LimitRadarPoint, but while gMobileMenu + 0x8C bit 0: the menu's map);
//  * CVehicle's subclass 0x738 (VEHICLE_TYPE_*), CPed in a vehicle 0x585 bit 0, its vehicle 0x708, CEntity's area 0x4B.
#include "features/waypoint/Gps.h"

#include <mod/amlmod.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "features/waypoint/Waypoint.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Radar.h"
#include "shared/ui/Ui.h"

namespace coop::gps {

namespace {

using game::CRGBA;
using game::CVector;
using game::Field;
namespace radar = game::radar;

struct V2 {
    float x, y;
};
struct NodeAddress {  // CNodeAddress
    uint16_t area, node;
};
constexpr NodeAddress kNoNode{0xFFFF, 0xFFFF};
constexpr int kAreaNodes = 0x1008, kNumNodes = 0x1FC8, kNumCarNodes = 0x20E8, kPending = 0x4C90, kRequest = 0x4C94;
constexpr int kNodeSize = 0x28, kNodePos = 0x10, kNodeFill = 0x1F, kNodeFlags = 0x20;
constexpr int kSubclass = 0x738, kFlags1 = 0x585, kPedVehicle = 0x708, kArea = 0x4B, kMatrix = 0x18;
constexpr int kMaxNodes = 1000;

uint8_t* g_paths = nullptr;  // ThePaths
void* (*FindPlayerPed)(int) = nullptr;
NodeAddress (*ClosestNode)(void*, CVector, uint8_t, float, bool, bool, bool, bool, bool) = nullptr;
void (*PathSearch)(void*, uint8_t, CVector, NodeAddress, CVector, NodeAddress*, int16_t*, int, float*, float, NodeAddress*, float,
                   bool, NodeAddress, bool, bool) = nullptr;
void (*RequestNodes)(void*, float, float, float, float) = nullptr;
void (*ReleaseNodes)(void*) = nullptr;
void (*ToRadar)(V2&, const V2&) = nullptr;   // CRadar::TransformRealWorldPointToRadarSpace
void (*ToScreen)(V2&, const V2&) = nullptr;  // CRadar::TransformRadarPointToScreenSpace
void (*Polygon)(float, float, float, float, float, float, float, float, const CRGBA*) = nullptr;  // CSprite2d::Draw2DPolygon
void (*o_drawMap)() = nullptr;
const int32_t* g_currArea = nullptr;   // CGame::currArea
const bool* g_cutscene = nullptr;      // CCutsceneMgr::ms_running
const V2* g_radarOrigin = nullptr;     // CRadar::vec2DRadarOrigin: the player
const uint8_t* g_mobileMenu = nullptr; // gMobileMenu
bool g_ready = false;

std::vector<V2> g_route;  // the nodes from the player's end
NodeAddress g_found[kMaxNodes];
V2 g_target{};
bool g_targetOn = false, g_requested = false;
float g_rect[4];          // our node request: min x, max x, min y, max y
float g_offAtSearch = 0;  // the player's distance from the route when it was found
float g_reach = -1;       // the share of the way the last route went (-1: none), for the log
uint64_t g_searchMs = 0, g_radarMs = 0;

uint8_t* AreaNodes(uint32_t area) { return Field<uint8_t*>(g_paths, kAreaNodes + (int)area * 8); }
const uint8_t* Node(NodeAddress a) {  // a node of a loaded area, or null
    if (a.area >= 72 || !AreaNodes(a.area) || a.node >= Field<uint32_t>(g_paths, kNumNodes + a.area * 4)) return nullptr;
    return AreaNodes(a.area) + (size_t)a.node * kNodeSize;
}
V2 NodePos(const uint8_t* n) { return {Field<int16_t>(n, kNodePos) / 8.0f, Field<int16_t>(n, kNodePos + 2) / 8.0f}; }
float Dist(V2 a, V2 b) { return std::hypot(a.x - b.x, a.y - b.y); }
bool Same(NodeAddress a, NodeAddress b) { return a.area == b.area && a.node == b.node; }

// The car node of the player's road network (flood fill) nearest to p on the map. A waypoint has no height (0), and the
// game's own pick weighs the height three times: on a hill it would take a road below.
NodeAddress Nearest(V2 p, uint8_t fill) {
    NodeAddress best = kNoNode;
    float bestD = 1e30f;
    for (uint32_t area = 0; area < 64; ++area) {
        const uint8_t* nodes = AreaNodes(area);
        uint32_t n = nodes ? Field<uint32_t>(g_paths, kNumCarNodes + (int)area * 4) : 0;
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t* node = nodes + (size_t)i * kNodeSize;
            if (node[kNodeFill] != fill || (node[kNodeFlags] & 0x80)) continue;  // another network, a water node
            V2 q = NodePos(node);
            float d = (q.x - p.x) * (q.x - p.x) + (q.y - p.y) * (q.y - p.y);
            if (d < bestD) bestD = d, best = {(uint16_t)area, (uint16_t)i};
        }
    }
    return best;
}

// The route from the car to the target, else to a point halfway there, a quarter of the way...: the game's search gives
// up past its nodes' list, a long way through a city. A target in areas not loaded yet gives the route to the nearest
// loaded road, and the next search goes on from there.
void Search(const CVector& from, V2 to) {
    g_route.clear();
    NodeAddress start = ClosestNode(g_paths, from, 0, 999999.0f, false, false, false, false, false);  // car nodes, any distance
    const uint8_t* s = Node(start);
    NodeAddress last = kNoNode;
    float reach = -1;
    for (float t = 1.0f; s && t > 0.1f && reach < 0; t *= 0.5f) {
        V2 p{from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t};
        NodeAddress end = Nearest(p, s[kNodeFill]);
        if (Same(end, kNoNode) || Same(end, start)) break;
        if (Same(end, last)) continue;
        last = end;
        int16_t count = 0;
        float distance = 0.0f;
        // car nodes, the origin and its node, the target, out nodes, out count, room, out distance, max distance, the
        // target's node, max depth, keep to the lane, a node to avoid, water links, boats
        PathSearch(g_paths, 0, from, start, CVector{p.x, p.y, 0.0f}, g_found, &count, kMaxNodes, &distance, 999999.0f, &end, 999999.0f,
                   false, kNoNode, false, false);
        for (int i = 0; i < count && i < kMaxNodes; ++i) {
            const uint8_t* n = Node(g_found[i]);
            if (!n) break;
            g_route.push_back(NodePos(n));
        }
        if (g_route.size() >= 2) reach = t;
        else g_route.clear();
    }
    if (reach != g_reach) {
        if (reach < 0) LOGI("GPS: no route to %.0f, %.0f", to.x, to.y);
        else LOGI("GPS: %u nodes, %.0f%% of the way to %.0f, %.0f", (unsigned)g_route.size(), reach * 100.0f, to.x, to.y);
        g_reach = reach;
    }
}

// The path node areas between the player and the target (up to 1.5 km ahead), loaded the way LOAD_PATH_NODES_IN_AREA has
// them loaded: the game keeps only those near the player. Scripts use the same single request, and a script's is never
// overwritten: it lasts until its RELEASE_PATH_NODES or the mission's cleanup.
bool OurRequest() {
    return g_requested && g_paths[kPending] && !memcmp(g_paths + kRequest, g_rect, sizeof g_rect);
}
void Request(const CVector& from, V2 to) {
    if (g_paths[kPending] && !OurRequest()) {
        g_requested = false;
        return;
    }
    constexpr float kAhead = 1500.0f, kMargin = 200.0f;  // the margin: the road the target lies off
    g_rect[0] = std::max(std::min(from.x, to.x), from.x - kAhead) - kMargin;
    g_rect[1] = std::min(std::max(from.x, to.x), from.x + kAhead) + kMargin;
    g_rect[2] = std::max(std::min(from.y, to.y), from.y - kAhead) - kMargin;
    g_rect[3] = std::min(std::max(from.y, to.y), from.y + kAhead) + kMargin;
    g_requested = true;
    RequestNodes(g_paths, g_rect[0], g_rect[1], g_rect[2], g_rect[3]);
}
void Drop() {
    if (OurRequest()) ReleaseNodes(g_paths);
    g_requested = g_targetOn = false;
    g_route.clear();
    g_reach = -1;
}

// The route from across the player: the search starts it at the node nearest to the car, as often behind it as not. The
// segment the player is along, and the point on it.
size_t Beside(V2 p, V2& at) {
    for (size_t i = 0;; ++i) {
        const V2 &a = g_route[i], &b = g_route[i + 1];
        float dx = b.x - a.x, dy = b.y - a.y, l = dx * dx + dy * dy;
        float t = l > 0 ? ((p.x - a.x) * dx + (p.y - a.y) * dy) / l : 1.0f;
        if (t < 1.0f || i + 2 >= g_route.size() || i >= 32) {
            t = std::clamp(t, 0.0f, 1.0f);
            at = {a.x + dx * t, a.y + dy * t};
            return i;
        }
    }
}
float OffRoute(V2 p) {
    V2 at;
    Beside(p, at);
    return Dist(p, at);
}

// Our own map target, else the other players' waypoint set last: a red route, or in the colour its player chose for its
// mark (its cross, its route and its nickname in one colour, the PC's). With neither, the mission's destination (a plain
// coordinate blip on the radar, the nearest): a yellow one.
constexpr CRGBA kRed{225, 45, 45, 255}, kYellow{240, 200, 40, 255};
CRGBA g_targetColour = kRed, g_routeColour = kRed;
bool SameColour(const CRGBA& a, const CRGBA& b) { return a.r == b.r && a.g == b.g && a.b == b.b; }
CRGBA Rgba(uint32_t argb) { return CRGBA{(uint8_t)(argb >> 16), (uint8_t)(argb >> 8), (uint8_t)argb, 255}; }
// The AML mod GTA:SA GPS (net.dk22pac.rusjj.gps; its port to this game is in third_party/mods/gps) draws a route of its
// own to the map's target and, on a mission, to the mission's blip: with it loaded ours leaves those two to it (two
// lines along one road would look like a fault) and still draws the way to another player's waypoint and, off a
// mission of this game, to a mission's blip (a partner's game has the host's blips and no mission of its own).
bool (*IsOnAMission)() = nullptr;  // CTheScripts::IsPlayerOnAMission, as GPS asks it
bool GpsModLoaded() {
    static int loaded = -1;  // asked in the game, when every mod is in
    if (loaded < 0) loaded = aml && aml->HasMod("net.dk22pac.rusjj.gps") ? 1 : 0;
    return loaded == 1;
}

bool Target(V2& out, V2 from) {
    uint32_t argb = 0;
    if (const uint8_t* t = radar::Of(radar::MapTarget())) {
        if (GpsModLoaded()) return false;
        out = {Field<float>(t, radar::POS), Field<float>(t, radar::POS + 4)};
        g_targetColour = players::OwnMarkArgb(argb) ? Rgba(argb) : kRed;
        return true;
    }
    uint8_t who = 0xFF;
    if (waypoint::Latest(out.x, out.y, who)) {
        g_targetColour = players::MarkArgb(who, argb) ? Rgba(argb) : kRed;
        return true;
    }
    if (GpsModLoaded() && IsOnAMission && IsOnAMission()) return false;
    g_targetColour = kYellow;
    bool found = false;
    float best = 1e30f;
    for (int k = 0; k < radar::kTraces; ++k) {
        const uint8_t* b = radar::At(k);
        // in use and not short-range, a coordinate blip shown on the radar, no sprite (a contact point, a shop or the
        // waypoint have one)
        if (!b || (b[radar::FLAGS] & 6) != 2 || radar::Type(b) != radar::TYPE_COORD || !(b[radar::KIND] & 2) || b[radar::SPRITE]) continue;
        V2 p{Field<float>(b, radar::POS), Field<float>(b, radar::POS + 4)};
        if (float d = Dist(p, from); d < best) best = d, out = p, found = true;
    }
    return found;
}

// a..b of radar space inside the radar's circle (the unit one) as a band w pixels to each side. Its ends inside go on by w,
// so that the next band covers the notch at a bend.
void Band(V2 a, V2 b, float w, const CRGBA& c) {
    float dx = b.x - a.x, dy = b.y - a.y, l = dx * dx + dy * dy, k = a.x * dx + a.y * dy;
    float d = k * k - l * (a.x * a.x + a.y * a.y - 1.0f);  // |a + t (b - a)| = 1
    if (l < 1e-12f || d <= 0) return;
    float t0 = (-k - std::sqrt(d)) / l, t1 = (-k + std::sqrt(d)) / l;
    if (t1 <= 0 || t0 >= 1) return;
    V2 from{a.x + dx * std::max(t0, 0.0f), a.y + dy * std::max(t0, 0.0f)};
    V2 to{a.x + dx * std::min(t1, 1.0f), a.y + dy * std::min(t1, 1.0f)};
    V2 p, q;
    ToScreen(p, from);
    ToScreen(q, to);
    float ex = q.x - p.x, ey = q.y - p.y, len = std::sqrt(ex * ex + ey * ey);
    if (len < 0.01f) return;
    ex *= w / len;
    ey *= w / len;
    if (t0 <= 0) p.x -= ex, p.y -= ey;
    if (t1 >= 1) q.x += ex, q.y += ey;
    Polygon(p.x + ey, p.y - ex, q.x + ey, q.y - ex, p.x - ey, p.y + ex, q.x - ey, q.y + ex, &c);
}

V2 ToRadarSpace(V2 world) {
    V2 r;
    ToRadar(r, world);
    return r;
}

// the HUD radar's map is drawn: the route onto it, before the blips
void H_drawMap() {
    o_drawMap();
    if (*g_currArea || (g_mobileMenu[0x8C] & 1)) return;  // inside (no radar map then), the menu's map
    g_radarMs = NowMs();
    if (g_route.size() < 2) return;
    V2 at;
    size_t i = Beside(*g_radarOrigin, at);
    float w = ui::ScreenH() / 448.0f * 1.2f;  // 5-6 pixels across at 1080
    for (V2 a = ToRadarSpace(at); i + 1 < g_route.size(); ++i) {
        V2 b = ToRadarSpace(g_route[i + 1]);
        Band(a, b, w, g_routeColour);
        a = b;
    }
}

}  // namespace

void Install() {
    using game::Fn;
    g_paths = (uint8_t*)game::Addr("ThePaths");
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    ClosestNode = Fn<decltype(ClosestNode)>("_ZN9CPathFind22FindNodeClosestToCoorsE7CVectorhfbbbbb");
    PathSearch = Fn<decltype(PathSearch)>("_ZN9CPathFind12DoPathSearchEh7CVector12CNodeAddressS0_PS1_PsiPffS2_fbS1_bb");
    RequestNodes = Fn<decltype(RequestNodes)>("_ZN9CPathFind29MakeRequestForNodesToBeLoadedEffff");
    ReleaseNodes = Fn<decltype(ReleaseNodes)>("_ZN9CPathFind21ReleaseRequestedNodesEv");
    ToRadar = Fn<decltype(ToRadar)>("_ZN6CRadar35TransformRealWorldPointToRadarSpaceER9CVector2DRKS0_");
    ToScreen = Fn<decltype(ToScreen)>("_ZN6CRadar32TransformRadarPointToScreenSpaceER9CVector2DRKS0_");
    Polygon = Fn<decltype(Polygon)>("_ZN9CSprite2d13Draw2DPolygonEffffffffRK5CRGBA");
    g_currArea = (const int32_t*)game::Addr("_ZN5CGame8currAreaE");
    g_cutscene = (const bool*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    g_radarOrigin = (const V2*)game::Addr("_ZN6CRadar16vec2DRadarOriginE");
    g_mobileMenu = (const uint8_t*)game::Addr("gMobileMenu");
    IsOnAMission = Fn<bool (*)()>("_ZN11CTheScripts18IsPlayerOnAMissionEv");
    if (!g_paths || !FindPlayerPed || !ClosestNode || !PathSearch || !RequestNodes || !ReleaseNodes || !ToRadar || !ToScreen || !Polygon ||
        !g_currArea || !g_cutscene || !g_radarOrigin || !g_mobileMenu ||
        !game::Hook("_ZN6CRadar7DrawMapEv", (void*)H_drawMap, (void**)&o_drawMap)) {
        LOGW("GPS: a function of the game is missing, no route on the radar");
        return;
    }
    g_ready = true;
}

void Update() {
    if (!g_ready) return;
    void* me = FindPlayerPed(-1);
    void* car = me && (Field<uint8_t>(me, kFlags1) & 1) ? Field<void*>(me, kPedVehicle) : nullptr;
    int type = car ? Field<int32_t>(car, kSubclass) : -1;
    auto* m = car ? Field<uint8_t*>(car, kMatrix) : nullptr;
    CVector from = m ? *(CVector*)(m + 0x30) : CVector{};
    V2 to{}, here{from.x, from.y};
    // in a car, a monster truck, a quad, a bike or a bicycle (no boat, plane, helicopter or train), at its wheel or beside
    // the driver, outside, out of a cutscene, with a target
    bool roads = type == 0 || type == 1 || type == 2 || type == 9 || type == 10;
    bool on = Cfg().gps && m && roads && !Field<int8_t>(me, kArea) && !*g_currArea && !*g_cutscene && Target(to, here);
    if (!on || Dist(here, to) < 30.0f) {
        Drop();
        return;
    }
    uint64_t now = NowMs();
    if (now - g_radarMs > 1000) return;  // the radar's map is not drawn (the HUD is off, a scene): nothing to show
    // at once for a new target or when the car has left the route, else once a second
    bool urgent = !g_targetOn || Dist(to, g_target) > 5.0f || !SameColour(g_routeColour, g_targetColour) ||
                  (g_route.size() >= 2 && OffRoute(here) > g_offAtSearch + 40.0f);
    if (now - g_searchMs < (urgent ? 250u : 1000u)) return;
    static CRGBA logged{0, 0, 0, 0};  // its colour changes: once in the log, not at every car
    if (!SameColour(logged, g_targetColour)) {
        logged = g_targetColour;
        LOGI("GPS: the route to %.0f, %.0f in %02X%02X%02X", to.x, to.y, g_targetColour.r, g_targetColour.g, g_targetColour.b);
    }
    g_searchMs = now;
    g_target = to;
    g_targetOn = true;
    g_routeColour = g_targetColour;
    Request(from, to);
    Search(from, to);
    g_offAtSearch = g_route.size() >= 2 ? OffRoute(here) : 0.0f;
}

// The world goes: the route's request for path nodes is let go (the PC's OnGameShutdown)
void OnWorldGone() { Drop(); }

}  // namespace coop::gps
