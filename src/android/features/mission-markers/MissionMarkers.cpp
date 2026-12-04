#include "features/mission-markers/MissionMarkers.h"

#include <cmath>
#include <map>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/net/Session.h"

namespace coop::missionmarkers {

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

enum : uint8_t { AREA_LOCATE = 0, AREA_SPHERE = 1, AREA_CORONA = 2 };
struct Area {  // a sphere: centre x1, y1, z and radius x2; a corona: there, size x2, colour y2 (0xRRGGBB)
    uint32_t id = 0;
    uint8_t kind = AREA_LOCATE;
    float x1 = 0, y1 = 0, x2 = 0, y2 = 0, z = 0;
};
std::vector<Area> g_areas;
uint64_t g_areasMs = 0;

void (*Highlight)(uint64_t, float, float, float, float, float) = nullptr;  // CTheScripts::HighlightImportantArea
// C3dMarkers::PlaceMarkerSet(id, type, position, size, r, g, b, a, pulse period, pulse fraction, rotate rate)
void (*PlaceMarkerSet)(uint64_t, uint16_t, CVector&, float, uint8_t, uint8_t, uint8_t, uint8_t, uint16_t, float, int16_t) = nullptr;
void (*RegisterCorona)(uint64_t, void*, uint8_t, uint8_t, uint8_t, uint8_t, const CVector&, float, float, uint8_t, uint8_t,
                       uint8_t, uint8_t, uint8_t, float, bool, float, bool, float, bool, bool) = nullptr;

void HandleMarkers(uint8_t from, Reader& r) {
    uint8_t n = r.U8();
    std::vector<Area> areas;
    for (uint8_t i = 0; i < n && r.Ok(); ++i) {
        Area a;
        a.id = r.U32();
        a.kind = r.U8();
        a.x1 = r.F32(), a.y1 = r.F32(), a.x2 = r.F32(), a.y2 = r.F32(), a.z = r.F32();
        areas.push_back(a);
    }
    if (!r.Ok() || !net::Net().FromStory(from)) return;
    g_areas = std::move(areas);
    g_areasMs = NowMs();
}

// ---- checkpoints (CREATE_CHECKPOINT) and spheres (ADD_SPHERE): placed as the host has them, as the PC's partner does
struct Marked {
    uint8_t slot = 0;   // 0..19 checkpoints, 32..47 spheres
    uint16_t type = 0;  // the checkpoint's type
    Vec3 pos, dir;
    float size = 0;
};
bool Near(const Vec3& a, const Vec3& b) { return std::fabs(a.x - b.x) + std::fabs(a.y - b.y) + std::fabs(a.z - b.z) < 0.05f; }
bool Same(const Marked& a, const Marked& b) {
    return a.slot == b.slot && a.type == b.type && Near(a.pos, b.pos) && std::fabs(a.size - b.size) < 0.01f;
}
std::map<uint8_t, std::pair<Marked, int>> g_placed;  // slot -> what and its script handle
std::map<uint8_t, float> g_turning;                   // a ring that only turns there (STUNT): turned here, not made anew
uint8_t* g_checkpoints = nullptr;  // CTheScripts::ScriptCheckpointArray: 20 x 16 bytes, "used" first
uint8_t* g_spheres = nullptr;      // CTheScripts::ScriptSphereArray: 16 x 0x18 bytes, "used" first

void Unplace(uint8_t slot, int handle) {
    if (slot >= 32) Cmd(0x03BD).I(handle).Run();  // REMOVE_SPHERE
    else Cmd(0x06D6).I(handle).Run();             // DELETE_CHECKPOINT
}

void HandleMarked(uint8_t from, Reader& r) {
    uint8_t n = r.U8();
    std::vector<Marked> now;
    for (uint8_t i = 0; i < n && r.Ok(); ++i) {
        Marked m;
        m.slot = r.U8();
        m.type = r.U16();
        m.pos = r.Vec(), m.dir = r.Vec();
        m.size = r.F32();
        if (m.type <= 8 && (m.slot < 20 || (m.slot >= 32 && m.slot < 48))) now.push_back(m);
    }
    if (!r.Ok() || !net::Net().FromStory(from)) return;
    for (auto it = g_placed.begin(); it != g_placed.end();) {  // gone or changed
        bool kept = false;
        for (const Marked& m : now) {
            if (!Same(m, it->second.first)) continue;
            if (!Near(m.dir, it->second.first.dir) && it->first < 32 && !g_turning.count(it->first))
                g_turning[it->first] = std::atan2(m.dir.y, m.dir.x) * 57.29578f;  // as SET_CHECKPOINT_HEADING sets it
            it->second.first = m;
            kept = true;
        }
        if (kept) {
            ++it;
            continue;
        }
        g_turning.erase(it->first);
        Unplace(it->first, it->second.second);
        it = g_placed.erase(it);
    }
    for (const Marked& m : now) {
        if (g_placed.count(m.slot)) continue;
        // the engine writes past its arrays when they are full (CTheScripts::AddScriptCheckpoint): a free slot first
        bool sphere = m.slot >= 32, room = false;
        uint8_t* array = sphere ? g_spheres : g_checkpoints;
        for (int i = 0; array && i < (sphere ? 16 : 20) && !room; ++i) room = !array[i * (sphere ? 0x18 : 16)];
        if (!room) continue;
        int h = -1;
        Vec3 to{m.pos.x + m.dir.x, m.pos.y + m.dir.y, m.pos.z + m.dir.z};  // the point it faces (PlaceMarker normalises)
        if (sphere) Cmd(0x03BC).F(m.pos.x).F(m.pos.y).F(m.pos.z).F(m.size).Out(&h).Run();  // ADD_SPHERE
        else Cmd(0x06D5).I(m.type).F(m.pos.x).F(m.pos.y).F(m.pos.z).F(to.x).F(to.y).F(to.z).F(m.size).Out(&h).Run();  // CREATE_CHECKPOINT
        if (h != -1) g_placed[m.slot] = {m, h};
    }
}

}  // namespace

