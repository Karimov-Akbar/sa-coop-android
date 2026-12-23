#include "features/cheats/Cheats.h"

#include <cstring>
#include <utility>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "features/cheats/MapTeleport.h"
#include "shared/game/Game.h"
#include "shared/game/Gxt.h"
#include "shared/game/Script.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/chat/Chat.h"

namespace coop::cheats {

namespace {

using game::Cmd;
using game::Field;

constexpr int kCheats = 111;
constexpr uint32_t kSystem = 0xFFC8C8C8;
// CPed: m_pPlayerData 0x540 (its m_pPedClothesDesc at +8, CPedClothesDesc 0x78 bytes), m_ePedState 0x54C, weapons 0x730
// by 0x20 (the type first), m_nActiveWeaponSlot 0x8DC
constexpr int kPlayerData = 0x540, kDataClothes = 0x08, kPedState = 0x54C, kWeapons = 0x730, kWeaponSize = 0x20, kSlot = 0x8DC;
constexpr size_t kClothesSize = 0x78;
constexpr int PEDSTATE_DRIVING = 50, WEAPON_KATANA = 8;

char* g_string = nullptr;                // CCheat::m_CheatString[30], the newest key first
uint8_t* g_active = nullptr;             // CCheat::m_aCheatsActive
void (**g_functions)() = nullptr;        // CCheat::m_aCheatFunctions
const uint32_t* g_hashes = nullptr;      // CCheat::m_aCheatHashKeys
const uint8_t* g_cutscene = nullptr;     // CCutsceneMgr::ms_running: AddToCheatString takes no key in a cutscene
uint32_t (*GetKey)(const char*) = nullptr;  // CKeyGen::GetKey
void* (*FindPlayerPed)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
void (*RebuildPlayer)(void*, bool) = nullptr;  // CClothes::RebuildPlayer
// what AddToCheatString does besides the cheat (2.11.311, 0x3E13A4-0x3E1490): the help line, its warning once a run
// (its own bool, Unexported::CHEAT_WARNED), the times cheated (stat 137) and CCheat::m_bHasPlayerCheated
void (*SetHelpMessage)(const char*, int16_t*, bool, bool, bool, uint32_t) = nullptr;
void (*IncrementStat)(uint16_t, float) = nullptr;
uint8_t* g_cheated = nullptr;
uint8_t* g_warned = nullptr;
constexpr uint16_t STAT_TIMES_CHEATED = 137;
int g_asked = -1;  // the menu's cheat for the next Update
int g_spawnAsked = -1, g_spawnModel = -1;  // the vehicle list's: asked for the next Update, the last one done
uint8_t g_spawnColour[4] = {};
Spawned g_spawned = Spawned::NONE;
void* (*VehicleCheat)(int) = nullptr;  // CCheat::VehicleCheat

// the PC's numbers (the protocol's)
bool WorldCheat(int id) {
    switch (id) {
    case 6: case 7: case 8: case 9: case 10:  // weather
    case 11: case 12: case 13:                // faster clock, faster and slower gameplay
    case 14: case 15: case 16:                // mayhem, bounty, everyone armed
    case 26: case 27: case 28:                // blow up all cars, invisible cars, perfect handling
    case 30: case 31: case 32: case 33: case 34: case 35:  // green lights, aggressive drivers, pink/black traffic, water
    case 39: case 40: case 41: case 42: case 43: case 44: case 45: case 46: case 47: case 48: case 49:  // themes, gangs
    case 53: case 54: case 55: case 56: case 57: case 58:  // nitro, floating cars, midnight, orange sky, storms
    case 69: case 70: case 74: case 75:       // riot, funhouse, reduced and country traffic
        return true;
    }
    return false;
}
bool OneShot(int id) { return (id >= 6 && id <= 10) || id == 12 || id == 13 || id == 26 || id == 57 || id == 58; }
int Here(int pc) { return pc < 3 ? pc : pc < 38 ? pc + 7 : pc + 8; }
int ThePcs(int here) {  // -1: this build's own
    if (here < 3) return here;
    if (here < 10 || here == 45 || here >= 100) return -1;
    return here < 45 ? here - 7 : here - 8;
}

// The mayhem cheat outlives itself in the game: turned on it makes the ped types hate the first 20 types in their
// relations (CPedType::ms_apPedTypes, a CAcquaintance of five masks a type, respect to hate) and every ped there is hate
// types 4-22, turned off it only turns its switch. The table is in the save, so the people of a mission fought each other
// for good, and CAT_3 stood still over a man killed in its scene (22.12.2026). Not every type is spoilt: one that hates
// any of the 20 by ped.dat (cops, gangs, criminals, prostitutes) is left as it is (REA 0x5B53BC). The mark of a spoilt one
// is its hate for the types 2 and 3 (PLAYER_NETWORK, PLAYER_UNUSED), whom neither ped.dat nor the story's scripts name.
constexpr int kPedTypes = 32, kRelations = 5, kHate = 4, MAYHEM = 21;
constexpr uint32_t kNobody = 0xC, kTypesHated = 0xFFFFF, kPedsHated = 0x7FFFF0;
constexpr int kPedSize = 0x9C8, kPedType = 0x720, kPedRelations = 0x63C;
using Relations = uint32_t[kRelations];
Relations** g_types = nullptr;        // CPedType::ms_apPedTypes
Relations g_clean[kPedTypes] = {};    // as ped.dat has them, before any save is loaded over them
bool g_cleanKnown = false;
bool g_mayhemDue = false;             // a save was loaded or the cheat used: looked over once, as soon as the cheat is off
uint8_t** g_peds = nullptr;           // CPools::ms_pPedPool: the peds, a flag byte each (bit 7: free), how many

void (*o_loadPedData)() = nullptr;
void H_loadPedData() {
    o_loadPedData();
    if (!*g_types) return;
    memcpy(g_clean, *g_types, sizeof g_clean);
    g_cleanKnown = true;
}
bool (*o_loadTypes)() = nullptr;
bool H_loadTypes() {
    g_mayhemDue = true;
    return o_loadTypes();
}
void (*o_mayhem)() = nullptr;
void H_mayhem() {
    g_mayhemDue = true;
    o_mayhem();
}

// what it still hates of these goes back to what it was: a relation a script has set since stays
void Mend(Relations& r, const Relations& clean, uint32_t hated) {
    uint32_t bits = r[kHate] & hated;
    for (int k = 0; k < kRelations; ++k) r[k] = (r[k] & ~bits) | (clean[k] & bits);
}

// not every frame: a script of the player's own may set people on each other on purpose
void MendMayhem() {
    if (!g_mayhemDue || g_active[MAYHEM] || !g_cleanKnown || !*g_types) return;
    g_mayhemDue = false;
    Relations* types = *g_types;
    int mended = 0, peds = 0;
    for (int i = 4; i <= 22; ++i) {
        if ((types[i][kHate] & kNobody) != kNobody || (g_clean[i][kHate] & kNobody) == kNobody) continue;
        Mend(types[i], g_clean[i], kTypesHated);
        ++mended;
    }
    uint8_t* pool = g_peds ? *g_peds : nullptr;
    for (int i = 0; pool && i < Field<int32_t>(pool, 0x10); ++i) {
        if (Field<uint8_t*>(pool, 8)[i] & 0x80) continue;
        uint8_t* ped = Field<uint8_t*>(pool, 0) + (size_t)i * kPedSize;
        uint32_t type = Field<uint32_t>(ped, kPedType);
        if (type < 2 || type >= kPedTypes) continue;  // the players, whom the cheat leaves alone
        auto& r = Field<Relations>(ped, kPedRelations);
        bool born = (r[kHate] & kNobody) == kNobody;  // of a spoilt type; else there already when the cheat came
        if (!born && (r[kHate] & 0xFFFF0) != 0xFFFF0) continue;
        Mend(r, types[type], born ? kTypesHated | kPedsHated : kPedsHated);
        ++peds;
    }
    if (mended || peds) LOGI("The mayhem cheat is off: the relations of %d ped types and %d people are as they were", mended, peds);
}

// the cheat the key completes: the game's own search over the string with the key put first (AddToCheatString: the
// newest keys first, the longest run first, at least 6 keys)
int Completes(char key) {
    char s[30];
    s[0] = key;
    memcpy(s + 1, g_string, 28);
    s[29] = 0;
    for (int len = (int)strnlen(s, sizeof s); len >= 6; --len) {
        char t[30];
        memcpy(t, s, len);
        t[len] = 0;
        uint32_t h = GetKey(t);
        for (int j = 0; j < kCheats; ++j)
            if (g_hashes[j] == h) return j;
    }
    return -1;
}

bool Banned() {
    auto& s = net::Net();
    // the host turned cheat codes off, its own too since 0.3.6 (the PC's #185); the host's world cheats still come (Handle)
    return s.Online() && !s.PartnerCheats();
}

// a world cheat just applied here, to the others
void Send(int here) {
    auto& s = net::Net();
    int id = ThePcs(here);
    if (!s.Online() || id < 0 || !WorldCheat(id)) return;
    Writer w(proto::G_CHEAT);
    w.U8((uint8_t)id);
    w.U8(g_active[here] ? 1 : 0);  // as it is now, applied
    s.Send(proto::CH_RELIABLE, w);
    LOGI("Cheat %d sent", id);
}

void (*o_add)(char) = nullptr;
void HookAdd(char key) {
    auto& s = net::Net();
    if (Banned()) return;
    int here = s.Online() && key && !(g_cutscene && *g_cutscene) ? Completes(key) : -1;
    o_add(key);
    if (here >= 0 && !g_string[0]) Send(here);  // applied: the game empties the string
}

void Help(const char* key) {
    if (int16_t* text = SetHelpMessage ? game::GxtByKey(key, "") : nullptr) SetHelpMessage(key, text, true, false, false, 0);
}

uint8_t* Clothes(void* ped) {
    uint8_t* data = Field<uint8_t*>(ped, kPlayerData);
    return data ? Field<uint8_t*>(data, kDataClothes) : nullptr;
}

void Handle(uint8_t from, Reader& r) {
    int id = r.U8();
    bool on = r.U8() != 0;
    auto& s = net::Net();
    void* me = FindPlayerPed(-1);
    if (!r.Ok() || from == s.MyId() || !WorldCheat(id) || !me) return;
    if (from != s.HostId() && !s.PartnerCheats()) return;  // a partner whose game types cheats all the same
    int here = Here(id);
    // a theme dresses whoever applies it (the beach party, the gimp suit, the funhouse, country) and the ninja one arms
    // him with a katana: the theme is the world's, the look and the katana our player's (the PC's #43)
    uint8_t* look = Clothes(me);
    uint8_t kept[kClothesSize];
    if (look) memcpy(kept, look, sizeof kept);
    int melee = Field<int32_t>(me, kWeapons + kWeaponSize);  // the hand weapon's slot
    int8_t slot = Field<int8_t>(me, kSlot);
    int current = slot >= 0 && slot < 13 ? Field<int32_t>(me, kWeapons + slot * kWeaponSize) : 0;
    if (OneShot(id) || (g_active[here] != 0) != on) {
        if (g_functions[here]) g_functions[here]();
        else g_active[here] ^= 1;
    }
    if (look && memcmp(look, kept, sizeof kept) != 0) {
        memcpy(look, kept, sizeof kept);
        if (Field<int32_t>(me, kPedState) != PEDSTATE_DRIVING && RebuildPlayer) RebuildPlayer(me, false);
    }
    if (int h = GetPedRef(me); Field<int32_t>(me, kWeapons + kWeaponSize) == WEAPON_KATANA && melee != WEAPON_KATANA) {
        Cmd(0x0555).I(h).I(WEAPON_KATANA).Run();               // REMOVE_WEAPON_FROM_CHAR
        if (melee) Cmd(0x01B2).I(h).I(melee).I(1).Run();       // GIVE_WEAPON_TO_CHAR: its own back
        Cmd(0x01B9).I(h).I(current).Run();                     // SET_CURRENT_CHAR_WEAPON
    }
    chat::Add(Format(TR("Чит-код игрока %s сработал и у вас.", "%s's cheat works for you too."), s.PeerName(from).c_str()),
              kSystem);
    LOGI("Cheat %d (%d here) from player %d applied", id, here, from);
}

}  // namespace

bool On(int here) { return g_active && here >= 0 && here < kCheats && g_active[here]; }

std::string Blocked() {
    if (!g_active || !g_functions) return TR("В этой игре чит-коды недоступны.", "Cheat codes are not available in this game.");
    if (Banned())
        return net::Net().IsHost() ? TR("Чит-коды отключены у всех, и у вас тоже.", "Cheat codes are off for everyone, including you.")
                                   : TR("Хост отключил чит-коды.", "The host has turned off cheat codes.");
    if (g_cutscene && *g_cutscene) return TR("Во время катсцены чит-коды не работают.", "Cheat codes do not work during a cutscene.");
    return {};
}

void Apply(int here) {
    if (here >= 0 && here < kCheats) g_asked = here;
}

bool Pending() { return g_asked >= 0; }

// the vehicle list's model put down (by the game's own vehicle cheat), counted as a typed cheat is counted
static void Spawn(int model) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me || !VehicleCheat || !Blocked().empty()) return;
    g_spawnModel = model;
    if (Field<int8_t>(me, 0x4B) != 0) {  // CEntity::m_nAreaCode: VehicleCheat makes none indoors
        g_spawned = Spawned::INDOORS;
        return;
    }
    void* v = VehicleCheat(model);
    g_spawned = v ? Spawned::PUT : Spawned::FAILED;
    if (!v) return;
    for (int k = 0; k < 4; ++k) Field<uint8_t>(v, 0x574 + k) = g_spawnColour[k] < 128 ? g_spawnColour[k] : 0;
    CountCheat();
    LOGI("Vehicle %d put down from the cheats' list", model);
}

