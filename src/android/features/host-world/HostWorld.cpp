#include "features/host-world/HostWorld.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "features/host-world/StoryTable.h"
#include "features/host-world/StoryThreads.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Overlay.h"
#include "shared/game/Radar.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/game/VarMap.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/chat/Chat.h"

namespace coop::hostworld {

std::function<void()> onAsk;
void (*onWritten)() = nullptr;
void (*hostGarages)(std::vector<std::string>) = nullptr;
bool (*hostSceneHere)() = nullptr;
bool (*waitsForPartners)() = nullptr;

namespace {

using game::kPcGlobalsEnd;
using game::kPhoneGlobalsEnd;
using game::kVarMap;
using game::kVarMapCount;
enum : uint8_t { VARS_ASK = 1, VARS_VALUES = 2 };  // G_HOST_VARS

// Every ask has the host's game make a fresh snapshot (S_WORLD_WANTED): asked at our start, at its load and save, and a
// while after its mission (its progress), never on a timer
constexpr uint64_t kAfterMissionMs = 20000;

uint8_t* g_space = nullptr;      // CTheScripts::ScriptSpace
int32_t* g_mainSize = nullptr;   // CTheScripts::MainScriptSize
int32_t* g_missionFlag = nullptr;  // CTheScripts::OnAMissionFlag: $ONMISSION's offset
std::map<uint16_t, int32_t> g_phoneHost;  // a phone host's values (G_HOST_VARS), by the PC's offsets
void* (*FindPlayerPed)(int) = nullptr;
std::vector<uint8_t> g_host;     // the host's variables' space from its save
bool g_fresh = false;            // a world came that is not on ours yet
std::map<uint16_t, int32_t> g_own;  // our values under the host's (offset in our space -> ours)
bool g_told = false;
bool g_asked = false;
uint64_t g_askAtMs = 0;  // asked again then, 0: not
uint32_t g_hostLoad = 0;

int32_t& At(uint32_t off) { return *(int32_t*)(g_space + off); }

// The second block of a PC save (CGenericGameStorage: blocks after "BLOCK", the scripts' second): u32 the size of the
// variables' space (main.scm's to its second segment), then that space as the scripts have it
std::string g_hostKey;  // the host's last mission's GXT key in its save (CStats::LastMissionPassedName)
std::set<std::string> g_hostThreads;  // the scripts its world runs, from its save (none of a phone host's)

// a PC save's 17th block is the stats', the key after their floats, ints and kills by ped type (CStats::Save: 0x148, 0x37C
// and 0x80 bytes): the PC's TitleInSave. Letters, digits and _ alone, as a GXT key.
std::string KeyInSave(const std::vector<uint8_t>& save) {
    static const char kTag[] = "BLOCK";
    size_t at = 0;
    for (int block = 0; block < 17; ++block) {
        auto it = std::search(save.begin() + (long)(block ? at + 5 : 0), save.end(), kTag, kTag + 5);
        if (it == save.end()) return "";
        at = (size_t)(it - save.begin());
    }
    size_t key = at + 5 + 0x148 + 0x37C + 0x80;
    if (key + 8 > save.size()) return "";
    std::string name((const char*)save.data() + key, strnlen((const char*)save.data() + key, 8));
    for (char c : name)
        if (!isalnum((unsigned char)c) && c != '_') return "";
    return name;
}

// The host's map as its story left it (#190, 09.12: a phone partner of a PC host got 4 stars out of Los Santos, outside
// the host's missions the host's rules never come, and saw no shop of the cities the host had been to): the cities it
// opened (STAT_CITY_UNLOCKED, which CGameLogic::SetPlayerWantedLevelForForbiddenTerritories reads; in the stats' block,
// after their floats, at (id - 120) * 4 of their ints) and the zones it explored (CTheZones::Save ends its block with
// ZonesVisited, 100 bools, and ZonesRevealed: a short-range blip shows on the map only in a visited zone,
// CRadar::HasThisBlipBeenRevealed of 2.11.311 as the PC's). Checked on PC saves: the bools and their count.
int g_hostCity = -1;               // -1: none known
std::vector<uint8_t> g_hostZones;  // 100 or none

// the n-th "BLOCK" of a save (0 its start), npos when it has fewer
size_t BlockTag(const std::vector<uint8_t>& save, int n) {
    static const char kTag[] = "BLOCK";
    size_t at = 0;
    for (int block = 0; block <= n; ++block) {
        auto it = std::search(save.begin() + (long)(block ? at + 5 : 0), save.end(), kTag, kTag + 5);
        if (it == save.end()) return std::string::npos;
        at = (size_t)(it - save.begin());
    }
    return at;
}

void TakeMap(const std::vector<uint8_t>& save) {
    g_hostCity = -1;
    g_hostZones.clear();
    size_t stats = BlockTag(save, 16), gangs = BlockTag(save, 11);  // CGenericGameStorage: ZONES is block 10, STATS 16
    if (stats != std::string::npos && stats + 5 + 0x148 + 0x37C <= save.size()) {
        int32_t city;
        memcpy(&city, save.data() + stats + 5 + 0x148 + (181 - 120) * 4, 4);
        if (city >= 0 && city <= 4) g_hostCity = city;
    }
    if (gangs != std::string::npos && gangs >= 5 + 104) {
        const uint8_t* zones = save.data() + gangs - 104;
        if (std::all_of(zones, zones + 100, [](uint8_t b) { return b <= 1; })) g_hostZones.assign(zones, zones + 100);
    }
}

// Under the host's values: its cities and its explored zones are ours for the session. Kept places (game::overlay) go into
// our own saves as ours and come back at the session's end; a zone of the host's we enter meanwhile is unexplored for us
// again then (the place is the host's while it lasts).
void PutHostMap() {
    static auto* ints = (uint8_t*)game::Addr("_ZN6CStats12StatTypesIntE");
    static auto* visited = (uint8_t*)game::Addr("_ZN9CTheZones12ZonesVisitedE");
    int ours = -1;
    if (g_hostCity >= 0 && ints) game::Cmd(0x0652).I(181).Out(&ours).Run();  // GET_INT_STAT STAT_CITY_UNLOCKED
    if (ours >= 0 && g_hostCity > ours) {
        game::overlay::Keep(ints + (181 - 120) * 4, 4);
        game::Cmd(0x0629).I(181).I(g_hostCity).Run();  // SET_INT_STAT
        LOGI("The host's world: city level %d (ours %d)", g_hostCity, ours);
    }
    int shown = 0;
    if (visited && g_hostZones.size() == 100)
        for (int i = 0; i < 100; ++i)
            if (g_hostZones[i] && !visited[i]) game::overlay::Keep(visited + i, 1), visited[i] = 1, ++shown;
    if (shown) LOGI("The host's world: %d zones it explored shown on our map", shown);
}

// The save's fourth block, CGarages::Save of the PC: their count, 3 + 12 + 16 + 4 bytes, 20 houses of 4 cars of 0x40, then
// a record of 0x50 for each with its name at 0x44 (the PC's save::DropGarages reads it so)
std::vector<std::string> GaragesIn(const std::vector<uint8_t>& save) {
    constexpr size_t kBefore = 4 + 3 + 12 + 16 + 4 + 20 * 4 * 0x40, kRecord = 0x50, kName = 0x44;
    std::vector<std::string> names;
    size_t at = BlockTag(save, 3);
    if (at == std::string::npos || at + 5 + kBefore > save.size()) return names;
    int32_t n;
    memcpy(&n, save.data() + at + 5, 4);
    size_t from = at + 5 + kBefore;
    if (n <= 0 || n > 255 || from + n * kRecord > save.size()) return names;
    for (int32_t i = 0; i < n; ++i) {
        const char* name = (const char*)save.data() + from + i * kRecord + kName;
        names.emplace_back(name, strnlen(name, 8));
    }
    return names;
}

bool TakeWorld(const std::vector<uint8_t>& save) {
    static const char kTag[] = "BLOCK";
    size_t at = std::string::npos, from = 5;
    if (save.size() < 16 || memcmp(save.data(), kTag, 5) != 0) return false;
    if (hostGarages) hostGarages(GaragesIn(save));
    for (size_t i = from; i + 5 <= save.size(); ++i)
        if (memcmp(save.data() + i, kTag, 5) == 0) {
            at = i + 5;
            break;
        }
    if (at == std::string::npos || at + 4 > save.size()) return false;
    uint32_t size;
    memcpy(&size, save.data() + at, 4);
    // another main.scm than the game's (a mod's story): its variables are not where the map says
    if (size != kPcGlobalsEnd || at + 4 + size > save.size()) {
        LOGW("The host's world: its scripts' space is %u bytes, not the game's %u: its story stays its own", size, kPcGlobalsEnd);
        return false;
    }
    g_host.assign(save.begin() + at + 4, save.begin() + at + 4 + size);
    g_hostThreads = story::NamesIn(save, at);
    if (std::string key = KeyInSave(save); !key.empty()) g_hostKey = key;
    TakeMap(save);
    return true;
}

void Restore() {
    for (auto& [off, v] : g_own) At(off) = v;
    g_own.clear();
}

bool HoldOwnStory(void* script);

void Apply() {
    if (!g_space || (g_host.size() != kPcGlobalsEnd && g_phoneHost.empty()) || !g_mainSize || (uint32_t)*g_mainSize < kPhoneGlobalsEnd)
        return;
    int32_t ours;  // our script's variables' space: the jump over it at its start (main.scm's first command)
    memcpy(&ours, g_space + 3, 4);
    if ((uint32_t)ours != kPhoneGlobalsEnd) {
        static bool said = false;
        if (!said) LOGW("Our script's space is %d bytes, not mainv1.scm's %u: the host's story is not taken on", ours, kPhoneGlobalsEnd);
        said = true;
        return;
    }
    int changed = 0;
    for (size_t i = 0; i < kVarMapCount; ++i) {
        uint32_t pc = kVarMap[i][0], ph = kVarMap[i][1];
        if (g_missionFlag && (int32_t)ph == *g_missionFlag) continue;  // our side job's, or none
        int32_t v;
        if (g_host.empty()) {
            auto it = g_phoneHost.find((uint16_t)pc);
            if (it == g_phoneHost.end()) continue;
            v = it->second;
        } else {
            memcpy(&v, g_host.data() + pc, 4);
        }
        if (!g_own.count((uint16_t)ph)) g_own[(uint16_t)ph] = At(ph);
        if (At(ph) != v) At(ph) = v, ++changed;
    }
    int held = 0;
    static void* const* active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    for (void* s = active ? *active : nullptr; s; s = *(void**)s) held += HoldOwnStory(s);
    LOGI("The host's world: %d of %zu story variables taken on, %d threads of our own story stand still", changed,
         kVarMapCount, held);
    if (!g_host.empty()) PutHostMap();
    if (onWritten) onWritten();
    if (!g_told) {
        g_told = true;
        chat::Add(TR("Теперь у вас сюжет хоста. Если сохранитесь во время игры с ним, в сохранении будет его мир.",
                     "You now have the host's story. If you save while playing together, the save will hold the host's world."),
                  0xFFC8C8C8);
    }
}

// CTheScripts::Save (the scripts' block of any save, the pause's too): our own values in it but in a co-op save, which
// gets the host's values and the story's threads of its world
void (*o_save)() = nullptr;
void HookSave() {
    if (g_own.empty()) return o_save();
    if (CoopSave()) {
        story::ForSave hosts(g_hostThreads);
        return o_save();
    }
    std::map<uint16_t, int32_t> host;
    for (auto& [off, v] : g_own) host[off] = At(off), At(off) = v;
    o_save();
    for (auto& [off, v] : host) At(off) = v;
}

// CTheScripts::Load: a save of ours loaded during the session; its values are our own now, the host's go on them again
void (*o_load)() = nullptr;
bool g_loaded = false;  // a save came in, its world is not looked at yet
void HookLoad() {
    o_load();
    g_loaded = true;
    g_own.clear();
    if (onWritten) onWritten();
    if (!g_host.empty() || !g_phoneHost.empty()) g_fresh = true;
}

// ---- our weapons at the host's save (the PC's rule 11c, Progress.cpp: KeepWeaponsOfSave, BackToWeaponsOfSave). What we
// carried when the host saved is given back when the host loads that same save again: died after the save, we had
// nothing when the host loaded it, the host having its guns back. Only the weapons go back. A save is known by its mark
// (the checksum of the host's save file, in G_HOST_SAVED and G_HOST_LOADED); the load may come days later, so it is
// kept on our disk (coop/saved_guns.bin: "SGU2", the host's load, the save's mark, 13 slots of type and ammo).
constexpr uint32_t kGunsMagic = 0x32554753;  // "SGU2"
constexpr int kGunSlots = 13, kWeapons = 0x730, kWeaponSize = 0x20, kWeaponTotal = 0x0C;  // CPed::m_aWeapons
uint32_t g_hostSave = 0, g_loadChecked = 0;
struct Gun {
    int type, ammo;
};
std::vector<Gun> g_givingBack;  // waiting for their models

std::wstring GunsPath() { return Utf8ToWide(Cfg().dir + "/saved_guns.bin"); }

void KeepWeapons() {
    void* me = FindPlayerPed(-1);
    if (!me || game::Field<float>(me, 0x6AC) <= 0.0f) return;  // CPed::m_fHealth: dead, we carry nothing we had
    std::vector<uint8_t> b(12 + kGunSlots * 5);
    uint32_t head[3] = {kGunsMagic, g_hostLoad, g_hostSave};
    memcpy(b.data(), head, 12);
    for (int i = 0; i < kGunSlots; ++i) {
        int type = game::Field<int32_t>(me, kWeapons + i * kWeaponSize);
        int ammo = game::Field<int32_t>(me, kWeapons + i * kWeaponSize + kWeaponTotal);
        if (missionWeaponUnder) missionWeaponUnder(type, ammo);  // a gun the host's mission gave is not our own
        b[12 + i * 5] = (uint8_t)std::clamp(type, 0, 255);
        memcpy(&b[13 + i * 5], &ammo, 4);
    }
    WriteFileBytes(GunsPath(), b.data(), b.size());
}

void BackToWeapons() {
    std::vector<uint8_t> b;
    uint32_t head[3] = {};
    bool read = ReadFileBytes(GunsPath(), b) && b.size() == 12 + kGunSlots * 5;
    if (read) memcpy(head, b.data(), 12);
    // none kept in this game, or kept at another save than the one the host loaded (it saved alone since, another host's
    // game, a save with no mark): what we carry stays, and is what that save's next load brings back
    if (!read || head[0] != kGunsMagic || !g_hostSave || head[2] != g_hostSave) {
        if (read && head[0] == kGunsMagic && head[2] != g_hostSave)
            LOGI("The host's load is of another save (%08X, ours of %08X): our weapons stay", g_hostSave, head[2]);
        return KeepWeapons();
    }
    if (head[1] == g_hostLoad) return;  // that load seen already
    head[1] = g_hostLoad;
    memcpy(b.data(), head, 12);
    WriteFileBytes(GunsPath(), b.data(), b.size());
    g_givingBack.clear();
    for (int i = 0; i < kGunSlots; ++i) {
        int type = b[12 + i * 5], ammo = 0;
        memcpy(&ammo, &b[13 + i * 5], 4);
        if (type > 0 && type <= 46) g_givingBack.push_back({type, std::max(ammo, 1)});
    }
    if (g_givingBack.empty()) g_givingBack.push_back({0, 0});  // nothing then: all taken
    LOGI("The host loaded the save of our kept weapons: %d of them back", (int)g_givingBack.size());
}

// all at once when every model is in memory: no frame with no weapons
void GiveWeaponsBack(void* me) {
    std::vector<int> models;
    bool ready = true;
    for (const Gun& g : g_givingBack) {
        int model = -1;
        if (g.type > 0) game::Cmd(0x0781).I(g.type).Out(&model).Run();  // GET_WEAPONTYPE_MODEL
        if (model > 0 && !game::ModelReady(model)) ready = false;
    }
    if (!ready) return;
    static auto getPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    int h = getPedRef ? getPedRef(me) : -1;
    if (h < 0) return;
    game::Cmd(0x048F).I(h).Run();  // REMOVE_ALL_CHAR_WEAPONS
    for (const Gun& g : g_givingBack)
        if (g.type > 0) game::Cmd(0x01B2).I(h).I(g.type).I(std::clamp(g.ammo, 1, 99999)).Run();  // GIVE_WEAPON_TO_CHAR
    game::Cmd(0x01B9).I(h).I(0).Run();  // fists in hand
    g_givingBack.clear();
    chat::Add(TR("Хост загрузил игру. У вас снова то оружие, которое было при этом сохранении.",
                 "The host has loaded a save. You have the weapons you had when it was made."), 0xFFC8C8C8);
}

void HandleHostLoaded(uint8_t from, Reader& r) {
    uint32_t load = r.U32(), save = r.Remaining() >= 4 ? r.U32() : 0;
    if (!r.Ok() || from != net::Net().HostId()) return;
    g_hostSave = save;  // the mark of the save its game comes from (0: none known)
    if (load == g_hostLoad) return;
    g_hostLoad = load;
    g_asked = false;  // its world is another one: asked for at once
}

void HandleHostSaved(uint8_t from, Reader& r) {
    uint32_t save = r.Remaining() >= 4 ? r.U32() : 0;
    if (from != net::Net().HostId() || net::Net().IsHost()) return;
    g_asked = false;
    if (g_own.empty()) return;  // not in its world: nothing of ours is of its save
    g_hostSave = save;  // the host plays on from it
    KeepWeapons();
}

// a phone host's story (the PC's features/host-vars takes the same): the whole message checked before it is kept
void HandleHostVars(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    auto& session = net::Net();
    if (r.Ok() && op == VARS_ASK && session.IsHost() && from != session.MyId()) {  // we are the phone host: ours go out
        if (onAsk) onAsk();
        return;
    }
    if (!r.Ok() || op != VARS_VALUES || from != session.HostId() || session.IsHost() || !session.PhoneHost()) return;
    uint16_t n = r.U16();
    if (!r.Ok() || n > kPcGlobalsEnd / 4) return;
    std::map<uint16_t, int32_t> values;
    for (uint16_t i = 0; i < n; ++i) {
        uint16_t off = r.U16();
        int32_t v = r.I32();
        if (!r.Ok() || off < 8 || off % 4 || off + 4 > kPcGlobalsEnd) return;
        values[off] = v;
    }
    g_phoneHost = std::move(values);
    g_host.clear();  // a PC save's block is no world of this host
    g_hostThreads.clear();
    g_hostCity = -1;
    g_hostZones.clear();
    g_fresh = true;
    LOGI("The phone host's story came (%u values)", n);
}

bool OnOwnMission() { return g_missionFlag && *g_missionFlag > 0 && (uint32_t)*g_missionFlag < kPhoneGlobalsEnd && At(*g_missionFlag) != 0; }

// A new game's intro on a partner is skipped (the user's choice of 23.11). MAIN launches it once
// (LOAD_AND_LAUNCH_MISSION_INTERNAL 2, then $40 = 1) and goes on without waiting for it; while it runs the host's world
// waits (a mission of ours) and the host's cutscenes do not play here. Once the host's world came, the intro is failed as
// the game fails a mission (FAIL_CURRENT_MISSION: the mission's next CRunningScript::Process takes it back past its main
// GOSUB) and its own end runs: the story's threads of our own world (INT, which starts INTRO1 and INTRO2; INTROST, A_TERM,
// MOB_LA1, MOB_RAN), the first start point, $23 = 1 (the HELP thread waits for it), $ONMISSION down and
// MISSION_HAS_FINISHED (the mission's cleanup). Terminated instead (23.11), it left none of them, and our own world after
// the session had no story to go on with (24.11). During the session these threads run on the host's values of the story
// and their mission starts are the host's (HostMission's CanPlayerStartMission). The intro ends in our own world (our own
// values put back first): what its end writes into the story's variables is ours, kept for the session's end.
// Here its cutscene is cleared, the screen faded in, the control and the camera given back, and our player by the host.
void* IntroScript() {  // its thread: the mission (m_bIsMission 0x12C) named "intro" (0x10)
    static void* const* active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    for (void* s = active ? *active : nullptr; s; s = *(void**)s)
        if (*((uint8_t*)s + 0x12C) && !strncmp((const char*)s + 0x10, "intro", 8)) return s;
    return nullptr;
}
// after a mission of ours ended here: the screen, the control and the camera back, our player by the host
bool BackByHost() {
    game::Cmd(0x02A3).I(0).Run();       // SWITCH_WIDESCREEN off
    game::Cmd(0x01B4).I(0).I(1).Run();  // SET_PLAYER_CONTROL on
    game::Cmd(0x02EB).Run();            // RESTORE_CAMERA_JUMPCUT
    game::Cmd(0x00BE).Run();            // CLEAR_PRINTS
    game::Cmd(0x03E6).Run();            // CLEAR_HELP
    game::Cmd(0x016A).I(500).I(1).Run();  // DO_FADE in
    float x = 0, y = 0, z = 0;
    int8_t area = 0;
    int mode = 0;
    if (!players::StateOf(net::Net().HostId(), x, y, z, area, mode)) return false;
    game::Cmd(0x03CB).F(x).F(y).F(z).Run();  // LOAD_SCENE: its ground first
    // its state is the ped's centre, a metre over its feet; a host in a vehicle has it round him (1.5 m off put ours on
    // the roof of the host's car, 24.11)
    players::MoveTo(x + (mode == 0 ? 1.5f : 3.5f), y, z - 1.0f, area);
    return true;
}
void EndIntro(void* intro) {
    static auto* csLoad = (const int32_t*)game::Addr("_ZN12CCutsceneMgr21ms_cutsceneLoadStatusE");
    static void* failedOf = nullptr;
    static uint64_t failedMs = 0;
    static bool terminated = false;
    uint64_t now = NowMs();
    if (intro == failedOf && now - failedMs < 60000) {  // its end was asked for: it runs on its next frame
        if (now - failedMs > 5000 && !terminated) {  // and did not come (not seen): terminated, without its threads
            terminated = true;
            static auto cleanup = game::Fn<void (*)(void*)>("_ZN15CMissionCleanup7ProcessEv");
            static void* missionCleanUp = (void*)game::Addr("_ZN11CTheScripts14MissionCleanUpE");
            static auto* running = (bool*)game::Addr("_ZN11CTheScripts29bAlreadyRunningAMissionScriptE");
            game::Cmd(0x0459).S("intro").Run();  // TERMINATE_ALL_SCRIPTS_WITH_THIS_NAME
            if (cleanup && missionCleanUp) cleanup(missionCleanUp);
            if (running) *running = false;
            if (g_missionFlag && *g_missionFlag > 0 && (uint32_t)*g_missionFlag < kPhoneGlobalsEnd) At(*g_missionFlag) = 0;
            LOGW("A new game's intro on a partner: its own end did not run in 5 s, terminated");
        }
        return;
    }
    failedOf = intro, failedMs = now, terminated = false;
    Restore();  // it ends in our own world: what its end writes is ours, the host's values go on again after it (g_fresh)
    if (onWritten) onWritten();
    if (csLoad && *csLoad) game::Cmd(0x02EA).Run();  // CLEAR_CUTSCENE
    game::Cmd(0x045C).Run();                          // FAIL_CURRENT_MISSION
    *(uint32_t*)((uint8_t*)intro + 0x11C) = 0;        // m_WakeTime: its end now, not after the WAIT it is in
    bool byHost = BackByHost();
    LOGI("A new game's intro on a partner: its end asked for, the host's world comes in%s", byHost ? ", our player by the host" : "");
}

// A story mission of our own world on a partner (not a side activity: StorySender's list and what a side thread
// launches, as the PC's SideThread(g_launcher): CPRACE and DSKOOL of TRACE, DESERT5 of PSCH; nor TPLAYER's two-player
// ones): a save of ours made as it started (the mobile's mission replay save) launches it at once when loaded, past
// CanPlayerStartMission, and the host's cutscenes and moves waited for "a mission of its own" (24.11, INTRO1 from such
// a save). It ends as the intro once did: its thread stopped (failed, it would offer the mobile's retry), the mission's
// cleanup, the flags down, our player by the host. Its trigger starts it again in our own world after the session.
void* OwnStoryMission() {
    static const char* const kSide[] = {"none",    "dual",    "shtr",    "grav",   "otb",    "pool2",  "lowr",    "zero5",
                                        "shrange", "gymls",   "gymsf",   "gymlv",  "truck",  "quarry", "boat",    "bskool",
                                        "taxiodd", "ambulan", "firetru", "copcar", "burgjb", "freight", "pimp",   "blood",
                                        "kicksta", "tria",    "bcour",   "mtbiker", "stunt", "noname", "buypro1", "intro",
                                        "cprace",  "dskool",  "desert5", "ram_2p",  "bike_2p", "cars_2p", "heli_2p", "peds_2p",
                                        "run_ls",  "run_lv",  "run_sf",  "run_de",  "run_co",  "r_mily",  "r_suzi",  "r_barb",
                                        "r_kylie", "r_coch",  "r_mich"};
    static void* const* active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    for (void* s = active ? *active : nullptr; s; s = *(void**)s) {
        if (!*((uint8_t*)s + 0x12C)) continue;  // m_bIsMission
        bool side = false;
        for (const char* n : kSide) side = side || !strncmp((const char*)s + 0x10, n, 8);
        if (!side) return s;
    }
    return nullptr;
}
void EndOwnMission(void* mission) {
    static auto* csLoad = (const int32_t*)game::Addr("_ZN12CCutsceneMgr21ms_cutsceneLoadStatusE");
    static auto cleanup = game::Fn<void (*)(void*)>("_ZN15CMissionCleanup7ProcessEv");
    static void* missionCleanUp = (void*)game::Addr("_ZN11CTheScripts14MissionCleanUpE");
    static auto* running = (bool*)game::Addr("_ZN11CTheScripts29bAlreadyRunningAMissionScriptE");
    std::string name((const char*)mission + 0x10, strnlen((const char*)mission + 0x10, 8));
    if (csLoad && *csLoad) game::Cmd(0x02EA).Run();   // CLEAR_CUTSCENE
    game::Cmd(0x0459).S(name.c_str()).Run();           // TERMINATE_ALL_SCRIPTS_WITH_THIS_NAME
    if (cleanup && missionCleanUp) cleanup(missionCleanUp);
    if (running) *running = false;
    if (g_missionFlag && *g_missionFlag > 0 && (uint32_t)*g_missionFlag < kPhoneGlobalsEnd) At(*g_missionFlag) = 0;
    bool byHost = BackByHost();
    LOGI("A story mission of our own world on a partner (%s): ended, the host's story goes on%s", name.c_str(),
         byHost ? ", our player by the host" : "");
}

// Our own world's story threads stand still while the host's values are on (24.11). They read the story's values and,
// on the host's (further on), did their steps once and ended: INT, which starts INTRO1, ended on the host's $447 = 2,
// FLOW added its start points and threads and ended, OPENUP opens the cities and ends; after the session our own world
// had none of them and its story stopped where it was. Standing still they keep their place for our own story, and a
// save of ours made meanwhile has them as they were. They are the threads that start the story's missions (their starts
// are the host's anyway: HostMission), FLOW, INTROST, HELP, OPENUP, KEYCARD and the mobile's hints of the story
// (MOB_*), found by the story's values they read and their ends (mainv1.scm). Missions, side activities and the world's
// systems (the airports, the entrances, the properties, the collectibles, the gyms) run.
const char* const kOwnStory[] = {
    "int", "sweet", "crash", "ryder", "smoke", "strap", "cesar", "la1fin", "bcrash", "cat", "tru", "bcesar", "garage",
    "scrash", "wuzi", "synd", "steal", "zero", "desert", "casino", "vcrash", "doc", "heist", "mansion", "grove", "riot",
    "flow", "introst", "help", "openup", "keycard",
    "mob_la1", "mob_la2", "mob_cat", "mob_sf", "mob_veg", "mob_ran", "mob_gf",
};
bool HoldOwnStory(void* script) {
    if (g_own.empty() || *((uint8_t*)script + 0x12C)) return false;  // the host's values off, or a mission (m_bIsMission)
    const char* name = (const char*)script + 0x10;
    for (const char* n : kOwnStory)
        if (!strncmp(name, n, 8)) return true;
    return false;
}

// A story's start point we stand in, in a game of our own or as the host, and no mission begins (video 08.12: a partner
// who had left the host stood in the start point of the host's next mission and nothing happened; a phone host's on 12.12:
// a co-op save's start points had no script behind them till StoryThreads). Said once a point, for the log: the point's
// kind, our story's threads that live, $ONMISSION and the game's own conditions of CPlayerPed::CanPlayerStartMission (REA
// 0x5B68E8: CGameLogic::GameState 0, no split-screen game, the ped in control or its state 50, no task in the primary
// slots 0 and 2, the default one none or 0x2C5, no attack task, alive, no event 32).
void NoteStillAtStartPoint() {
    static uint64_t checkMs = 0, inSince = 0;
    static int saidAt = -1;
    uint64_t now = NowMs();
    if (now - checkMs < 1000 || !g_space || !g_missionFlag) return;
    checkMs = now;
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    auto* m = me ? game::Field<uint8_t*>(me, 0x18) : nullptr;
    if (!m) return;
    const game::CVector& p = *(game::CVector*)(m + 0x30);
    int at = -1;
    for (int i = 0; i < game::radar::kTraces && at < 0; ++i) {
        const uint8_t* t = game::radar::At(i);
        if (!game::radar::InUse(t) || game::radar::Type(t) != game::radar::TYPE_CONTACT) continue;
        const auto& q = game::Field<game::CVector>(t, game::radar::POS);
        if (std::hypot(q.x - p.x, q.y - p.y) < 2.0f && std::fabs(q.z - p.z) < 3.0f) at = i;
    }
    if (at < 0 || OnOwnMission() || (waitsForPartners && waitsForPartners())) {
        inSince = 0;
        if (at < 0) saidAt = -1;
        return;
    }
    if (!inSince) inSince = now;
    if (now - inSince < 3000 || at == saidAt) return;
    saidAt = at;
    const uint8_t* t = game::radar::At(at);
    bool coop = game::radar::IsCoopContact(t);
    std::string threads;
    static void* const* active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    for (void* s = active ? *active : nullptr; s; s = *(void**)s)
        for (const char* n : kOwnStory)
            if (!strncmp((const char*)s + 0x10, n, 8)) threads += std::string(threads.empty() ? "" : " ") + n;
    static auto canStart = game::Fn<bool (*)(void*)>("_ZN10CPlayerPed21CanPlayerStartMissionEv");
    static auto coopGame = game::Fn<bool (*)()>("_ZN10CGameLogic17IsCoopGameGoingOnEv");
    static auto* state = (const uint8_t*)game::Addr("_ZN10CGameLogic9GameStateE");
    auto* intel = game::Field<uint8_t*>(me, 0x538);
    auto type = [](void* task) { return task ? ((int (*)(void*))(*(void***)task)[5])(task) : 0; };
    LOGI("Standing in a start point (%s) at %.0f,%.0f, no mission: $ONMISSION %d, may start %d (game state %d, split screen %d, "
         "ped state %d, tasks %d %d %d, attack %d), our story's threads: %s",
         coop ? "the host's, kept by a co-op save" : "ours", p.x, p.y, At((uint32_t)*g_missionFlag), canStart ? (int)canStart(me) : -1,
         state ? *state : -1, coopGame ? (int)coopGame() : -1, game::Field<int32_t>(me, 0x54C),
         intel ? type(game::Field<void*>(intel, 0x08)) : -1, intel ? type(game::Field<void*>(intel, 0x18)) : -1,
         intel ? type(game::Field<void*>(intel, 0x20)) : -1, intel ? type(game::Field<void*>(intel, 0x30)) : -1,
         threads.empty() ? "none" : threads.c_str());
    // such a point stays only while no point of our story stands there (mission-blips' TidyCoopContacts): no script of
    // ours starts anything by it, and the player should know why
    if (coop)
        chat::Add(TR("Это точка миссии хоста из совместного сохранения. Без хоста она не работает.",
                     "This is the host's mission marker from a co-op save. It does not work without the host."),
                  0xFFC8C8C8);
}

}  // namespace

void Install() {
    game::holdThread = HoldOwnStory;
    g_space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    g_mainSize = (int32_t*)game::Addr("_ZN11CTheScripts14MainScriptSizeE");
    g_missionFlag = (int32_t*)game::Addr("_ZN11CTheScripts14OnAMissionFlagE");
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    if (!g_space || !g_mainSize || !FindPlayerPed) return;
    game::Hook("_ZN11CTheScripts4SaveEv", (void*)HookSave, (void**)&o_save);
    game::Hook("_ZN11CTheScripts4LoadEv", (void*)HookLoad, (void**)&o_load);
    auto& session = net::Net();
    session.onWorld = [](const std::vector<uint8_t>& save, const std::string& label) {
        if (TakeWorld(save)) {
            g_fresh = true;
            LOGI("The host's world came (%zu bytes, %s)", save.size(), label.c_str());
        }
    };
    session.SetHandler(proto::G_HOST_LOADED, HandleHostLoaded);
    session.SetHandler(proto::G_HOST_SAVED, HandleHostSaved);
    session.SetHandler(proto::G_HOST_VARS, HandleHostVars);
}

void Update() {
    auto& session = net::Net();
    // a save loaded: a co-op one's start points and threads become our story's, before a host's values go on it
    if (g_space && g_loaded && g_own.empty() && FindPlayerPed(-1)) {
        g_loaded = false;
        story::TakeOver();
    }
    if (!session.Online() || session.IsHost()) NoteStillAtStartPoint();
    if (!g_space || !session.Online() || session.IsHost() || !FindPlayerPed(-1)) return;
    if (!g_asked || (g_askAtMs && NowMs() >= g_askAtMs)) {
        g_asked = true, g_askAtMs = 0;
        if (session.PhoneHost()) {  // its world is no PC save: its game sends its story itself
            Writer w(proto::G_HOST_VARS);
            w.U8(VARS_ASK);
            session.Send(proto::CH_RELIABLE, w);
        } else {
            session.RequestWorld();
        }
    }
    // the intro may start after the host's world was put in (it came on the new game's first frames): ended whenever it
    // runs once a world came, and that world put in again over what the intro set meanwhile
    static uint64_t introTriedMs = 0;
    bool hostScene = hostSceneHere && hostSceneHere();
    bool mayEnd = (!g_host.empty() || !g_phoneHost.empty()) && OnOwnMission() && !hostScene && NowMs() - introTriedMs > 1000;
    void* intro = mayEnd ? IntroScript() : nullptr;
    void* own = mayEnd && !intro ? OwnStoryMission() : nullptr;
    if (intro || own) {
        introTriedMs = NowMs();
        if (intro) EndIntro(intro);
        else EndOwnMission(own);
        g_fresh = true;
    }
    if (g_fresh && !OnOwnMission()) {
        g_fresh = false;
        Apply();
    }
    // the host's load seen once our world is its: on foot, alive, not in its mission (the PC's conditions)
    void* me = FindPlayerPed(-1);
    bool onFoot = !(game::Field<uint8_t>(me, 0x585) & 1), alive = game::Field<float>(me, 0x6AC) > 0.0f;  // bInVehicle, m_fHealth
    bool mission = hostMissionRuns && hostMissionRuns();
    if (!g_givingBack.empty() && onFoot && alive) GiveWeaponsBack(me);
    else if (!g_own.empty() && g_hostLoad && g_hostLoad != g_loadChecked && onFoot && alive && !mission && !session.PhoneHost()) {
        g_loadChecked = g_hostLoad;
        BackToWeapons();
    }
}

void AskSoon() { g_askAtMs = NowMs() + kAfterMissionMs; }

bool CoopSave() {
    auto& s = net::Net();
    return s.Online() && !s.IsHost() && !g_own.empty();
}

const char* HostKey() { return g_hostKey.c_str(); }

void (*missionWeaponUnder)(int& type, int& ammo) = nullptr;
bool (*hostMissionRuns)() = nullptr;

void KeepOwn(uint16_t offset, int32_t value) {
    auto it = g_own.find(offset);
    if (it == g_own.end()) return;  // the host's value is not on it: the one there is ours already
    it->second = value;
    LOGI("The host's world: our own value at %u is %d now, kept for after the session", offset, value);
}

void Clear() {
    if (!g_own.empty()) LOGI("The host's world: our own story's values back");
    Restore();
    if (onWritten) onWritten();
    g_host.clear();
    g_hostThreads.clear();
    g_phoneHost.clear();
    g_fresh = g_told = g_asked = false;
    g_askAtMs = 0;
    g_hostLoad = 0;
    g_hostSave = g_loadChecked = 0;
    g_givingBack.clear();
    g_hostKey.clear();
    g_hostCity = -1;
    g_hostZones.clear();
}

}  // namespace coop::hostworld