void Install() {
    Highlight = game::Fn<decltype(Highlight)>("_ZN11CTheScripts22HighlightImportantAreaEyfffff");
    RegisterCorona = game::Fn<decltype(RegisterCorona)>("_ZN8CCoronas14RegisterCoronaEyP7CEntityhhhhRK7CVectorffhhhhhfbfbfbb");
    PlaceMarkerSet = game::Fn<decltype(PlaceMarkerSet)>("_ZN10C3dMarkers14PlaceMarkerSetEytR7CVectorfhhhhtfs");
    g_checkpoints = (uint8_t*)game::Addr("_ZN11CTheScripts21ScriptCheckpointArrayE");
    g_spheres = (uint8_t*)game::Addr("_ZN11CTheScripts17ScriptSphereArrayE");
    net::Net().SetHandler(proto::G_MARKER, HandleMarkers);
    net::Net().SetHandler(proto::G_CHECKPOINTS, HandleMarked);
}

void Update() {
    if (!net::Net().Online()) return;
    for (auto it = g_turning.begin(); it != g_turning.end();) {
        auto placed = g_placed.find(it->first);
        if (placed == g_placed.end()) {
            it = g_turning.erase(it);
            continue;
        }
        it->second = std::fmod(it->second + 10.0f, 360.0f);
        Cmd(0x0996).I(placed->second.second).F(it->second).Run();  // SET_CHECKPOINT_HEADING
        ++it;
    }
    if (NowMs() - g_areasMs >= 1000) return;  // stale: the host's game gone or paused
    for (const Area& a : g_areas) {
        uint64_t id = a.id ^ 0x40000000u;  // apart from our own scripts' ids
        if (a.kind == AREA_SPHERE) {
            // as DRAW_SPHERE places it (ProcessCommands900To999: type 1, the size its radius, the colour of a static
            // CRGBA its initialiser makes 255, 0, 0, alpha 228, pulse 2048 and 0.1, no rotation), but each by its own
            // id: the command keys its marker by the script's place, and two of the host's spheres at once were one
            if (!PlaceMarkerSet) continue;
            CVector at{a.x1, a.y1, a.z};
            PlaceMarkerSet(id, 1, at, a.x2, 255, 0, 0, 228, 2048, 0.1f, 0);
        } else if (a.kind == AREA_CORONA) {
            if (!RegisterCorona) continue;
            uint32_t c = (uint32_t)a.y2;
            CVector at{a.x1, a.y1, a.z};
            RegisterCorona(id, nullptr, (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c, 255, at, a.x2, 450.0f, 0, 0, 1, 0, 0, 0.0f,
                           false, 1.5f, false, 15.0f, false, false);  // as DRAW_CORONA
        } else if (Highlight) {
            Highlight(id, a.x1, a.y1, a.x2, a.y2, a.z);
        }
    }
}

// The world goes: the checkpoints placed with it; the host's are placed again from its next list
void OnWorldGone() {
    g_placed.clear();
    g_turning.clear();
}

void Clear() {
    for (auto& [slot, placed] : g_placed) Unplace(slot, placed.second);
    g_placed.clear();
    g_turning.clear();
    g_areas.clear();
}

std::vector<float> Checkpoints() {
    std::vector<float> out;
    for (auto& [slot, placed] : g_placed)
        if (slot < 32) out.insert(out.end(), {placed.first.pos.x, placed.first.pos.y, placed.first.pos.z});
    return out;
}

}  // namespace coop::missionmarkers
