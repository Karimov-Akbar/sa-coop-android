#include "shared/game/Radar.h"

#include <cmath>
#include <map>
#include <set>
#include <vector>

#include "common/lib/log/Log.h"
#include "shared/game/Game.h"
#include "shared/game/Overlay.h"
#include "shared/game/Script.h"

namespace coop::game::radar {

namespace {

uint8_t* g_traces = nullptr;
uint8_t* g_menu = nullptr;  // gMobileMenu
std::set<int> g_mine;       // handles

struct Look {
    uint16_t counter = 0;
    uint32_t colour = 0;
    uint16_t scale = 0;
    void* enex = nullptr;
    uint8_t sprite = 0, flags = 0, kind = 0;
};
std::map<int, Look> g_looks;  // index: the own look of a trace changed for the session
std::set<int> g_hiddenUnderHost;  // of those: hidden, the host has no such point
uint32_t g_restarts = 0;

// a save loaded or a new game: the traces are our game's own again (game::overlay::Restarts)
void Fresh() {
    if (g_restarts == overlay::Restarts()) return;
    g_restarts = overlay::Restarts();
    g_looks.clear();
    g_hiddenUnderHost.clear();
    g_mine.clear();
}

Look Read(const uint8_t* t) {
    Look l;
    l.counter = Field<uint16_t>(t, COUNTER);
    l.colour = Field<uint32_t>(t, COLOUR);
    l.scale = Field<uint16_t>(t, SCALE);
    l.enex = Field<void*>(t, ENEX);
    l.sprite = t[SPRITE], l.flags = t[FLAGS], l.kind = t[KIND];
    return l;
}

void Write(uint8_t* t, const Look& l) {
    Field<uint32_t>(t, COLOUR) = l.colour;
    Field<uint16_t>(t, SCALE) = l.scale;
    Field<void*>(t, ENEX) = l.enex;
    t[SPRITE] = l.sprite, t[FLAGS] = l.flags, t[KIND] = l.kind;
}

bool Lives(int index, uint16_t counter) {
    uint8_t* t = At(index);
    return InUse(t) && Field<uint16_t>(t, COUNTER) == counter;
}

// CRadar::Save: our blips out of it, the own looks in, for the save alone. A co-op save (overlay::coopSave: a partner's
// save with the host's world on ours, which the PC's partner's save is) keeps the host's start points ours stood for,
// marked (kCoopStory), and leaves out our own ones the host has no such point for.
void (*o_save)() = nullptr;
void HookSave() {
    Fresh();
    bool coop = overlay::coopSave && overlay::coopSave();
    std::vector<std::pair<uint8_t*, uint8_t>> out;
    std::vector<std::pair<uint8_t*, uint32_t>> marked;
    for (int h : g_mine)
        if (uint8_t* t = Of(h)) {
            if (coop && Type(t) == TYPE_CONTACT) {
                marked.push_back({t, Field<uint32_t>(t, COLOUR)}), Field<uint32_t>(t, COLOUR) = kCoopStory;
                continue;
            }
            out.push_back({t, t[FLAGS]}), t[FLAGS] &= ~F_IN_USE;
        }
    std::vector<std::pair<uint8_t*, Look>> session;
    for (auto& [i, own] : g_looks)
        if (Lives(i, own.counter)) {
            if (coop && g_hiddenUnderHost.count(i)) out.push_back({At(i), At(i)[FLAGS]}), At(i)[FLAGS] &= ~F_IN_USE;
            else session.push_back({At(i), Read(At(i))}), Write(At(i), own);
        }
    o_save();
    for (auto& [t, l] : session) Write(t, l);
    for (auto& [t, flags] : out) t[FLAGS] = flags;
    for (auto& [t, colour] : marked) Field<uint32_t>(t, COLOUR) = colour;
    if (!out.empty() || !session.empty() || !marked.empty())
        LOGI("A save: %zu blips of the session left out, %zu own ones as they were, %zu of the host's start points kept",
             out.size(), session.size(), marked.size());
}

struct Pool {
    uint8_t* objects = nullptr;
    const int8_t* byteMap = nullptr;
    int size = 0;
};
bool GetPool(Pool& p) {
    auto** slot = (uint8_t**)Address(Unexported::ENEX_POOL);
    uint8_t* pool = slot ? *slot : nullptr;
    if (!pool) return false;
    p.objects = Field<uint8_t*>(pool, 0);
    p.byteMap = Field<const int8_t*>(pool, 8);
    p.size = Field<int32_t>(pool, 0x10);
    return p.objects && p.byteMap && p.size > 0 && p.size < 4096;
}

// how far the interior side of entrance e is from x, y, z: the exit the radar measures a blip from
// (GetPositionRelativeToOutsideWorld: m_pLink, else the entrance itself, when its area is an interior's). A street door's
// own area is 0 and its link's the interior's (the map files' enex lines): asked for an area of its own, no street door
// passed and the door inside was taken, which moves the blip nowhere ("Ryder"'s barber far out in Red County, 30.11.2026).
// So the door inside, one beside the blip itself, does not pass.
bool LeadsTo(const uint8_t* e, float x, float y, float z, float& d) {
    const uint8_t* link = Field<const uint8_t*>(e, 0x38);
    const uint8_t* to = link ? link : e;
    if (!to[0x32]) return false;
    const float* r = (const float*)(e + 0x08);  // m_recEntrance, m_fEntranceZ +0x18
    if (std::hypot((r[0] + r[2]) * 0.5f - x, (r[1] + r[3]) * 0.5f - y) < 200.0f && std::fabs(Field<float>(e, 0x18) - z) < 200.0f) return false;
    const float* exit = (const float*)(to + 0x20);
    d = std::sqrt((exit[0] - x) * (exit[0] - x) + (exit[1] - y) * (exit[1] - y) + (exit[2] - z) * (exit[2] - z));
    return d < 200.0f;
}

}  // namespace

bool Install() {
    g_traces = (uint8_t*)Addr("_ZN6CRadar13ms_RadarTraceE");
    g_menu = (uint8_t*)Addr("gMobileMenu");
    if (!g_traces) return false;
    Hook("_ZN6CRadar4SaveEv", (void*)HookSave, (void**)&o_save);
    return true;
}

bool IsCoopContact(const uint8_t* t) {
    uint32_t colour = Field<uint32_t>(t, COLOUR);
    return colour == kCoopContact || colour == kCoopStory;
}

uint8_t* At(int index) { return g_traces && index >= 0 && index < kTraces ? g_traces + index * kTraceSize : nullptr; }

uint8_t* Of(int handle) {
    if (handle == 0 || handle == -1) return nullptr;
    uint8_t* t = At(handle & 0xFFFF);
    return InUse(t) && Field<uint16_t>(t, COUNTER) == (uint16_t)((uint32_t)handle >> 16) ? t : nullptr;
}

void Mine(int handle) {
    if (handle && handle != -1) g_mine.insert(handle);
}
void Forget(int handle) { g_mine.erase(handle); }
bool IsMine(int index) {
    Fresh();
    for (int h : g_mine)
        if ((h & 0xFFFF) == index && Of(h)) return true;
    return false;
}

void HiddenUnderHost(int index, bool hidden) {
    Fresh();
    if (hidden) g_hiddenUnderHost.insert(index);
    else g_hiddenUnderHost.erase(index);
}

void KeepLook(int index) {
    Fresh();
    uint8_t* t = At(index);
    if (!InUse(t)) return;
    auto it = g_looks.find(index);
    if (it != g_looks.end() && it->second.counter == Field<uint16_t>(t, COUNTER)) return;  // kept already
    g_looks[index] = Read(t);
}

void PutBack(int index) {
    Fresh();
    auto it = g_looks.find(index);
    if (it == g_looks.end()) return;
    if (Lives(index, it->second.counter)) Write(At(index), it->second);
    g_looks.erase(it);
    g_hiddenUnderHost.erase(index);
}

void PutBackAll() {
    Fresh();
    for (auto& [i, own] : g_looks)
        if (Lives(i, own.counter)) Write(At(i), own);
    g_looks.clear();
    g_hiddenUnderHost.clear();
}

bool Kept(int index) {
    Fresh();
    auto it = g_looks.find(index);
    return it != g_looks.end() && Lives(index, it->second.counter);
}

int MapTarget() { return g_menu ? Field<int32_t>(g_menu, 0x68) : 0; }

void* EnexAt(int index) {
    Pool p;
    return GetPool(p) && index >= 0 && index < p.size && p.byteMap[index] >= 0 ? p.objects + (size_t)index * 0x40 : nullptr;
}

int EnexIndex(const void* enex) {
    Pool p;
    if (!enex || !GetPool(p) || (const uint8_t*)enex < p.objects) return -1;
    size_t i = (size_t)((const uint8_t*)enex - p.objects) / 0x40;
    return i < (size_t)p.size && p.byteMap[i] >= 0 ? (int)i : -1;
}

void* StreetDoorOf(int area, float x, float y, float hx, float hy) {
    Pool p;
    if (area == 0 || !GetPool(p)) return nullptr;
    auto spot = [](const uint8_t* e, float& sx, float& sy) {  // the middle of its rectangle (0x08: x1, y1, x2, y2)
        const float* r = (const float*)(e + 0x08);
        sx = (r[0] + r[2]) * 0.5f, sy = (r[1] + r[3]) * 0.5f;
    };
    void* best = nullptr;
    float bestD = 1e30f;
    for (int i = 0; i < p.size; ++i) {
        const uint8_t* e = p.objects + (size_t)i * 0x40;
        const uint8_t* link = p.byteMap[i] >= 0 ? Field<const uint8_t*>(e, 0x38) : nullptr;  // m_pLink: its other side
        if (!link || (int8_t)e[0x32] != 0 || (int8_t)link[0x32] != area) continue;            // m_nArea: on the street
        float ix, iy, sx, sy;
        spot(link, ix, iy);
        if (std::hypot(ix - x, iy - y) > 150.0f) continue;
        spot(e, sx, sy);
        if (float d = std::hypot(sx - hx, sy - hy); d < bestD) bestD = d, best = (void*)e;
    }
    return best;
}

void LightArea(int area, float x, float y) {
    static auto start = Fn<void (*)(int, bool)>("_ZN10CTimeCycle16StartExtraColourEib");
    static auto stop = Fn<void (*)(bool)>("_ZN10CTimeCycle15StopExtraColourEb");
    Pool p;
    int sky = 0;
    float best = 150.0f;
    for (int i = 0; area != 0 && GetPool(p) && i < p.size; ++i) {
        const uint8_t* e = p.objects + (size_t)i * 0x40;
        if (p.byteMap[i] < 0 || (int8_t)e[0x32] != area) continue;  // m_nArea: the door is in this interior
        const float* r = (const float*)(e + 0x08);                    // m_recEntrance
        if (float d = std::hypot((r[0] + r[2]) * 0.5f - x, (r[1] + r[3]) * 0.5f - y); d < best) best = d, sky = e[0x33];
    }
    if (sky && start) start(sky - 1, false);
    else if (!sky && stop) stop(false);
}

void UseStreetDoor(int area, float x, float y, float hx, float hy) {
    static auto findPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    static auto getPedRef = Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    static auto* currArea = (const int32_t*)Addr("_ZN5CGame8currAreaE");
    void* me = area != 0 && findPlayerPed ? findPlayerPed(-1) : nullptr;
    auto* door = me && getPedRef ? (const uint8_t*)StreetDoorOf(area, x, y, hx, hy) : nullptr;
    if (!door) return;
    const float* r = (const float*)(door + 0x08);
    float dx = (r[0] + r[2]) * 0.5f, dy = (r[1] + r[3]) * 0.5f;
    Cmd(0x08AD).I(getPedRef(me)).F(dx).F(dy).F(3.0f).Run();  // SET_CHAR_HAS_USED_ENTRY_EXIT
    // in there all the same, whatever area the command took from the door
    int set = Field<int8_t>(me, 0x4B), visible = currArea ? *currArea : area;
    if (set != area) Field<int8_t>(me, 0x4B) = (int8_t)area;
    if (visible != area) Cmd(0x04BB).I(area).Run();  // SET_AREA_VISIBLE
    LOGI("Into area %d as through the door at %.1f,%.1f (the door set area %d, visible %d)", area, dx, dy, set, visible);
}

void* EnexFor(int index, float x, float y, float z) {
    Pool p;
    if (index < 0 || !GetPool(p)) return nullptr;
    float d = 0.0f;
    if (index < p.size && p.byteMap[index] >= 0 && LeadsTo(p.objects + (size_t)index * 0x40, x, y, z, d))
        return p.objects + (size_t)index * 0x40;
    void* best = nullptr;
    float bestD = 200.0f;
    for (int i = 0; i < p.size; ++i)
        if (p.byteMap[i] >= 0 && LeadsTo(p.objects + (size_t)i * 0x40, x, y, z, d) && d < bestD) best = p.objects + (size_t)i * 0x40, bestD = d;
    if (best) LOGD("Entrance %d of another game is %d here", index, EnexIndex(best));
    return best;
}

}  // namespace coop::game::radar