void CountCheat() {
    if (IncrementStat) IncrementStat(STAT_TIMES_CHEATED, 1.0f);
    if (g_cheated) *g_cheated = 1;
}

void SpawnVehicle(int model, const uint8_t colour[4]) {
    if (model < 400 || model >= 612) return;
    g_spawnAsked = model, g_spawned = Spawned::NONE;
    memcpy(g_spawnColour, colour, 4);
}

Spawned LastSpawn(int& model) {
    model = g_spawnModel;
    return g_spawned;
}

void Update() {
    UpdateMapTeleport();
    if (g_active && FindPlayerPed && FindPlayerPed(-1)) MendMayhem();
    if (int model = std::exchange(g_spawnAsked, -1); model >= 0) Spawn(model);
    int here = g_asked;
    g_asked = -1;
    // as a key typed in a cutscene, or after the host's ban came; the cheats' functions take the player as there
    if (here < 0 || !Blocked().empty() || !FindPlayerPed || !FindPlayerPed(-1)) return;
    // the rest of AddToCheatString once its search found the cheat: the line (off for a switch that was on), the warning
    // after the first one turned on, the times cheated, then its function or its switch
    bool was = g_active[here] != 0;
    Help(was ? "CHEAT8" : "CHEAT1");
    if (!was && g_warned && !*g_warned) {
        Help("YOUCHTD");
        *g_warned = 1;
    }
    if (IncrementStat) IncrementStat(STAT_TIMES_CHEATED, 1.0f);
    if (g_cheated) *g_cheated = 1;
    if (g_functions[here]) g_functions[here]();
    else g_active[here] ^= 1;
    LOGI("Cheat %d here (the PC's %d) from the menu, its switch %d", here, ThePcs(here), g_active[here]);
    Send(here);
}

