// Hits of people and vehicles, and the events of CLEO+: a script gives a label, and what stands at it runs when the thing
// happens, on the script's own thread and with the thing in a variable of its.
//
// The game's hooks only note what happened: the labels run at the start of the scripts' next frame. A script's code in the
// middle of a hit, or of a person's making, would find the thing half made and could delete it under the game.
#include <algorithm>
#include <map>
#include <set>

#include "features/cleo/CleoThread.h"
#include "shared/game/Game.h"

namespace coop::cleo {

namespace {

using game::Field;

uint32_t g_pass = 1;  // the scripts' frames

// ---- hits

struct Hit {
    int32_t by;  // the person's handle, -1 for none
    int32_t weapon, part;
    float damage;
    uint32_t pass;
    uint32_t at;  // the game's time
};
std::map<int32_t, Hit> g_hits[OBJECT + 1];       // by the kind of what was hit and its handle
std::vector<std::pair<int, int32_t>> g_newHits;  // for the events
constexpr uint32_t kHitLife = 1000;

int32_t Person(void* by) {  // who hit: a person, or the driver of what hit
    int type = by ? Field<uint8_t>(by, 0x5A) & 7 : 0;
    return memory::HandleOf(type == PED ? by : type == VEHICLE ? Field<void*>(by, 0x5A0) : nullptr);
}

void Note(int kind, const void* thing, const Hit& hit) {
    int32_t handle = memory::HandleOf(thing);
    if (handle < 0 || !(hit.damage > 0)) return;
    if (g_hits[kind].size() > 500) g_hits[kind].clear();
    g_hits[kind][handle] = hit;
    if (g_newHits.size() < 200) g_newHits.push_back({kind, handle});
}

// CPedDamageResponseCalculator: who hit 0, the damage 8, the part 0xC, the weapon 0x10; the response's 0xA: counted already
void (*o_pedHit)(void*, void*, void*, bool) = nullptr;
void H_pedHit(void* calculator, void* ped, void* response, bool speak) {
    if (calculator && response && !(Field<uint8_t>(response, 0xA) & 1))
        if (void* by = Field<void*>(calculator, 0))
            Note(PED, ped, {Person(by), Field<int32_t>(calculator, 0x10), Field<int32_t>(calculator, 0xC), Field<float>(calculator, 8), g_pass, Now()});
    o_pedHit(calculator, ped, response, speak);
}

void (*o_carHit)(void*, void*, int, float, game::CVector) = nullptr;
void H_carHit(void* car, void* by, int weapon, float damage, game::CVector at) {
    Note(VEHICLE, car, {Person(by), weapon, 0, damage, g_pass, Now()});
    o_carHit(car, by, weapon, damage, at);
}

// The hit of the frame before, or since the thread's own last look at hits when it looks more seldom than every frame
void LastHit(Thread& t, uint16_t op) {
    int kind = op == 0x0EB5 ? PED : VEHICLE;
    const void* thing = InThing(t, kind);
    if (t.asked != g_pass) t.askedBefore = t.asked, t.asked = g_pass;
    uint32_t since = std::min(t.askedBefore ? t.askedBefore : g_pass - 1, g_pass - 1);
    auto it = g_hits[kind].find(memory::HandleOf(thing));
    bool has = thing && it != g_hits[kind].end() && it->second.pass >= since && Now() - it->second.at < kHitLife;
    Hit h = has ? it->second : Hit{-1, -1, -1, 0, 0, 0};
    Out(t, h.by);
    Out(t, h.weapon);
    if (kind == PED) Out(t, h.part);
    OutF(t, h.damage);
    If(t, has);
}

// ---- the events

constexpr int MADE = 0, SEEN = 10, HURT = 20, BEFORE = 30, AFTER = 31;  // the first three with a thing's kind
struct Event {
    int thread, at;
    int32_t* to;  // the thread's own variable, or a global
};
std::map<int, std::vector<Event>> g_events;
std::set<int32_t> g_known[OBJECT + 1];

void Fire(int moment, int32_t handle) {
    auto it = g_events.find(moment);
    if (it == g_events.end()) return;
    std::erase_if(it->second, [](const Event& e) { return !Find(e.thread); });
    const std::vector<Event> now = it->second;  // what runs may add to them
    for (const Event& e : now) {
        Thread* t = Find(e.thread);
        if (!t || !t->calls.empty()) continue;  // it waits in a function of its, whose variables stand in place of its own
        Script had = t->s;
        if (e.to) *e.to = handle;
        t->s.ip = t->s.base + e.at;
        t->s.wake = 0;
        t->s.sp = 0;
        RunThread(*t);
        // its variables stay as the event left them, and it goes on from where it waited
        t->s.ip = had.ip, t->s.wake = had.wake, t->s.sp = had.sp;
        std::copy(std::begin(had.stack), std::end(had.stack), t->s.stack);
        t->s.condition = had.condition, t->s.logicalOp = had.logicalOp, t->s.notFlag = had.notFlag;
        t->calls.clear();
    }
}

void SetEvent(Thread& t, uint16_t op) {
    static const std::map<uint16_t, int> moments = {{0x0ED3, MADE + PED}, {0x0ED5, MADE + VEHICLE}, {0x0ED7, MADE + OBJECT}, {0x0EDA, SEEN + PED},
                                                    {0x0EDB, SEEN + VEHICLE}, {0x0EDC, SEEN + OBJECT}, {0x0EDE, HURT + PED}, {0x0EDF, HURT + VEHICLE},
                                                    {0x0F0B, BEFORE}, {0x0F0C, AFTER}};
    int moment = moments.at(op), at;
    bool on = In(t);
    if (!Label(t, In(t), at)) return;
    int32_t* to = moment >= BEFORE ? nullptr : Var(t);
    if (t.ended) return;
    auto& list = g_events[moment];
    std::erase_if(list, [&](const Event& e) { return e.thread == t.id && e.at == at && e.to == to; });
    if (!on || list.size() >= 100) return;
    if (moment < SEEN && list.empty()) {  // those there are already were made before
        g_known[moment].clear();
        for (int i = 0; i < memory::Slots(moment); ++i)
            if (void* thing = memory::Slot(moment, i)) g_known[moment].insert(memory::HandleOf(thing));
    }
    list.push_back({t.id, at, to});
}

}  // namespace

void ForgetEvents() {
    for (auto& hits : g_hits) hits.clear();
    g_newHits.clear();
    g_events.clear();
    for (auto& known : g_known) known.clear();
}

void EventsFrame() {
    ++g_pass;
    std::vector<std::pair<int, int32_t>> hits;
    hits.swap(g_newHits);
    if (g_events.empty()) return;
    Fire(BEFORE, 0);
    for (auto [kind, handle] : hits)
        if (memory::OfHandle(kind, handle)) Fire(HURT + kind, handle);
    static auto onScreen = game::Fn<bool (*)(void*)>("_ZN7CEntity13GetIsOnScreenEv");
    for (int kind : {VEHICLE, PED, OBJECT}) {
        bool made = g_events.count(MADE + kind) && !g_events[MADE + kind].empty(), seen = g_events.count(SEEN + kind) && !g_events[SEEN + kind].empty();
        if (!made && !seen) continue;
        std::vector<int32_t> all;
        for (int i = 0; i < memory::Slots(kind); ++i)
            if (void* thing = memory::Slot(kind, i)) all.push_back(memory::HandleOf(thing));
        if (made) {
            std::set<int32_t> known(all.begin(), all.end());
            known.swap(g_known[kind]);
            for (int32_t handle : all)
                if (!known.count(handle) && memory::OfHandle(kind, handle)) Fire(MADE + kind, handle);
        }
        for (int32_t handle : all)
            if (void* thing = seen ? memory::OfHandle(kind, handle) : nullptr; thing && onScreen && onScreen(thing)) Fire(SEEN + kind, handle);
    }
    Fire(AFTER, 0);
}

void AddEvents() {
    Add(0x0EB5, LastHit);
    Add(0x0EB6, LastHit);
    Add(0x0ED0, [](Thread& t, uint16_t) { t.frameOver = true; });
    for (uint16_t op : {0x0ED3, 0x0ED5, 0x0ED7, 0x0EDA, 0x0EDB, 0x0EDC, 0x0EDE, 0x0EDF, 0x0F0B, 0x0F0C}) Add(op, SetEvent);
    game::Hook("_ZN28CPedDamageResponseCalculator21ComputeDamageResponseEP4CPedR18CPedDamageResponseb", (void*)H_pedHit, (void**)&o_pedHit);
    game::Hook("_ZN8CVehicle13InflictDamageEP7CEntity11eWeaponTypef7CVector", (void*)H_carHit, (void**)&o_carHit);
}

}  // namespace coop::cleo
