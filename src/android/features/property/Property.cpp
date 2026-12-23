#include "features/property/Property.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <strings.h>
#include <string>
#include <utility>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/game/Overlay.h"
#include "shared/game/Radar.h"
#include "shared/game/Script.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/chat/Chat.h"

namespace coop::property {

void (*keepOwn)(uint16_t offset, int32_t value) = nullptr;
void (*keepTaken)(int handle, uint32_t ms) = nullptr;

namespace {

using game::Cmd;
using game::Field;

constexpr int kProperties = 32;
// mainv1.scm's globals in bytes, paired with the PC's $2912, $6740, $6484, $6096/$6224/$6352 and $6940 by
// tools/scm_map.py (E:/GTA COOP Tests/android/scm/varmap.txt): the bought flags, the for-sale pickups, the blips, the
// places, the index BUYPRO1 takes. BUYPRO1 is mission 134 in both scripts, its buying threads have the PC's names.
constexpr int kBought = 2908, kPickups = 12284, kBlips = 12028, kX = 11640, kY = 11768, kZ = 11896, kIndex = 12484;
constexpr int kBuyPro1 = 134;
// The three story purchases have no bought flag: BUY_PRO sets 2908's for the houses (3..31) alone, as it launches
// BUYPRO1, and BUY1-3 end themselves (mainv1.scm 0x15C7E, 0x15B6A). BUYPRO1 sets Zero's shop's own flag, the PC's $6480
// (0x2F9179; MAIN's FLOW reads it). Their for-sale blips, the PC's $264, $2108 and $220: MAIN makes them for a new game
// (ADD_SPRITE_BLIP_FOR_CONTACT_POINT, sprite 31, 0xF606, 0xF616, 0xF626), BUYPRO1 takes them off for its buyer, and FLOW
// makes Wang Cars' and Zero's again with a contact's sprite (13, 47) later in the story.
constexpr int kForSaleBlip[3] = {260, 2104, 216};
constexpr int kZeroBought = 12024;
constexpr uint8_t kForSaleSprite = 31;
// the garages BUYPRO1 activates (the PC's list: the map is the same)
const char* const kGarage[kProperties] = {nullptr, nullptr, nullptr, "BEACSV", "VESVGRG", "CN2GAR1", "BLOB69", "BLOB7",
                                          "BURBDOO", "BLOB6", "CARLAS1", "SAV1SFE", "CESAFE1", "SAV1SFW", "SVGSFS1",
                                          nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                          nullptr, "BURBDO2"};

uint8_t* Space() {
    static auto* space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    return space;
}
int32_t& Global(int offset) { return *(int32_t*)(Space() + offset); }
float GlobalF(int offset) { return *(const float*)(Space() + offset); }

// a running script of that name (CRunningScript::m_szName 0x10)
void* FindScript(const char* name) {
    static auto* active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    for (void* s = active ? *active : nullptr; s; s = Field<void*>(s, 0x00))
        if (!strncmp((const char*)s + 0x10, name, 8)) return s;
    return nullptr;
}

// $ONMISSION (CTheScripts::OnAMissionFlag: its place in the scripts' space, 1 on a mission)
bool OnMission() {
    static auto* place = (const int32_t*)game::Addr("_ZN11CTheScripts14OnAMissionFlagE");
    return place && Space() && *place > 0 && *place < 339000 && Global(*place) == 1;
}

std::vector<std::pair<uint8_t, int>> g_pending;  // (player, property) bought by the others, to apply here
bool g_buying = false;                            // a BUYPRO1 runs
bool g_ours = false;                              // ... launched here for a partner's story purchase
std::set<int> g_hostStory;                        // partner: the story purchases the host made this session
int g_ownBuy = -1;                                // partner: the property our own BUYPRO1 buys now

// as BUYPRO1 applies a house, without its camera: the bought flag, no for-sale pickup, the save house blip, the door, the
// garage, the progress
void ApplyQuietly(int k) {
    Global(kBought + 4 * k) = 1;
    if (int pickup = Global(kPickups + 4 * k)) Cmd(0x0215).I(pickup).Run();  // REMOVE_PICKUP: the for-sale one
    int32_t& blip = Global(kBlips + 4 * k);
    float x = GlobalF(kX + 4 * k), y = GlobalF(kY + 4 * k), z = GlobalF(kZ + 4 * k);
    if (blip) Cmd(0x0164).I(blip).Run();                // REMOVE_BLIP
    Cmd(0x0570).F(x).F(y).F(z).I(35).Out(&blip).Run();  // ADD_SHORT_RANGE_SPRITE_BLIP_FOR_CONTACT_POINT: a save house
    Cmd(0x018B).I(blip).I(2).Run();                     // CHANGE_BLIP_DISPLAY: the radar only
    Cmd(0x09B4).F(x).F(y).F(k == 31 ? 5.0f : 10.0f).I(16384).I(1).Run();  // SET_CLOSEST_ENTRY_EXIT_FLAG: the door opens
    if (kGarage[k]) Cmd(0x0299).S(kGarage[k]).Run();                      // ACTIVATE_GARAGE
    Cmd(0x030C).I(1).Run();                                               // PLAYER_MADE_PROGRESS
}

// a story purchase, as its BUYn thread makes it; false while the host is busy (a mission, a car, indoors, a cutscene)
bool LaunchStoryPurchase(int k, bool& launched) {
    static auto findPlayer = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    static auto* cutscene = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    void* me = findPlayer ? findPlayer(-1) : nullptr;
    bool inCar = me && (Field<uint8_t>(me, 0x585) & 1) && Field<void*>(me, 0x708);  // bInVehicle, m_pVehicle
    if (!me || OnMission() || inCar || Field<int8_t>(me, 0x4B) != 0 || (cutscene && *cutscene)) return false;
    char thread[8];
    snprintf(thread, sizeof thread, "buy%d", k + 1);
    launched = FindScript(thread) != nullptr;  // gone: bought here already
    if (!launched) return true;
    Global(kIndex) = k;
    Cmd(0x0459).S(thread).Run();  // TERMINATE_ALL_SCRIPTS_WITH_THIS_NAME
    if (int pickup = Global(kPickups + 4 * k)) Cmd(0x0215).I(pickup).Run();  // REMOVE_PICKUP
    Cmd(0x0417).I(kBuyPro1).Run();  // LOAD_AND_LAUNCH_MISSION_INTERNAL
    g_ours = true;
    return true;
}

// A partner: a story purchase of the host left our own for-sale blip on the map, its door open there already (the PC's
// partner had the airstrip's after the host bought it, 26.11). The host's word of it (G_PROPERTY, as the PC's partner
// takes it), or Zero's flag among the host's values. We play our own world under the host's: the blip is hidden for the
// session, not taken off, as our own start points are (features/mission-blips, which has the contact sprites of FLOW's
// blips: the for-sale sprite alone here). game::radar keeps its look for a save of our own and puts it back at the
// session's end, and a co-op save (the host's world) leaves it out. Asked every frame: a script of ours may make it again.
// shortcut: a host's purchase of Wang Cars or the airstrip from before the session is not known here (no value of it
// comes), its blip stays; a word of the host's story purchases at the join would show them.
void HideHostsStoryPurchases() {
    for (int k = 0; k < 3; ++k) {
        bool hosts = g_hostStory.count(k) || (k == 1 && Global(kZeroBought) == 1);
        int blip = Global(kForSaleBlip[k]);
        uint8_t* t = hosts ? game::radar::Of(blip) : nullptr;
        // none (bought here), another sprite (FLOW's contact) or hidden already
        if (!t || t[game::radar::SPRITE] != kForSaleSprite || !(t[game::radar::KIND] & 3)) continue;
        game::radar::KeepLook(blip & 0xFFFF);
        game::radar::HiddenUnderHost(blip & 0xFFFF, true);
        t[game::radar::KIND] &= (uint8_t)~3;  // no blip on the radar, no marker (CRadar::DrawCoordBlip, Draw3dMarkers)
        LOGI("Story property %d is the host's: our own for-sale blip hidden for the session", k);
    }
}

// A partner: a house the host owns stood for sale here with its door open, the host's entrances lying on ours ("not
// shown as bought, but it lets us in and saves", 30.11.2026). The host's bought flag is among its values here; our own
// world is our own, so nothing of it is taken off. For the session our for-sale pickup is kept as if taken (back 3 s
// after the last word), our for-sale blip is hidden as a story purchase's is, and a save house's blip of the session
// stands in its place. Not for a house bought in our own world too: its blip is a save house's already.
// A house the host buys during the session: its flag comes here with the host's next world, and a PC host sends none after
// BUYPRO1 (no story mission). Its word (G_PROPERTY) stands for the flag till the session's end: the pickup stayed for
// sale 38 s and we bought the host's house ourselves (30.11.2026).
// shortcut: a host that loads an older save mid-session still counts as owning it here, upgrade when one complains.
constexpr uint8_t kNotYetSprite = 32, kSaveSprite = 35;  // the red house (not for sale yet), the save disk
std::map<int, int> g_hostHouse;                          // property -> the session's save house blip
std::set<int> g_hostBought;                              // the host's purchases this session, by its word

// The host's house shown as bought kept its garage shut here: BUYPRO1 activates it (ACTIVATE_GARAGE) in the buyer's world
// alone, and in ours the house is not bought, so the garage stayed inactive and its door never opened for our car
// (30.11.2026). For the session it is active here: CGarage's flags +0x52, 0x02 inactive (features/garages), the name
// +0x48, 50 of 0xF4 in CGarages::aGarages. Kept by game::overlay: our own value goes into our saves and comes back at
// the session's end. Its store is the host's anyway (G_GARAGE).
void OpenHostsGarage(int k) {
    static auto* garages = (uint8_t*)game::Addr("_ZN8CGarages8aGaragesE");
    static auto* count = (const int32_t*)game::Addr("_ZN8CGarages10NumGaragesE");
    if (!kGarage[k] || !garages || !count) return;
    for (int i = 0; i < std::min(*count, 50); ++i) {
        uint8_t* g = garages + i * 0xF4;
        if (strncasecmp((const char*)g + 0x48, kGarage[k], 8)) continue;
        uint8_t& flags = g[0x52];
        if (!(flags & 0x02)) return;
        game::overlay::Keep(&flags, 1);
        flags &= (uint8_t)~0x02;
        LOGI("Property %d is the host's: its garage %s open to us for the session", k, kGarage[k]);
        return;
    }
}

void DropHostHouse(int k) {
    auto it = g_hostHouse.find(k);
    if (it == g_hostHouse.end()) return;
    if (game::radar::Of(it->second)) Cmd(0x0164).I(it->second).Run();  // REMOVE_BLIP
    game::radar::Forget(it->second);
    g_hostHouse.erase(it);
}
void ShowHostsHouses() {
    if (g_buying) return;  // our own purchase swaps the blip and takes the pickup itself: its flag is up before that
    for (int k = 3; k < kProperties; ++k) {
        int blip = Global(kBlips + 4 * k);
        uint8_t* t = game::radar::Of(blip);
        uint8_t sprite = t ? t[game::radar::SPRITE] : 0;
        bool hosts = Global(kBought + 4 * k) == 1 || g_hostBought.count(k);
        if (!hosts || !t || (sprite != kForSaleSprite && sprite != kNotYetSprite)) {
            DropHostHouse(k);  // ours as well now, or the host's values went
            continue;
        }
        if (keepTaken) keepTaken(Global(kPickups + 4 * k), 3000);
        if (t[game::radar::KIND] & 3) {  // shown: hidden for the session (a script of ours may show it again)
            game::radar::KeepLook(blip & 0xFFFF);
            game::radar::HiddenUnderHost(blip & 0xFFFF, true);
            t[game::radar::KIND] &= (uint8_t)~3;
        }
        OpenHostsGarage(k);
        if (g_hostHouse.count(k) && game::radar::Of(g_hostHouse[k])) continue;
        int own = 0;
        Cmd(0x0570).F(GlobalF(kX + 4 * k)).F(GlobalF(kY + 4 * k)).F(GlobalF(kZ + 4 * k)).I(kSaveSprite).Out(&own).Run();
        if (!own) continue;
        Cmd(0x018B).I(own).I(2).Run();  // CHANGE_BLIP_DISPLAY: the radar only, as BUYPRO1's
        game::radar::Mine(own);          // the session's: in no save of ours
        g_hostHouse[k] = own;
        LOGI("Property %d is the host's: shown as bought here for the session", k);
    }
}

// A purchase of ours ended (a partner): its door BUYPRO1 opened is ours as it is now. The host's entrances lie on ours
// (features/entrances keeps our flags from before them till the session's end), and the closed door would come back.
// The doors as BUYPRO1 names them: SWITCH_ENTRY_EXIT 'RCPLAY' for Zero's shop (both ways of it), else
// SET_CLOSEST_ENTRY_EXIT_FLAG at the property (10 m, 5 m for the last one); Wang Cars opens none.
void KeepOwnDoor(int k) {
    if (k == 0) return;
    static auto* garages = (uint8_t*)game::Addr("_ZN8CGarages8aGaragesE");
    for (int i = 0; kGarage[k] && garages && i < 50; ++i)  // its garage too, if it was opened as the host's (OpenHostsGarage)
        if (!strncasecmp((const char*)garages + i * 0xF4 + 0x48, kGarage[k], 8)) game::overlay::Drop(garages + i * 0xF4 + 0x52);
    float x = GlobalF(kX + 4 * k), y = GlobalF(kY + 4 * k), best = (k == 31 ? 5.0f : 10.0f) + 1.0f;
    uint8_t* nearest = nullptr;
    for (int i = 0; i < 4096; ++i) {
        auto* e = (uint8_t*)game::radar::EnexAt(i);  // CEntryExit: the name 0, the rectangle 0x08, the flags 0x30
        if (!e) continue;
        if (k == 1) {
            if (!strncasecmp((const char*)e, "RCPLAY", 8)) game::overlay::Drop(e + 0x30);
            continue;
        }
        const float* r = (const float*)(e + 0x08);
        float d = std::hypot((r[0] + r[2]) * 0.5f - x, (r[1] + r[3]) * 0.5f - y);
        if (d < best) best = d, nearest = e;
    }
    if (nearest) game::overlay::Drop(nearest + 0x30);
}

void Send(int k) {
    Writer w(proto::G_PROPERTY);
    w.U8((uint8_t)k);
    net::Net().Send(proto::CH_RELIABLE, w);
}

void Handle(uint8_t from, Reader& r) {
    int k = r.U8();
    if (r.Ok() && k < kProperties && from != net::Net().MyId()) g_pending.emplace_back(from, k);
}

}  // namespace

void Install() { net::Net().SetHandler(proto::G_PROPERTY, Handle); }

void Update() {
    auto& s = net::Net();
    if (!s.Online() || !Space()) return;
    // a partner's purchase goes to the host's world, the shared one (BUYPRO1 began, not ours for a partner). A phone
    // host's own stays its own: its PC partner keeps its own world next to it (the PC's PhoneHost), where a house bought
    // there would stay in that player's saves.
    bool buying = FindScript("buypro1") != nullptr;
    if (buying && !g_buying && !g_ours && !s.IsHost()) {
        int k = Global(kIndex);
        if (k >= 0 && k < kProperties) {
            Send(k);
            LOGI("Property %d bought here", k);
            // Ours for good in our own world too: its for-sale pickup and its buying thread go with it, and under the
            // host's values the flag from before the session came back at its end, the house never to be bought again
            // (26.11). A house's flag BUY_PRO sets as it launches BUYPRO1, Zero's BUYPRO1 itself.
            if (keepOwn && k >= 3) keepOwn((uint16_t)(kBought + 4 * k), 1);
            if (keepOwn && k == 1) keepOwn((uint16_t)kZeroBought, 1);
            g_ownBuy = k;
        }
    }
    if (!buying && g_buying && g_ownBuy >= 0) {
        KeepOwnDoor(g_ownBuy);
        LOGI("Property %d bought here: ours after the session too", g_ownBuy);
        g_ownBuy = -1;
    }
    if (!buying) g_ours = false;
    g_buying = buying;

    for (auto it = g_pending.begin(); it != g_pending.end();) {
        auto [from, k] = *it;
        if (!s.IsHost()) {  // our own world: not put into it (see the header)
            if (k < 3 && from == s.HostId()) g_hostStory.insert(k);  // its for-sale blip hidden here for the session
            if (k >= 3 && from == s.HostId()) g_hostBought.insert(k);  // shown as bought here (ShowHostsHouses)
            LOGI("Property %d bought by player %d: our own world keeps its own", k, from);
            it = g_pending.erase(it);
            continue;
        }
        bool applied = false;
        if (k >= 3) {
            applied = !Global(kBought + 4 * k);
            if (applied) ApplyQuietly(k);
        } else if (!LaunchStoryPurchase(k, applied)) {
            ++it;  // the host is busy: tried again
            continue;
        }
        LOGI("Property %d bought by player %d: %s", k, from, applied ? "applied" : "had here already");
        if (applied)
            chat::Add(Format(TR("Игрок %s покупает недвижимость. Теперь она есть и у вас.", "%s buys a property. It is yours now too."),
                             s.PeerName(from).c_str()),
                      0xFFC8C8C8);
        it = g_pending.erase(it);
    }
    if (!s.IsHost()) HideHostsStoryPurchases(), ShowHostsHouses();
}

// The world goes: BUYPRO1 with it
void OnWorldGone() {
    g_buying = g_ours = false;
    g_ownBuy = -1;
    g_hostHouse.clear();  // the blips went with the world
}

void Clear() {
    g_pending.clear();
    g_ours = false;
    g_ownBuy = -1;
    g_hostStory.clear();
    g_hostBought.clear();
    while (!g_hostHouse.empty()) DropHostHouse(g_hostHouse.begin()->first);
}

}  // namespace coop::property