void Install() {
    g_string = (char*)game::Addr("_ZN6CCheat13m_CheatStringE");
    g_active = (uint8_t*)game::Addr("_ZN6CCheat15m_aCheatsActiveE");
    g_functions = (void (**)())game::Addr("_ZN6CCheat17m_aCheatFunctionsE");
    g_hashes = (const uint32_t*)game::Addr("_ZN6CCheat16m_aCheatHashKeysE");
    g_cutscene = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    GetKey = game::Fn<uint32_t (*)(const char*)>("_ZN7CKeyGen6GetKeyEPKc");
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    VehicleCheat = game::Fn<void* (*)(int)>("_ZN6CCheat12VehicleCheatEi");
    RebuildPlayer = game::Fn<void (*)(void*, bool)>("_ZN8CClothes13RebuildPlayerEP10CPlayerPedb");
    SetHelpMessage = game::Fn<decltype(SetHelpMessage)>("_ZN4CHud14SetHelpMessageEPKcPsbbbj");
    IncrementStat = game::Fn<decltype(IncrementStat)>("_ZN6CStats13IncrementStatEtf");
    g_cheated = (uint8_t*)game::Addr("_ZN6CCheat19m_bHasPlayerCheatedE");
    g_warned = (uint8_t*)game::Address(game::Unexported::CHEAT_WARNED);
    if (!g_string || !g_active || !g_functions || !g_hashes || !GetKey || !FindPlayerPed || !GetPedRef) {
        LOGE("cheats: a part of the game is missing, cheat codes stay each game's own");
        return;
    }
    if (!game::Hook("_ZN6CCheat16AddToCheatStringEc", (void*)HookAdd, (void**)&o_add))
        LOGE("cheats: the typed keys are not seen, ours stay here and the host's ban does not hold");
    g_types = (Relations**)game::Addr("_ZN8CPedType13ms_apPedTypesE");
    g_peds = (uint8_t**)game::Addr("_ZN6CPools11ms_pPedPoolE");
    if (!g_types || !game::Hook("_ZN8CPedType11LoadPedDataEv", (void*)H_loadPedData, (void**)&o_loadPedData) ||
        !game::Hook("_ZN8CPedType4LoadEv", (void*)H_loadTypes, (void**)&o_loadTypes) ||
        !game::Hook("_ZN6CCheat11MayhemCheatEv", (void*)H_mayhem, (void**)&o_mayhem))
        LOGE("cheats: the ped types' relations are not known, the mayhem cheat stays in a save");
    net::Net().SetHandler(proto::G_CHEAT, Handle);
}

}  // namespace coop::cheats
