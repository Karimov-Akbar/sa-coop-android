#include "features/mission-blips/MissionBlips.h"

#include <cmath>
#include <map>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Game.h"
#include "shared/game/Radar.h"
#include "shared/game/Script.h"
#include "shared/net/Session.h"

namespace coop::missionblips {

int (*objectHandle)(uint16_t) = nullptr;
bool (*hostMissionRunning)() = nullptr;

namespace {

using game::Cmd;
using game::Field;
namespace radar = game::radar;

enum : uint8_t { BLIP_SET = 1, BLIP_REMOVE = 2, BLIP_CLEAR = 3 };

struct Record {  // the PC's BlipRecord
    uint8_t index = 0, type = 0, entKind = 0;  // entKind: 0 a place, 1 a car, 2 a person, 3 a player, 4 an object
    uint16_t entId = 0;
    Vec3 pos;
    uint32_t colour = 0;
    uint16_t size = 0;
    uint8_t sprite = 0, flags = 0, display = 0;  // flags: the PC's byte 0x25, our 0x29 (game::radar)
    int16_t enex = -1;
    bool Read(Reader& r) {
        index = r.U8(), type = r.U8(), entKind = r.U8();
        entId = r.U16();
        pos = r.Vec();
        colour = r.U32();
        size = r.U16();
        sprite = r.U8();
        if (sprite >= 64) sprite = 0;  // CRadar::RadarBlipSprites has 64
        flags = r.U8(), display = r.U8();
        enex = r.I16();
        return r.Ok() && std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z);
    }
};

struct Shown {
    Record rec;
    int handle = 0;  // ours, 0: none
    int kind = -1;   // what it is on here (0 a place while its entity is not here)
    uint16_t entId = 0;
};
std::map<uint8_t, Shown> g_blips;
uint64_t g_retryMs = 0;

void RemoveBlip(int& handle) {
    if (radar::Of(handle)) Cmd(0x0164).I(handle).Run();  // REMOVE_BLIP
    radar::Forget(handle);
    handle = 0;
}

// the entity's handle here, -1 when it is not here (yet)
int EntityHandle(const Record& b) {
    switch (b.entKind) {
    case 1: return vehicles::HandleOf(b.entId);
    case 2: return peds::HandleOf(b.entId);
    case 3: {
        if (b.entId != net::Net().MyId()) return players::HandleOf((uint8_t)b.entId);
        static auto getPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
        static auto findPlayer = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
        void* me = findPlayer ? findPlayer(-1) : nullptr;
        return me && getPedRef ? getPedRef(me) : -1;
    }
    case 4: return objectHandle ? objectHandle(b.entId) : -1;  // on the copy of the host's mission object
    default: return -1;
    }
}

// The other game's look, field by field, as the PC's ApplyBlip copies it, in this build's layout (game::radar). Not by
// script commands: DIM_BLIP and the sprite-less ADD_BLIP_FOR_CONTACT_POINT and ADD_SHORT_RANGE_BLIP_FOR_COORD are not
// implemented in the game (gta-reversed registers them unimplemented), and a blip asked so never came. The entrance: a
// blip inside an interior is drawn at the street door (the pizza counter of "Ryder"), else at the interior's own spot far
// out on the map.
void SetLook(uint8_t* t, const Record& b, int kind) {
    Field<uint32_t>(t, radar::COLOUR) = b.colour;
    Field<uint16_t>(t, radar::SCALE) = b.size;
    t[radar::SPRITE] = b.sprite;
    t[radar::FLAGS] = (uint8_t)(b.flags | radar::F_IN_USE);
    t[radar::KIND] = (uint8_t)((t[radar::KIND] & ~3) | (b.display & 3));
    if (kind == 0) Field<game::CVector>(t, radar::POS) = {b.pos.x, b.pos.y, b.pos.z};
    void* enex = b.enex >= 0 ? radar::EnexFor(b.enex, b.pos.x, b.pos.y, b.pos.z) : nullptr;
    Field<void*>(t, radar::ENEX) = enex;
    // where the radar draws one bound to an entrance (CEntryExit::GetPositionRelativeToOutsideWorld), said once a change:
    // "Ryder"'s barber still not at its door on 30.11.2026 with nothing in the log to tell why
    static std::map<uint8_t, std::pair<int16_t, void*>> told;
    if (b.enex >= 0 || b.pos.z > 500.0f) {  // the interiors lie 500 m and more up
        auto& was = told.try_emplace(b.index, int16_t(-2), nullptr).first->second;
        if (was.first != b.enex || was.second != enex) {
            was = {b.enex, enex};
            game::CVector at{b.pos.x, b.pos.y, b.pos.z};
            static auto outside = game::Fn<void (*)(void*, game::CVector*)>("_ZN10CEntryExit33GetPositionRelativeToOutsideWorldER7CVector");
            if (enex && outside) outside(enex, &at);
            LOGI("Host blip %d at %.1f,%.1f,%.1f: the host's entrance %d, ours %d (%.8s): on the radar at %.1f,%.1f", b.index,
                 b.pos.x, b.pos.y, b.pos.z, b.enex, radar::EnexIndex(enex), enex ? (const char*)enex : "-", at.x, at.y);
        }
    }
}

void Apply(Shown& s) {
    const Record& b = s.rec;
    int ent = EntityHandle(b);
    int kind = ent >= 0 ? b.entKind : 0;
    if (s.handle && !radar::Of(s.handle)) radar::Forget(s.handle), s.handle = 0, s.kind = -1;  // went with its entity
    if (s.handle && (s.kind != kind || (kind && s.entId != b.entId))) RemoveBlip(s.handle), s.kind = -1;
    if (!s.handle) {
        int h = 0;
        if (kind == 1) Cmd(0x0186).I(ent).Out(&h).Run();       // ADD_BLIP_FOR_CAR
        else if (kind == 4) Cmd(0x0188).I(ent).Out(&h).Run();  // ADD_BLIP_FOR_OBJECT
        else if (kind != 0) Cmd(0x0187).I(ent).Out(&h).Run();  // ADD_BLIP_FOR_CHAR
        else Cmd(0x018A).F(b.pos.x).F(b.pos.y).F(b.pos.z).Out(&h).Run();  // ADD_BLIP_FOR_COORD
        if (!radar::Of(h)) return;
        radar::Mine(h);
        s.handle = h, s.kind = kind, s.entId = b.entId;
    }
    SetLook(radar::Of(s.handle), b, kind);
}

void HandleBlip(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    auto& session = net::Net();
    if (!session.FromStory(from)) return;
    if (op == BLIP_SET) {
        Record b;
        if (!b.Read(r)) return;
        Shown& s = g_blips[b.index];
        s.rec = b;
        Apply(s);
    } else if (op == BLIP_REMOVE) {
        uint8_t index = r.U8();
        if (!r.Ok()) return;
        if (auto it = g_blips.find(index); it != g_blips.end()) {
            RemoveBlip(it->second.handle);
            g_blips.erase(it);
        }
    } else if (op == BLIP_CLEAR) {
        Clear();
    }
}

// The host's story start points (G_CONTACTS) on our radar as its game shows them (the PC's TakeHostContacts): an own
// point the host has too is dressed as the host's, an own point it has not is hidden (the display's bits cleared: no blip
// and no yellow cylinder, CRadar::DrawCoordBlip and Draw3dMarkers), and a point only the host has is added. Our own
// story's points belong to another story here (the phone's own save), and none of them starts a mission of ours beside
// a host. Unlike the PC's partner, which plays the session in the host's world, the phone plays in its own: a hidden or
// dressed point goes into a save as it was and comes back at the session's end (game::radar), and an added one goes into
// no save.
struct Contact {
    Vec3 pos;
    uint8_t sprite = 0, flags = 0, display = 0;
    uint32_t colour = 0;
    uint16_t size = 0;
    int16_t enex = -1;
    bool Same(const uint8_t* t) const {  // a trace at this point: its look changes (a mission hides them)
        const auto& p = Field<game::CVector>(t, radar::POS);
        return t[radar::SPRITE] == sprite && std::hypot(p.x - pos.x, p.y - pos.y) < 2.0f && std::fabs(p.z - pos.z) < 3.0f;
    }
};
std::vector<Contact> g_hostContacts;
bool g_haveHostContacts = false;
std::vector<int> g_added;  // ours, for the host's points no own trace stands for
size_t g_saidHidden = 0, g_saidAdded = 0;

// a story's start point: a contact point in use, not a property's, a save disk's or a gym's (the PC's MissionContact)
bool MissionContact(const uint8_t* t) {
    if (!radar::InUse(t) || radar::Type(t) != radar::TYPE_CONTACT) return false;
    uint8_t s = t[radar::SPRITE];
    return s != 31 && s != 32 && s != 35 && s != 54;
}

void SetContactLook(uint8_t* t, const Contact& c, bool own) {
    Field<uint32_t>(t, radar::COLOUR) = c.colour;
    Field<uint16_t>(t, radar::SCALE) = c.size;
    t[radar::FLAGS] = (uint8_t)(c.flags | radar::F_IN_USE);
    // while the host's mission runs its game draws none of them (CRadar::Draw3dMarkers and DrawCoordBlip skip contact
    // points on a mission; the PC partner's RadarOnMission): here its red cylinder stood in the street (24.11)
    bool shown = !(hostMissionRunning && hostMissionRunning());
    t[radar::KIND] = (uint8_t)((t[radar::KIND] & ~3) | (shown ? c.display & 3 : 0));
    if (!own) Field<void*>(t, radar::ENEX) = c.enex >= 0 ? radar::EnexFor(c.enex, c.pos.x, c.pos.y, c.pos.z) : nullptr;
}

void TakeHostContacts() {
    if (!g_haveHostContacts || !net::Net().Online() || net::Net().IsHost()) return;
    const size_t n = g_hostContacts.size();
    std::vector<bool> taken(n, false);
    for (auto it = g_added.begin(); it != g_added.end();) {  // ours: each stands for one of the host's while it has it
        uint8_t* t = radar::Of(*it);
        size_t k = 0;
        while (t && k < n && (taken[k] || !g_hostContacts[k].Same(t))) ++k;
        if (!t || k == n) {
            RemoveBlip(*it);
            it = g_added.erase(it);
            continue;
        }
        taken[k] = true;
        SetContactLook(t, g_hostContacts[k], false);
        ++it;
    }
    size_t hidden = 0;
    for (int i = 0; i < radar::kTraces; ++i) {
        uint8_t* t = radar::At(i);
        if (!MissionContact(t) || radar::IsMine(i)) continue;
        size_t k = 0;
        while (k < n && (taken[k] || !g_hostContacts[k].Same(t))) ++k;
        radar::KeepLook(i);
        radar::HiddenUnderHost(i, k == n);
        if (k == n) {
            t[radar::KIND] &= (uint8_t)~3;
            ++hidden;
            continue;
        }
        taken[k] = true;
        SetContactLook(t, g_hostContacts[k], true);
    }
    for (size_t k = 0; k < n; ++k) {
        if (taken[k]) continue;
        const Contact& c = g_hostContacts[k];
        int h = 0;
        Cmd(0x02A7).F(c.pos.x).F(c.pos.y).F(c.pos.z).I(c.sprite).Out(&h).Run();  // ADD_SPRITE_BLIP_FOR_CONTACT_POINT
        if (!radar::Of(h)) continue;
        radar::Mine(h);
        g_added.push_back(h);
        SetContactLook(radar::Of(h), c, false);
    }
    if (hidden != g_saidHidden || g_added.size() != g_saidAdded) {
        g_saidHidden = hidden, g_saidAdded = g_added.size();
        LOGI("The host's start points: %zu, %zu of them added here, %zu of our own hidden", n, g_added.size(), hidden);
    }
}

void HandleContacts(uint8_t from, Reader& r) {
    if (net::Net().IsHost() || from != net::Net().HostId()) return;
    uint8_t n = r.U8();
    std::vector<Contact> list;
    for (uint8_t i = 0; i < n && r.Ok(); ++i) {
        Contact c;
        c.pos = r.Vec();
        c.sprite = r.U8();
        if (c.sprite >= 64) c.sprite = 0;
        c.flags = r.U8();
        c.display = r.U8() & 3;
        c.colour = r.U32();
        c.size = r.U16();
        c.enex = r.I16();
        if (!std::isfinite(c.pos.x) || !std::isfinite(c.pos.y) || !std::isfinite(c.pos.z)) return;
        list.push_back(c);
    }
    if (!r.Ok()) return;
    g_hostContacts = std::move(list);
    g_haveHostContacts = true;
    TakeHostContacts();
}

// A co-op save (radar::kCoopContact) holds the host's start points ours stood for as plain contact points no script of ours
// knows. In a game of our own (no host's world on it) such a point goes once a point of our story stands there (the
// story's own made again) or a mission starts by it (the mission's script would have taken its own away).
void TidyCoopContacts() {
    static uint64_t ms = 0;
    if (NowMs() - ms < 1000) return;
    ms = NowMs();
    static auto findPlayer = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    static auto* flag = (const int32_t*)game::Addr("_ZN11CTheScripts14OnAMissionFlagE");
    static auto* space = (const uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    void* me = findPlayer ? findPlayer(-1) : nullptr;
    auto* m = me ? Field<uint8_t*>(me, 0x18) : nullptr;
    if (!m) return;
    const game::CVector& p = *(game::CVector*)(m + 0x30);
    bool onMission = flag && space && *flag > 0 && Field<int32_t>(space, *flag) != 0;
    for (int i = 0; i < radar::kTraces; ++i) {
        uint8_t* t = radar::At(i);
        if (!MissionContact(t) || Field<uint32_t>(t, radar::COLOUR) != radar::kCoopContact) continue;
        const auto& at = Field<game::CVector>(t, radar::POS);
        bool twin = false;
        for (int j = 0; j < radar::kTraces && !twin; ++j) {
            const uint8_t* o = radar::At(j);
            if (j == i || !MissionContact(o) || Field<uint32_t>(o, radar::COLOUR) == radar::kCoopContact) continue;
            const auto& q = Field<game::CVector>(o, radar::POS);
            twin = o[radar::SPRITE] == t[radar::SPRITE] && std::hypot(q.x - at.x, q.y - at.y) < 3.0f;
        }
        bool started = onMission && std::hypot(p.x - at.x, p.y - at.y) < 15.0f;
        if (!twin && !started) continue;
        int handle = i | (int)Field<uint16_t>(t, radar::COUNTER) << 16;
        Cmd(0x0164).I(handle).Run();  // REMOVE_BLIP
        LOGI("A start point of a co-op save at %.0f,%.0f gone: %s", at.x, at.y, twin ? "the story's own is there" : "a mission began by it");
    }
}

}  // namespace

void Install() {
    net::Net().SetHandler(proto::G_BLIP, HandleBlip);
    net::Net().SetHandler(proto::G_CONTACTS, HandleContacts);
}

void Update() {
    if (!net::Net().Online() || net::Net().IsHost()) TidyCoopContacts();
    if (!net::Net().Online()) return;
    if (net::Net().IsHost() && (g_haveHostContacts || !g_added.empty())) ClearContacts();  // we host now: our own story
    if (NowMs() - g_retryMs < 1000) return;
    g_retryMs = NowMs();
    TakeHostContacts();  // our own scripts may set their points again
    for (auto& [index, s] : g_blips) {  // the blip went with a copy made again, or its entity came at last
        if (!radar::Of(s.handle) || (s.kind != s.rec.entKind && EntityHandle(s.rec) >= 0)) Apply(s);
    }
}

// The world goes: the blips with it (CRadar::Initialise); an old handle could be a new world's blip, which ours removed.
// The host's records stay: shown again in the next world (Update), the added start points too (TakeHostContacts).
void OnWorldGone() {
    for (auto& [index, s] : g_blips) s.handle = 0, s.kind = -1;
    g_added.clear();
}

void Clear() {
    for (auto& [index, s] : g_blips) RemoveBlip(s.handle);
    g_blips.clear();
}

void ClearContacts() {
    for (int& h : g_added) RemoveBlip(h);
    g_added.clear();
    g_hostContacts.clear();
    g_haveHostContacts = false;
    g_saidHidden = g_saidAdded = 0;
    radar::PutBackAll();  // our own points as they were
}

}  // namespace coop::missionblips
