#include "features/side-jobs/SideJobs.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <vector>
#include <string>
#include <strings.h>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/Dialogs.h"
#include "shared/ui/chat/Chat.h"

namespace coop::sidejobs {

std::function<void()> onDrop;
std::function<bool()> hostOnMission;
bool (*sideThread)(const char* name) = nullptr;
std::function<std::vector<float>()> ringsShown;
std::function<void(uint8_t)> onLoot;
std::function<void(float, float, float)> onAlarm;
std::function<void(int, float, float, float)> onTaken;
std::function<void()> onOwnerResync;
std::function<void()> onStadiumJoin;
std::function<void()> onCalled;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

enum : uint8_t { SIDE_OFFER = 1, SIDE_ACCEPT = 2, SIDE_DECLINE = 3, SIDE_END = 4, SIDE_LEAVE = 5, SIDE_PAY = 6, SIDE_DROP = 7,
                 SIDE_RESYNC = 8, SIDE_LOOT = 9, SIDE_TAKEN = 10, SIDE_ALARM = 11, SIDE_LEADS = 12, SIDE_REPAIR = 13 };
constexpr uint64_t kAnswerMs = 20000;
constexpr uint32_t kSystem = 0xFFC8C8C8;
constexpr int32_t kMaxMoney = 10000000;  // a wrong sum from the network is not paid (the PC's)
// CPed and CVehicle of the mobile build (shared/game/Game.h)
constexpr int kMatrix = 0x18, kModel = 0x32, kArea = 0x4B, kPedFlags = 0x585, kRotation = 0x6C4, kPedVehicle = 0x708;
constexpr int kDriver = 0x5A0, kPassengers = 0x5A8, kSubclass = 0x738;
// CTheScripts::ScriptSpace of this build: main.scm, then the mission block at its end
constexpr int kScriptSpaceSize = 339000;

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
int (*GetVehicleRef)(void*) = nullptr;
float (*FindGroundZ)(float, float, float, bool*, void**) = nullptr;
const bool* g_cutscene = nullptr;
uint8_t* g_space = nullptr;
const int32_t* g_mainSize = nullptr;
const int32_t* g_onMission = nullptr;
void* const* g_active = nullptr;

// The jobs a PC player may call the other in to (the PC's SideJob), and what the call names them: "зовёт вас на
// совместное задание в такси" (to), "конец совместной гонки" (of). Picked when shown: the language may change.
struct JobNames {
    const char *to, *of;
};
bool IsJob(const std::string& name) {
    static const char* const kJobs[] = {"taxiodd", "ambulan", "firetru", "copcar", "pimp",   "freight", "bcour",   "mtbiker",
                                        "stunt",   "cprace",  "burgjb",  "truck",  "tria",   "kicksta", "blood",   "quarry",
                                        "valet",   "shrange"};
    for (const char* j : kJobs)
        if (!strcasecmp(name.c_str(), j)) return true;
    return false;
}
bool Stadium(const std::string& name) { return name == "kicksta" || name == "blood" || name == "cprace"; }
JobNames NamesOf(const std::string& name) {
    auto is = [&](const char* s) { return !strcasecmp(name.c_str(), s); };
    if (is("taxiodd")) return {TR("совместное задание в такси", "a joint taxi job"), TR("совместного задания в такси", "the joint taxi job")};
    if (is("ambulan")) return {TR("совместное задание скорой", "a joint paramedic job"), TR("совместного задания скорой", "the joint paramedic job")};
    if (is("firetru"))
        return {TR("совместное задание пожарного", "a joint firefighter job"), TR("совместного задания пожарного", "the joint firefighter job")};
    if (is("copcar")) return {TR("совместное задание полиции", "a joint vigilante job"), TR("совместного задания полиции", "the joint vigilante job")};
    if (is("pimp")) return {TR("совместное задание сутенёра", "a joint pimp job"), TR("совместного задания сутенёра", "the joint pimp job")};
    if (is("freight"))
        return {TR("совместное задание на поезде", "a joint freight train job"), TR("совместного задания на поезде", "the joint freight train job")};
    if (is("bcour")) return {TR("совместную доставку", "a joint courier job"), TR("совместной доставки", "the joint courier job")};
    if (is("mtbiker"))
        return {TR("совместный заезд на Чилиад", "a joint Mount Chiliad ride"), TR("совместного заезда на Чилиад", "the joint Mount Chiliad ride")};
    if (is("stunt")) return {TR("совместные трюки", "joint stunts"), TR("совместных трюков", "the joint stunts")};
    if (is("burgjb")) return {TR("совместное ограбление", "a joint burglary"), TR("совместного ограбления", "the joint burglary")};
    if (is("truck"))
        return {TR("совместную грузоперевозку", "a joint trucking job"), TR("совместной грузоперевозки", "the joint trucking job")};
    if (is("tria")) return {TR("совместный триатлон", "a joint triathlon"), TR("совместного триатлона", "the joint triathlon")};
    if (is("kicksta")) return {TR("совместный Kickstart", "a joint Kickstart"), TR("совместного Kickstart", "the joint Kickstart")};
    if (is("blood")) return {TR("совместный Blood Ring", "a joint Blood Ring"), TR("совместного Blood Ring", "the joint Blood Ring")};
    if (is("quarry")) return {TR("совместную работу в карьере", "a joint quarry job"), TR("совместной работы в карьере", "the joint quarry job")};
    if (is("valet"))
        return {TR("совместную смену парковщика", "a joint valet shift"), TR("совместной смены парковщика", "the joint valet shift")};
    if (is("shrange"))
        return {TR("совместную стрельбу в тире", "a joint shooting range round"),
                TR("совместной стрельбы в тире", "the joint shooting range round")};
    return {TR("совместную гонку", "a joint race"), TR("совместной гонки", "the joint race")};  // cprace
}
std::string JobTo(const std::string& name) { return IsJob(name) ? NamesOf(name).to : name; }
std::string JobOf(const std::string& name) { return IsJob(name) ? NamesOf(name).of : name; }
// What who joins is told where it gets a vehicle of the job of its own and works too (the PC's JoinerHint). Null for the
// rest.
const char* JoinerHint(const std::string& name) {
    if (name == "taxiodd")
        return TR("Рядом с игроком %s у вас будет своё такси, и работа в нём начнётся сама. Ваши пассажиры появятся, когда вы отъедете "
                  "подальше. Деньги за всех пассажиров получаете оба.",
                  "You get your own taxi next to %s, and the job starts by itself. Your passengers appear once you drive a little farther "
                  "away. You both get the money for every passenger.");
    if (name == "ambulan")
        return TR("Рядом с игроком %s у вас будет своя скорая. Больные садятся к любому из вас. Остановитесь рядом с больным и отвезите "
                  "его в больницу.",
                  "You get your own ambulance next to %s. Patients get into either one. Stop next to a patient and take them to hospital.");
    if (name == "firetru")
        return TR("Рядом с игроком %s у вас будет своя пожарная машина. Тушите пожары вместе. Всё, что потушите вы, тоже идёт в счёт.",
                  "You get your own fire truck next to %s. Put out the fires together. The ones you put out count too.");
    if (name == "copcar")
        return TR("Рядом с игроком %s у вас будет своя полицейская машина. Ловите преступников вместе. Те, кого убьёте вы, тоже идут в "
                  "счёт.",
                  "You get your own police car next to %s. Hunt the criminals together. The ones you kill count too.");
    if (name == "burgjb")  // the van's button shows by itself at its back doors (jointjobs::PutShown)
        return TR("Дома для ограбления открыты и для вас. Выносите вещи и кладите их у задних дверей фургона игрока %s. Они идут в общую "
                  "добычу.",
                  "The burglary houses are open to you too. Carry things out and put them down at the back of %s's van. They count towards "
                  "the shared loot.");
    if (name == "kicksta")
        return TR("Вы появитесь на стадионе рядом с игроком %s на своём мотоцикле. Короны, которые соберёте вы, идут в общий счёт.",
                  "You will appear at the stadium next to %s on your own bike. The coronas you collect count towards the shared score.");
    if (name == "blood")
        return TR("Вы появитесь на арене рядом с игроком %s в такой же машине. Контрольные точки, до которых доедете вы, тоже добавляют "
                  "время.",
                  "You will appear in the arena next to %s in the same kind of car. The checkpoints you reach add time too.");
    if (name == "quarry")
        return TR("Когда игрок %s сядет в бульдозер или самосвал, рядом с вами появится такой же. В счёт идут камни и бомбы, которые вы "
                  "столкнёте бульдозером, и ваши удары по самосвалу подрывников. Не задевайте самосвал с грузом: груз упадёт или взорвётся.",
                  "When %s gets into the bulldozer or the dumper, the same one appears next to you. The rocks and bombs you push with your "
                  "bulldozer count, and so do your hits on the bombers' dumper. Keep clear of the loaded dumper: its load can fall off or "
                  "blow up.");
    if (name == "valet")
        return TR("Машину гостя может отогнать любой из вас. Остановите её на отмеченном месте, и она пойдёт в счёт смены игрока %s. "
                  "Деньги за смену получаете оба.",
                  "Either of you can park a guest's car. Stop it in the marked bay and it counts towards %s's shift. You both get the "
                  "money for the shift.");
    if (name == "shrange")
        return TR("Вы встанете в кабинку тира рядом с игроком %s с тем же оружием. Стреляйте по мишеням прямо перед кабинкой. Ваши "
                  "попадания идут в общий счёт.",
                  "You will stand in the range booth next to %s with the same gun. Shoot the targets right in front of the booth. Your "
                  "hits count towards the shared score.");
    return nullptr;
}

// What the one who called is told as the other joins: it gets a vehicle of the job and works too (the PC's CallerHint).
// Null for the rest.
const char* CallerHint(const std::string& name) {
    if (name == "burgjb")
        return TR("%s тоже выносит вещи из домов и кладёт их в ваш фургон.",
                  "%s also carries things out of the houses and puts them in your van.");
    if (name == "taxiodd")
        return TR("%s получает своё такси и возит своих пассажиров. Деньги за всех пассажиров получаете оба.",
                  "%s gets their own taxi and their own passengers. You both get the money for every passenger.");
    if (name == "ambulan")
        return TR("%s получает свою скорую. Больные садятся к любому из вас.",
                  "%s gets their own ambulance. Patients get into either one.");
    if (name == "firetru")
        return TR("%s получает свою пожарную машину и тушит огонь вместе с вами.", "%s gets their own fire truck and puts out the fires with you.");
    if (name == "copcar")
        return TR("%s получает свою полицейскую машину и ловит преступников вместе с вами.",
                  "%s gets their own police car and hunts the criminals with you.");
    if (name == "kicksta")
        return TR("%s получает свой мотоцикл и тоже собирает короны в общий счёт.",
                  "%s gets their own bike and collects coronas for the shared score too.");
    if (name == "blood")
        return TR("%s получает такую же машину и тоже добавляет время на контрольных точках.",
                  "%s gets the same kind of car and also adds time at the checkpoints.");
    if (name == "quarry")
        return TR("%s получает такой же бульдозер или самосвал и толкает камни и бомбы вместе с вами.",
                  "%s gets the same bulldozer or dumper and pushes the rocks and bombs with you.");
    if (name == "valet")
        return TR("%s тоже отгоняет машины гостей. Они идут в счёт вашей смены. Не уходите далеко от отеля, иначе смена закончится.",
                  "%s also parks the guests' cars. They count towards your shift. Do not leave the hotel or the shift will end.");
    if (name == "shrange")
        return TR("%s стреляет рядом с вами по вашим мишеням. Попадания идут в общий счёт.",
                  "%s shoots at your targets next to you. The hits count towards the shared score.");
    return nullptr;
}

struct Joined {
    uint8_t owner = 0xFF;  // whose job we joined
    std::string name;
    uint64_t boardUntil = 0, boardTryMs = 0;  // brought to it until then (Board)
    // our own taxi job in the owner's (the PC's Side::parallel): its marks are not shown meanwhile, our fares pay it too
    bool parallel = false;
    int32_t moneyAtStart = 0, paid = 0, received = 0;
    uint64_t payMs = 0;
    uint64_t taxiAt = 0;  // seated at the wheel of a taxi of our own: our own job starts then (StartOwnTaxi)
} g_job;
struct Invite {
    uint8_t from = 0xFF;
    std::string name;
    uint64_t until = 0;
} g_invite;
struct FloorWait {  // brought indoors: held until its floor is in memory (the PC's #92), 5 s at most
    CVector at{};
    uint64_t until = 0;
} g_floor;

void SendSide(uint8_t op, uint8_t to, const std::string& name, int32_t money = 0) {
    Writer w(proto::G_SIDE);
    w.U8(op);
    w.U8(to);
    w.Str(name, 8);
    w.I32(money);
    net::Net().Send(proto::CH_RELIABLE, w);
}

CVector Pos(void* e) {
    auto* m = Field<uint8_t*>(e, kMatrix);
    return m ? *(CVector*)(m + 0x30) : CVector{};
}
void* VehicleOf(void* ped) { return (Field<uint8_t>(ped, kPedFlags) & 1) ? Field<void*>(ped, kPedVehicle) : nullptr; }
int32_t Money() {
    int32_t money = 0;
    Cmd(0x010B).I(0).Out(&money).Run();  // STORE_SCORE
    return money;
}

// Our own mission's script, a story mission or a side job (its code in the mission block past main.scm), null for none
void* OwnMission() {
    if (!g_space || !g_mainSize || !g_onMission || !g_active || !*g_onMission || !Field<int32_t>(g_space, *g_onMission)) return nullptr;
    for (void* s = *g_active; s; s = Field<void*>(s, 0)) {  // CRunningScript: next at 0, name at 0x10, its command at 0x20
        uint8_t* ip = Field<uint8_t*>(s, 0x20);
        if (ip >= g_space + *g_mainSize && ip < g_space + kScriptSpaceSize) return s;
    }
    return nullptr;
}
bool Named(void* script, const char* name) { return script && !strncasecmp((const char*)script + 0x10, name, 8); }

// our place among the players other than the owner: two who joined stand apart
int Rank() {
    auto& s = net::Net();
    int rank = 0;
    for (auto& [id, peer] : s.Peers()) rank += id != g_job.owner && id < s.MyId();
    return rank;
}

// The joint run over in a stadium's arena (an interior we were brought into; its way out is the owner's script's, which
// runs in its game alone): out at the stadium's door, as the PC's LeaveArena (Kick Start 14, Blood Bowl 15, the stadium
// races 7 and 4)
void LeaveArena(void* me) {
    struct Exit {
        const char* job;
        int8_t area;
        float x, y, z;
    };
    static const Exit kExits[] = {{"kicksta", 14, 1105.210f, 1604.649f, 12.055f}, {"blood", 15, -2126.3f, -440.6f, 34.5f},
                                  {"cprace", 7, 2693.184f, -1699.655f, 9.389f},     {"cprace", 4, 1101.781f, 1604.578f, 11.551f}};
    if (!me || !GetPedRef) return;
    for (const Exit& e : kExits) {
        if (g_job.name != e.job || Field<int8_t>(me, 0x4B) != e.area) continue;  // CEntity::m_nAreaCode
        int h = GetPedRef(me);
        if ((Field<uint8_t>(me, 0x585) & 1) && Field<void*>(me, 0x708))
            Cmd(0x0362).I(h).F(e.x + 2.0f).F(e.y).F(e.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        Cmd(0x04BB).I(0).Run();                               // SET_AREA_VISIBLE
        Cmd(0x0860).I(h).I(0).Run();                          // SET_CHAR_AREA_VISIBLE
        Cmd(0x00A1).I(h).F(e.x + 2.0f).F(e.y).F(e.z).Run();   // SET_CHAR_COORDINATES
        LOGI("Out of the %s arena (area %d) as the joint run ended", e.job, e.area);
        return;
    }
}

void Drop() {
    if (g_job.owner == 0xFF) return;
    void* me = FindPlayerPed(-1);
    LeaveArena(me);
    if (g_floor.until && me) Cmd(0x04D7).I(GetPedRef(me)).I(0).Run();  // FREEZE_CHAR_POSITION off
    g_job = {};
    g_floor = {};
    net::Net().SetSideOwner(0xFF);
    if (onDrop) onDrop();
}

// a mission of our own, or the host's story mission: one at a time
void Leave() {
    if (g_job.owner == 0xFF) return;
    SendSide(SIDE_LEAVE, g_job.owner, g_job.name);
    LOGI("Left %s's side activity (%s)", net::Net().PeerName(g_job.owner).c_str(), g_job.name.c_str());
    Drop();
}

// the money our own taxi job brought since its start, less what the owner's paid us meanwhile: the owner gets it too
void PayOwner() {
    if (int32_t earned = Money() - g_job.moneyAtStart - g_job.received; earned > g_job.paid) {
        SendSide(SIDE_PAY, g_job.owner, g_job.name, earned - g_job.paid);
        g_job.paid = earned;
    }
}

// ---- the courier for two (the PC's CourierUpdate, #28): only the leader's script (BCOUR) throws packages and counts those
// in its rings. Who joined throws one of its own the same way from its vehicle (across at 30 m/s with a lift, at 15 by a
// ring; the button "Throw" by the SA:COOP button, to the side of the nearest ring), and one of its in a ring (the
// leader's, shown here) goes to the leader (SIDE_DROP): its game puts its own last package there and its script's check
// counts it. mainv1.scm's BCOUR keeps its 30 packages at 771@ on and the last one's place in 801@ (763@ and 793@ of the
// PC's), the package's model KMB_PACKET.
constexpr int kPackages = 771, kLastPackage = 801;
struct Thrown {
    int handle;
    uint64_t bornMs;
};
std::vector<Thrown> g_thrown;
uint64_t g_throwMs = 0;
int g_courierPackage = -1;  // leader: a package made for another's delivery, until the script took it
uint64_t g_courierPackageMs = 0;
void* (*GetObject)(int) = nullptr;
int32_t* (*LocalVar)(void*, uint32_t) = nullptr;  // CRunningScript::GetPointerToLocalVariable

bool CourierJoined() { return g_job.owner != 0xFF && !strcasecmp(g_job.name.c_str(), "bcour"); }

void SendDrop(const CVector& ring) {
    Writer w(proto::G_SIDE);
    w.U8(SIDE_DROP);
    w.U8(g_job.owner);
    w.Str(g_job.name, 8);
    w.I32(0);
    w.Vec({ring.x, ring.y, ring.z});
    net::Net().Send(proto::CH_RELIABLE, w);
}

void CourierUpdate() {
    uint64_t now = NowMs();
    if (g_courierPackage != -1 && now - g_courierPackageMs > 10000) {  // the script did not take it (its player got off)
        if (GetObject(g_courierPackage)) Cmd(0x0108).I(g_courierPackage).Run();  // DELETE_OBJECT
        g_courierPackage = -1;
    }
    bool joined = CourierJoined();
    std::vector<float> rings = joined && ringsShown ? ringsShown() : std::vector<float>{};
    for (auto it = g_thrown.begin(); it != g_thrown.end();) {
        void* o = GetObject(it->handle);
        bool hit = false;
        for (size_t i = 0; o && joined && i + 2 < rings.size() && !hit; i += 3) {
            CVector p = Pos(o);
            if (std::fabs(p.x - rings[i]) > 1.2f || std::fabs(p.y - rings[i + 1]) > 1.7f || std::fabs(p.z - rings[i + 2]) > 3.0f) continue;
            SendDrop({rings[i], rings[i + 1], rings[i + 2]});
            LOGI("Our courier package went into a ring at %.1f,%.1f,%.1f", rings[i], rings[i + 1], rings[i + 2]);
            hit = true;
        }
        if (!o || hit || !joined || now - it->bornMs > 8000) {
            if (o) Cmd(0x0108).I(it->handle).Run();  // DELETE_OBJECT
            it = g_thrown.erase(it);
        } else {
            ++it;
        }
    }
}

// leader: the other's package went into one of our rings
void CourierDelivery(const CVector& ring) {
    void* script = OwnMission();
    int model = game::UsedObjectModel("KMB_PACKET");
    if (!Named(script, "bcour") || !LocalVar || model <= 0) return;
    int last = *LocalVar(script, kLastPackage);
    if (last < 0 || last >= 30) return;
    int32_t& handle = *LocalVar(script, kPackages + last);
    void* o = GetObject(handle);
    if (!o) {
        if (!game::ModelReady(model) || !game::PoolRoom("_ZN6CPools14ms_pObjectPoolE", game::kKeepObjects)) return;
        int h = -1;
        Cmd(0x029B).I(model).F(ring.x).F(ring.y).F(ring.z).Out(&h).Run();  // CREATE_OBJECT_NO_OFFSET
        if (h == -1 || !(o = GetObject(h))) return;
        game::ForgetMadeObject(h);  // in the job's list now: its script's
        handle = h;
        g_courierPackage = h, g_courierPackageMs = NowMs();
    }
    Cmd(0x01BC).I(handle).F(ring.x).F(ring.y).F(ring.z).Run();  // SET_OBJECT_COORDINATES
    Field<CVector>(o, 0x68) = CVector{};  // CPhysical::m_vecMoveSpeed
    LOGI("The other player's courier package into our ring at %.1f,%.1f,%.1f: our package %d put there", ring.x, ring.y, ring.z,
         handle);
}

void Told(const char* ru, const char* en) { chat::Add(Format(TR(ru, en), net::Net().PeerName(g_job.owner).c_str()), kSystem); }

// Brought to the owner (the PC's BoardSide), twice a second until done or its time is up: next to it, then in a free seat
// of its vehicle (the burglar's van, the truck) or at the wheel of one like it beside us where each works with its own;
// the quarry's player gets to its dozer or dumper a while after the start, a stadium's to its vehicle after the intro
void Board() {
    if (!g_job.boardUntil || NowMs() - g_job.boardTryMs < 500) return;
    g_job.boardTryMs = NowMs();
    void* me = FindPlayerPed(-1);
    int oh = players::HandleOf(g_job.owner);
    void* owner = oh >= 0 ? GetPed(oh) : nullptr;
    if (!me || !owner || NowMs() > g_job.boardUntil) {
        if (owner) LOGI("Not brought to %s's vehicle in time", net::Net().PeerName(g_job.owner).c_str());
        g_job.boardUntil = 0;
        return;
    }
    const std::string& job = g_job.name;
    int h = GetPedRef(me);
    int8_t area = Field<int8_t>(owner, kArea);
    CVector at = Pos(owner);
    auto out = [&] {  // out of our vehicle where we stand
        CVector p = Pos(me);
        if (VehicleOf(me)) Cmd(0x0362).I(h).F(p.x).F(p.y).F(p.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    };
    if (job == "shrange") {  // indoors: the owner's booth, a step behind it at its left (SHRANGE's 4 ranges)
        static const float kBooths[4][4] = {{293.684f, -24.555f, 1000.523f, 0.0f}, {303.079f, -64.173f, 1000.523f, 270.0f},
                                            {300.102f, -133.906f, 1003.055f, 90.0f}, {299.452f, -163.346f, 998.610f, 90.0f}};
        if (!area) return;
        for (const auto& b : kBooths) {
            if (std::fabs(at.x - b[0]) > 25.0f || std::fabs(at.y - b[1]) > 25.0f || std::fabs(at.z - b[2] - 1.0f) > 10.0f) continue;
            float r = b[3] * 0.0174533f, side = 0.8f + 0.7f * (float)Rank();
            CVector spot{b[0] - std::cos(r) * side + std::sin(r) * 0.6f, b[1] - std::sin(r) * side - std::cos(r) * 0.6f, b[2] + 1.0f};
            out();
            players::MoveTo(spot.x, spot.y, spot.z - 1.0f, area);
            Cmd(0x04D7).I(h).I(1).Run();  // FREEZE_CHAR_POSITION until the floor is in (FloorUpdate)
            g_floor = {spot, NowMs() + 5000};
            Cmd(0x0173).I(h).F(b[3]).Run();  // SET_CHAR_HEADING
            g_job.boardUntil = 0;
            Told("Вы рядом с игроком %s.", "You are next to %s.");
            return;
        }
        return;
    }
    bool stadium = Stadium(job), quarry = job == "quarry";
    if ((area != 0 && !stadium) || (g_cutscene && *g_cutscene)) return;  // jobs are outdoors, but a stadium's arena
    bool ownVehicle = job == "bcour" || job == "mtbiker" || job == "stunt" || job == "cprace" || job == "tria" || job == "pimp" ||
                      job == "taxiodd" || job == "ambulan" || job == "firetru" || job == "copcar" || job == "kicksta" ||
                      job == "blood" || quarry;
    void* mine = VehicleOf(me);
    void* theirs = VehicleOf(owner);
    bool inTheirs = ownVehicle && mine && mine == theirs;  // a car of our own beside it has no room inside its own
    bool riding = quarry && mine && Field<void*>(mine, kDriver) == me;  // the quarry's vehicle of ours is not taken from under us
    CVector p = Pos(me);
    float d = std::hypot(p.x - at.x, p.y - at.y);
    if (d > (riding ? 300.0f : 30.0f) || inTheirs || Field<int8_t>(me, kArea) != area) {
        int rank = Rank();  // at its right hand, its left, behind it (the host's CS_FOLLOW)
        float r = Field<float>(owner, kRotation) + (rank == 1 ? 3.14159265f : rank >= 2 ? -1.5707963f : 0.0f);
        out();
        players::MoveTo(at.x + std::cos(r) * 3.0f, at.y + std::sin(r) * 3.0f, at.z - 1.0f, area);
        LOGI("Over to %s for the joint job", net::Net().PeerName(g_job.owner).c_str());
        return;
    }
    if (!theirs) {
        if (!players::Walks(g_job.owner)) return;  // its copy is not seated here yet
        // Kickstart's player walks to its bike after the intro, a stadium race seats its player only after the marker, the
        // quarry's drives a dozer or a dumper only after its sanchez: tried again until then
        if (stadium || quarry) return;
        g_job.boardUntil = 0;
        Told("Вы рядом с игроком %s.", "You are next to %s.");
        return;
    }
    int car = GetVehicleRef(theirs);
    if (mine == theirs) {
        g_job.boardUntil = 0;
        Told("Вы в машине игрока %s.", "You are in %s's vehicle.");
        return;
    }
    if (!ownVehicle) {  // a seat nobody holds
        int seats = 0;
        Cmd(0x01EA).I(car).Out(&seats).Run();  // GET_MAXIMUM_NUMBER_OF_PASSENGERS
        for (int i = 0; i < seats && i < 8; ++i)
            if (!Field<void*>(theirs, kPassengers + i * 8)) {
                out();
                Cmd(0x0430).I(h).I(car).I(i).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
                g_job.boardUntil = 0;
                LOGI("Seated in player %d's vehicle (model %d, seat %d)", g_job.owner, Field<uint16_t>(theirs, kModel), i);
                Told("Вы в машине игрока %s.", "You are in %s's vehicle.");
                return;
            }
    }
    int type = Field<int32_t>(theirs, kSubclass), model = Field<uint16_t>(theirs, kModel);
    // AUTOMOBILE, MTRUCK, QUAD, BIKE, BMX: a car like it; a boat, a plane, a train has nothing for us
    if (type != 0 && type != 1 && type != 2 && type != 9 && type != 10) {
        g_job.boardUntil = 0;
        Told("Вы рядом с игроком %s.", "You are next to %s.");
        return;
    }
    bool same = mine && Field<void*>(mine, kDriver) == me && Field<uint16_t>(mine, kModel) == model;
    if (!same) {
        int own = players::CarBeside(model);
        if (own < 0) return;  // tried again
        out();
        Cmd(0x036A).I(h).I(own).Run();  // WARP_CHAR_INTO_CAR
        Cmd(0x01C3).I(own).Run();       // MARK_CAR_AS_NO_LONGER_NEEDED: an ordinary vehicle from now on
        LOGI("A vehicle like player %d's for us (model %d)", g_job.owner, model);
    }
    if (quarry && model != 486 && model != 406) return;  // DOZER, DUMPER: its sanchez first, again for those
    g_job.boardUntil = 0;
    if (job == "taxiodd") g_job.taxiAt = NowMs() + 1500;
    Told("У вас такая же машина, как у игрока %s.", "You are driving the same kind of vehicle as %s.");
}

// Joined a taxi job and seated at the wheel of a taxi of our own: our own job starts by itself, as R3 starts it at its
// button (the PC's StartOwnTaxi, 28.10: the second player was told to start it and did not, drove to the owner's fare
// instead, and it got in the owner's taxi only). mainv1.scm's R3 as main.scm's: PRINT_BIG TAXI_M 6000 5,
// LOAD_AND_LAUNCH_MISSION_INTERNAL 121 (TAXIODD), then $724 = 1 (the PC's $728), its own launch's no-second-one.
constexpr uint32_t kTaxiLaunched = 724;
constexpr int kTaxiMission = 121;
void StartOwnTaxi() {
    if (!g_job.taxiAt || NowMs() < g_job.taxiAt) return;
    g_job.taxiAt = 0;
    void* me = FindPlayerPed(-1);
    void* car = me ? VehicleOf(me) : nullptr;
    int model = car ? Field<uint16_t>(car, kModel) : 0;
    if (g_job.name != "taxiodd" || g_job.parallel || OwnMission() || (g_onMission && *g_onMission && Field<int32_t>(g_space, *g_onMission)) ||
        !car || Field<void*>(car, kDriver) != me || (model != 420 && model != 438))  // IS_CHAR_IN_TAXI: TAXI, CABBIE
        return;
    Field<int32_t>(g_space, kTaxiLaunched) = 1;
    Cmd(0x00BA).S("TAXI_M").I(6000).I(5).Run();  // PRINT_BIG, as R3
    Cmd(0x0417).I(kTaxiMission).Run();            // LOAD_AND_LAUNCH_MISSION_INTERNAL TAXIODD
    LOGI("Our own taxi job started by itself at the wheel of our taxi");
}

// Joined a burglary: the balaclava its owner's BURGJB puts on its own player, worn over our own look (the PC's
// BurglaryLook, 28.10: "the mask does not go on"), our own look again after it, at once, in the van too (29.10: put off
// till on foot, it stayed on after the burglary was called off). mainv1.scm's BURGJB as main.scm's:
// GIVE_PLAYER_CLOTHES_OUTSIDE_SHOP $PLAYER_CHAR "BALACLAVA" "BALACLAVA" 17, BUILD_PLAYER_MODEL. CPedClothesDesc's 28 keys
// (10 models, 18 textures) at CPlayerPedData +0x08 (CPed +0x540).
constexpr int kClothesKeys = 28;
uint32_t g_ownKeys[kClothesKeys];
bool g_dressed = false;
void BurglaryLook(bool on) {
    static auto rebuild = game::Fn<void (*)(void*, bool)>("_ZN8CClothes13RebuildPlayerEP10CPlayerPedb");
    void* me = FindPlayerPed(-1);
    void* data = me ? Field<void*>(me, 0x540) : nullptr;
    auto* keys = data ? Field<uint32_t*>(data, 0x08) : nullptr;
    if (on == g_dressed || !keys || !rebuild) return;
    g_dressed = on;
    if (!on) {
        memcpy(keys, g_ownKeys, sizeof g_ownKeys);
        rebuild(me, false);
        LOGI("Joint burglary over: our own look again");
        return;
    }
    memcpy(g_ownKeys, keys, sizeof g_ownKeys);
    Cmd(0x087B).I(0).S("BALACLAVA").S("BALACLAVA").I(17).Run();  // GIVE_PLAYER_CLOTHES_OUTSIDE_SHOP, as BURGJB does
    Cmd(0x070D).I(0).Run();                                      // BUILD_PLAYER_MODEL
    LOGI("Joint burglary: the balaclava on, over our own look");
}

void FloorUpdate() {
    if (!g_floor.until) return;
    void* me = FindPlayerPed(-1);
    int h = GetPedRef(me);
    bool found = false;
    float z = FindGroundZ ? FindGroundZ(g_floor.at.x, g_floor.at.y, g_floor.at.z + 1.0f, &found, nullptr) : 0.0f;
    bool floor = found && z > g_floor.at.z - 2.5f;  // not the ground under the interior
    if (!floor && NowMs() < g_floor.until) return;
    if (floor) Cmd(0x00A1).I(h).F(g_floor.at.x).F(g_floor.at.y).F(z).Run();  // SET_CHAR_COORDINATES: on it
    Cmd(0x04D7).I(h).I(0).Run();  // FREEZE_CHAR_POSITION off
    LOGI("Brought indoors: %s", floor ? "on the floor" : "no floor found there in 5 s");
    g_floor = {};
}

// a mission of our own, a job joined already, the host's story mission: no other job meanwhile
bool Busy() {
    auto& s = net::Net();
    return OwnMission() || g_job.owner != 0xFF || (!s.IsHost() && hostOnMission && hostOnMission());
}

void Answer(uint8_t from, const std::string& name, bool yes) {
    auto& s = net::Net();
    if (!s.Peers().count(from)) return;
    if (!yes || Busy()) return SendSide(SIDE_DECLINE, from, name);
    g_job = {};
    g_job.owner = from, g_job.name = name;
    s.SetSideOwner(from);
    // a train takes no passenger; the quarry's player gets to its dozer or dumper a while after the start, a stadium's
    // player to its vehicle after the intro or the marker
    if (name != "freight") g_job.boardUntil = NowMs() + (name == "quarry" ? 120000 : Stadium(name) ? 60000 : 15000);
    SendSide(SIDE_ACCEPT, from, name);
    std::string who = s.PeerName(from);
    chat::Add(Format(TR("Вы приняли приглашение игрока %s на %s.",
                        "You accepted %s's invitation to %s."), who.c_str(), JobTo(name).c_str()),
              kSystem);
    if (const char* hint = JoinerHint(name)) chat::Add(Format(hint, who.c_str()), kSystem);
    LOGI("Joined %s's side activity (%s)", who.c_str(), name.c_str());
}

void Offer(uint8_t from, const std::string& name) {
    auto& s = net::Net();
    bool busy = Busy();
    // another player's call waits for our answer: the second one is told no, as when we are busy (the PC's)
    busy = busy || (g_invite.from != 0xFF && g_invite.from != from && NowMs() <= g_invite.until);
    if (!IsJob(name) || busy || !ui::DialogsAvailable()) {
        SendSide(SIDE_DECLINE, from, name);
        LOGI("%s's call to %s declined: %s", s.PeerName(from).c_str(), name.c_str(), busy ? "busy" : "no dialogs");
        return;
    }
    g_invite = {from, name, NowMs() + kAnswerMs};
    LOGI("%s calls us in (%s)", s.PeerName(from).c_str(), name.c_str());
    ui::AskYesNo(Format(TR("%s зовёт вас на %s", "%s invites you to %s"), s.PeerName(from).c_str(), JobTo(name).c_str()), "",
                 TR("Да", "Yes"), TR("Нет", "No"), [from, name](bool yes) {
                     if (g_invite.from != from || g_invite.name != name || NowMs() > g_invite.until) return;  // too late
                     g_invite = {};
                     Answer(from, name, yes);
                 });
}

// ---- our own job with the others in it (the PC's owner side): offered from the SA:COOP menu in its first 20 s; who joins
// sees its texts, marks, markers and clocks (story-sender sends them while we own one), is paid each fare as it comes
// (SIDE_PAY) and the rest at its end (SIDE_END). The PC's Jobs.cpp, which lets who joined work in the owner's game (its
// ambulance's patients, its fires), is not on the phone: who joined rides along and helps where the game lets it.
struct Owned {
    std::string name;         // our job that may be shared, while it runs
    uint64_t offerUntil = 0;  // its call can be made until then
    bool offered = false;     // made, no answer yet
    std::vector<uint8_t> with;  // who joined
    int32_t moneyAtStart = 0, paid = 0, received = 0;
    uint64_t payMs = 0;
    bool leadsSent = false;   // host: it said so (SIDE_LEADS)
} g_own;
bool OwnsJoint() { return !g_own.with.empty(); }
bool Helps(uint8_t id) { return std::find(g_own.with.begin(), g_own.with.end(), id) != g_own.with.end(); }

// the money our job brought since its start, less what others paid us meanwhile: who joined gets it too
void PayOthers() {
    if (int32_t earned = Money() - g_own.moneyAtStart - g_own.received; earned > g_own.paid) {
        SendSide(SIDE_PAY, 0xFF, g_own.name, earned - g_own.paid);
        g_own.paid = earned;
    }
}

void OwnUpdate(void* own) {
    auto& s = net::Net();
    std::string name = own ? std::string((const char*)own + 0x10, strnlen((const char*)own + 0x10, 8)) : "";
    for (char& c : name) c = (char)tolower((unsigned char)c);
    // the valet's shift is a streamed script here (no mission), and a taxi job of ours inside another's is that one's
    bool shareable = IsJob(name) && name != "valet" && g_job.owner == 0xFF;
    if (shareable && name != g_own.name) {
        g_own = {};
        g_own.name = name;
        g_own.offerUntil = NowMs() + 20000;
        g_own.moneyAtStart = Money();
        if (s.Peers().size() > 1)
            chat::Add(Format(TR("Позвать других игроков на %s можно в окне SA:COOP.",
                                "You can invite the other players to %s in the SA:COOP window."),
                             JobTo(name).c_str()),
                      kSystem);
        LOGI("Own side activity started (%s): the others may be called in", name.c_str());
    } else if (!shareable && !g_own.name.empty()) {
        if (OwnsJoint()) {
            int32_t rest = std::max(0, Money() - g_own.moneyAtStart - g_own.received - g_own.paid);
            SendSide(SIDE_END, 0xFF, g_own.name, rest);
            LOGI("Shared side activity over (%s): $%d more for the %zu who joined", g_own.name.c_str(), rest, g_own.with.size());
        }
        bool leads = g_own.leadsSent;
        g_own = {};
        g_own.leadsSent = leads;
    }
    if (s.IsHost() && OwnsJoint() != g_own.leadsSent) {  // before its marks: a partner who did not join leaves them out
        g_own.leadsSent = OwnsJoint();
        SendSide(SIDE_LEADS, 0xFF, g_own.name, g_own.leadsSent);
    }
    if (OwnsJoint() && NowMs() - g_own.payMs >= 250) {
        g_own.payMs = NowMs();
        PayOthers();
    }
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8(), to = r.U8();
    std::string name = r.Str(8);
    int32_t money = r.I32();
    auto& s = net::Net();
    if (!r.Ok() || (to != 0xFF && to != s.MyId()) || !s.Peers().count(from) || !FindPlayerPed(-1)) return;
    std::string who = s.PeerName(from);
    if (op == SIDE_LEADS) {  // the host's marks and texts are of its side job now: not ours unless we joined it
        if (from == s.HostId()) s.SetHostLeads(money != 0);
    } else if (op == SIDE_OFFER) {
        Offer(from, name);
    } else if (op == SIDE_ACCEPT) {
        if (name != g_own.name || g_own.name.empty()) return SendSide(SIDE_END, from, name);  // over already
        if (Helps(from)) return;
        g_own.with.push_back(from), g_own.offered = false;
        if (onOwnerResync) onOwnerResync();  // all it has now goes to the newcomer
        if ((name == "kicksta" || name == "blood") && onStadiumJoin) onStadiumJoin();  // one score for both now
        chat::Add(Format(TR("%s принимает приглашение на %s.", "%s accepts your invitation to %s."), who.c_str(), JobTo(name).c_str()),
                  kSystem);
        if (const char* hint = CallerHint(name)) chat::Add(Format(hint, who.c_str()), kSystem);
        LOGI("%s joined our side activity (%s)", who.c_str(), name.c_str());
    } else if (op == SIDE_DECLINE) {
        if (name != g_own.name || !g_own.offered) return;
        g_own.offered = false;
        chat::Add(Format(TR("%s отклоняет приглашение на %s.", "%s declines your invitation to %s."), who.c_str(), JobTo(name).c_str()),
                  kSystem);
    } else if (op == SIDE_LEAVE) {
        if (!Helps(from)) return;
        g_own.with.erase(std::find(g_own.with.begin(), g_own.with.end(), from));
        chat::Add(Format(TR("%s выходит из %s.", "%s leaves %s."), who.c_str(), JobOf(name).c_str()), kSystem);
        LOGI("%s left our side activity (%s)", who.c_str(), name.c_str());
    } else if (op == SIDE_RESYNC) {
        if (Helps(from) && onOwnerResync) onOwnerResync();  // its own taxi job is over: what ours shows goes to it again
    } else if (op == SIDE_PAY && Helps(from)) {  // the fares of the taxi job of its own who joined ours drives
        if (money <= 0 || money > kMaxMoney) return;
        Cmd(0x0109).I(0).I(money).Run();  // ADD_SCORE
        g_own.received += money;          // not ours to pay on
        chat::Add(Format(TR("За пассажиров игрока %s: +$%d.", "For %s's passengers: +$%d."), who.c_str(), money), kSystem);
    } else if (op == SIDE_REPAIR) {
        // Blood Ring's repair or checkpoint our car took in the owner's game: the health its script gave the car there
        // (the PC's 29.11: the script waits for its own player alone and mends its own car alone)
        void* me = FindPlayerPed(-1);
        void* car = VehicleOf(me);
        if (g_job.owner != from || strcasecmp(g_job.name.c_str(), "blood") || strcasecmp(name.c_str(), "blood") || !car ||
            Field<void*>(car, kDriver) != me || money <= 0)
            return;
        int health = std::min(money, 1500);  // BLOOD's most
        if ((float)health > Field<float>(car, 0x634)) Cmd(0x0224).I(GetVehicleRef(car)).I(health).Run();  // CVehicle::m_fHealth; SET_CAR_HEALTH
        LOGI("Blood Ring of %s: our car took a repair there, health %d", who.c_str(), health);
    } else if (op == SIDE_LOOT) {  // a thing of who joined our burglary into our van
        if (Helps(from) && !strcasecmp(name.c_str(), "burgjb") && onLoot) onLoot(from);
    } else if (op == SIDE_ALARM || op == SIDE_TAKEN) {  // a joint burglary's house: the same in both games
        Vec3 p = r.Vec();
        bool partner = Helps(from) || (g_job.owner == from && !strcasecmp(g_job.name.c_str(), "burgjb"));
        if (!r.Ok() || !partner || strcasecmp(name.c_str(), "burgjb") || !std::isfinite(p.x + p.y + p.z)) return;
        if (op == SIDE_ALARM && onAlarm) onAlarm(p.x, p.y, p.z);
        if (op == SIDE_TAKEN && onTaken) onTaken(money, p.x, p.y, p.z);
        if (g_own.with.size() > 1 && Helps(from)) {  // what one of those who joined did goes on to the others
            Writer w(proto::G_SIDE);
            w.U8(op), w.U8(0xFF), w.Str(name, 8), w.I32(money), w.Vec(p);
            net::Net().Send(proto::CH_RELIABLE, w);
        }
    } else if (op == SIDE_DROP) {
        Vec3 p = r.Vec();
        if (r.Ok() && Helps(from) && !strcasecmp(name.c_str(), "bcour") && std::isfinite(p.x + p.y + p.z)) CourierDelivery({p.x, p.y, p.z});
    } else if (op == SIDE_END) {
        if (from != g_job.owner) return;
        Drop();
        chat::Add(Format(TR("Конец %s.", "This is the end of %s."), JobOf(name).c_str()), kSystem);
        if (money > 0 && money <= kMaxMoney) {
            Cmd(0x0109).I(0).I(money).Run();  // ADD_SCORE
            chat::Add(Format(TR("Награда за задание: $%d.", "Reward for the job: $%d."), money), kSystem);
        }
        LOGI("%s's side activity over (%s), $%d", who.c_str(), name.c_str(), money);
    } else if (op == SIDE_PAY) {  // the owner's job's money, each fare as it comes
        if (from != g_job.owner || money <= 0 || money > kMaxMoney) return;
        Cmd(0x0109).I(0).I(money).Run();  // ADD_SCORE
        g_job.received += money;          // our own taxi job goes on: not its money
        chat::Add(Format(TR("За задание: +$%d.", "For the job: +$%d."), money), kSystem);
        LOGI("%s's side activity paid us $%d", who.c_str(), money);
    }
    // DROP, LOOT, TAKEN, ALARM: the courier's and the burglary's, not on the phone
}

}  // namespace

// Taking part in another player's side activity, our game started its own as our player stood at the same start (on the
// bike at the BMX ground, in the race's marker): leaving for it split the joint one in two (the PC's #19). Ours ends at
// once, its first command made TERMINATE_THIS_SCRIPT before it runs; R3 and ODDVEH launch it again only when the player
// gets in again. A taxi job of our own goes on next to the owner's (g_job.parallel). LOAD_AND_LAUNCH_MISSION_INTERNAL of
// this build reads the mission to ScriptSpace + 270000 (CRunningScript::ProcessCommands1000To1099: 0x41EB0, 69000 bytes;
// the PC's 200000) and starts it there; the script it runs in (CurrentScript) launched it.
constexpr uint32_t kMissionBlock = 270000;
void* (*o_startScript)(uint8_t*) = nullptr;
void* H_startScript(uint8_t* ip) {
    void* launcher = game::CurrentScript();
    if (g_space && ip == g_space + kMissionBlock && launcher && g_job.owner != 0xFF && net::Net().Online()) {
        const char* by = (const char*)launcher + 0x10;
        static const uint8_t kTaxi[] = {0xA4, 0x03, 0x09, 'T', 'A', 'X', 'I', 'O', 'D', 'D', 0};  // SCRIPT_NAME 'TAXIODD'
        bool ownTaxi = g_job.name == "taxiodd" && !memcmp(ip, kTaxi, sizeof kTaxi);
        bool side = (sideThread && sideThread(by)) || !strncasecmp(by, "r3", 8) || !strncasecmp(by, "oddveh", 8) ||
                    !strncasecmp(by, "cesar", 8);
        if (side && !ownTaxi) {
            ip[0] = 0x4E, ip[1] = 0x00;  // TERMINATE_THIS_SCRIPT (it ends "a mission runs" as well)
            LOGI("Our own side activity (launched by %.8s) not started: we take part in %s's", by,
                 net::Net().PeerName(g_job.owner).c_str());
            // SHOOT raised the mission flag for its range, which ends now with no clean-up to lower it: the game stayed on
            // a mission for good. Down again, and SHOOT's latch up until the street ($104 of the PC's main.scm, here 100
            // by varmap.txt), or it launched it again.
            if (!strncasecmp(by, "shoot", 8) && g_onMission && *g_onMission > 0 && *g_onMission < 339000) {
                Field<int32_t>(g_space, *g_onMission) = 0;
                Field<int32_t>(g_space, 100) = 1;
            }
        }
    }
    return o_startScript(ip);
}

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    GetVehicleRef = game::Fn<int (*)(void*)>("_ZN6CPools13GetVehicleRefEP8CVehicle");
    FindGroundZ = game::Fn<float (*)(float, float, float, bool*, void**)>("_ZN6CWorld21FindGroundZFor3DCoordEfffPbPP7CEntity");
    g_cutscene = (const bool*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    g_space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    g_mainSize = (const int32_t*)game::Addr("_ZN11CTheScripts14MainScriptSizeE");
    g_onMission = (const int32_t*)game::Addr("_ZN11CTheScripts14OnAMissionFlagE");
    g_active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    GetObject = game::Fn<void* (*)(int)>("_ZN6CPools9GetObjectEi");
    LocalVar = game::Fn<int32_t* (*)(void*, uint32_t)>("_ZN14CRunningScript25GetPointerToLocalVariableEj");
    net::Net().SetHandler(proto::G_SIDE, Handle);
    game::Hook("_ZN11CTheScripts14StartNewScriptEPh", (void*)H_startScript, (void**)&o_startScript);
}

void Update() {
    auto& s = net::Net();
    if (!FindPlayerPed || !FindPlayerPed(-1)) return;
    BurglaryLook(s.Online() && g_job.owner != 0xFF && g_job.name == "burgjb");  // offline too: our own look back
    if (!s.Online()) return;
    uint64_t now = NowMs();
    if (GetObject) CourierUpdate();
    void* own = OwnMission();
    if (g_invite.from != 0xFF && (now > g_invite.until || own)) {  // unanswered, or busy now
        SendSide(SIDE_DECLINE, g_invite.from, g_invite.name);
        g_invite = {};
    }
    OwnUpdate(own);
    if (g_job.owner == 0xFF) return;
    // a taxi job of our own in the owner's: each drives its own fares, ours paid to it too; anything else of ours ends it
    bool ownTaxi = own && g_job.name == "taxiodd" && Named(own, "taxiodd");
    if (own && !ownTaxi && !g_job.parallel) return Leave();
    if (ownTaxi && !g_job.parallel) {
        g_job.parallel = true;
        g_job.moneyAtStart = Money(), g_job.paid = 0, g_job.received = 0;
        s.SetSideOwner(0xFF);  // its marks and clocks over our own job's: they come back when ours is over (SIDE_RESYNC)
        if (onDrop) onDrop();
        LOGI("Our own taxi job next to %s's: the fares' money goes to both", s.PeerName(g_job.owner).c_str());
    } else if (g_job.parallel && !own) {
        PayOwner();  // the rest of it
        g_job.parallel = false;
        s.SetSideOwner(g_job.owner);
        SendSide(SIDE_RESYNC, g_job.owner, g_job.name);
        LOGI("Our own taxi job over: back to %s's", s.PeerName(g_job.owner).c_str());
    }
    StartOwnTaxi();
    if (g_job.parallel && now - g_job.payMs >= 250) {
        g_job.payMs = now;
        PayOwner();
    }
    Board();
    FloorUpdate();
}

// The world goes: the packages thrown in it with it (the PC's OnGameStarted: their handles may be new ones' now)
void OnWorldGone() {
    g_thrown.clear();
    g_courierPackage = -1;
}

void Clear() {
    if (FindPlayerPed) Drop();  // unfrozen, the job's marks gone
    g_job = {};
    g_own = {};
    g_invite = {};
    g_floor = {};
    net::Net().SetSideOwner(0xFF);
    net::Net().SetHostLeads(false);
}

void OnPeerLeave(uint8_t id) {
    auto& s = net::Net();
    if (id == s.HostId()) s.SetHostLeads(false);
    if (id == g_invite.from) g_invite = {};
    if (id == g_job.owner) Drop();
    if (Helps(id)) g_own.with.erase(std::find(g_own.with.begin(), g_own.with.end(), id));  // ours goes on without it
}

bool Owning() { return !g_own.with.empty(); }
bool JoinedTo(uint8_t owner, const char* job) { return g_job.owner == owner && owner != 0xFF && !strcasecmp(g_job.name.c_str(), job); }
std::vector<uint8_t> Helpers() { return g_own.with; }

bool CanCall() {
    auto& s = net::Net();
    if (!s.Online() || s.Peers().size() < 2 || g_own.name.empty() || g_own.offered || NowMs() >= g_own.offerUntil) return false;
    // someone left to call: with everyone in it already the button stayed, and a second call went to who had joined
    // (25.11, a taxi job for two: the PC answered it as busy)
    for (const auto& [id, peer] : s.Peers())
        if (id != s.MyId() && !Helps(id)) return true;
    return false;
}

std::string CallText() { return Format(TR("Позвать на %s", "Invite to %s"), JobTo(g_own.name).c_str()); }

void Call() {
    if (!CanCall()) return;
    g_own.offered = true;
    if (onCalled) onCalled();
    SendSide(SIDE_OFFER, 0xFF, g_own.name);
    chat::Add(TR("Приглашение уже отправлено. Ждём ответа.", "The invitation has been sent. Waiting for an answer."), kSystem);
    LOGI("Called the others in (%s)", g_own.name.c_str());
}

bool Joined() { return g_job.owner != 0xFF; }
bool JoinedValet() { return g_job.owner != 0xFF && g_job.name == "valet"; }

void OnHostMission() {
    auto& s = net::Net();
    s.SetHostLeads(false);
    // the story mission's marks, markers and clocks would come into the same lists as the job's (the PC's 18.11 audit):
    // the host's mission takes us, the job's owner goes on with it
    if (g_job.owner != 0xFF && g_job.owner != s.HostId()) Leave();
}

bool CourierThrowShown() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    return me && CourierJoined() && VehicleOf(me) && game::UsedObjectModel("KMB_PACKET") > 0;
}

void CourierThrow() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    void* v = me ? VehicleOf(me) : nullptr;
    int model = game::UsedObjectModel("KMB_PACKET");
    uint64_t now = NowMs();
    if (!v || !CourierJoined() || model <= 0 || now - g_throwMs < 300 || g_thrown.size() >= 8 || !game::ModelReady(model) ||
        !game::PoolRoom("_ZN6CPools14ms_pObjectPoolE", game::kKeepObjects))
        return;
    g_throwMs = now;
    uint8_t* m = Field<uint8_t*>(v, kMatrix);
    if (!m) return;
    CVector at = Pos(v), right = *(CVector*)m;
    // to the side of the nearest ring (BCOUR's first subroutine throws right, its second left); a short drop within 5 m
    std::vector<float> rings = ringsShown ? ringsShown() : std::vector<float>{};
    float best = 1e9f;
    bool toRight = true, byRing = false;
    for (size_t i = 0; i + 2 < rings.size(); i += 3) {
        float dx = rings[i] - at.x, dy = rings[i + 1] - at.y, dz = rings[i + 2] - at.z, d = dx * dx + dy * dy;
        if (std::fabs(dx) < 5.0f && std::fabs(dy) < 5.0f && std::fabs(dz) < 5.0f) byRing = true;
        if (d < best) best = d, toRight = dx * right.x + dy * right.y >= 0.0f;
    }
    int h = -1;
    Cmd(0x029B).I(model).F(at.x).F(at.y).F(at.z).Out(&h).Run();  // CREATE_OBJECT_NO_OFFSET
    if (h == -1) return;
    game::ForgetMadeObject(h);  // a package of the job: left as the job's own
    Cmd(0x0382).I(h).I(1).Run();  // SET_OBJECT_COLLISION
    Cmd(0x0392).I(h).I(1).Run();  // SET_OBJECT_DYNAMIC
    float side = toRight ? -1.0f : 1.0f;  // the script's own offsets
    Cmd(0x035C).I(h).I(GetVehicleRef(v)).F(byRing ? side : 0.0f).F(0.0f).F(byRing ? 1.3f : 0.7f).Run();  // PLACE_OBJECT_RELATIVE_TO_CAR
    float speed = (toRight ? 1.0f : -1.0f) * (byRing ? 15.0f : 30.0f);
    Cmd(0x038C).I(h).F(right.x * speed).F(right.y * speed).F(byRing ? 1.0f : 8.5f).Run();  // ADD_TO_OBJECT_VELOCITY
    g_thrown.push_back({h, now});
    LOGI("Our courier package thrown %s", toRight ? "right" : "left");
}

uint8_t JobOwner() { return g_job.owner; }

void SendAlarm(float x, float y, float z) {
    if (g_own.with.empty()) return;
    Writer w(proto::G_SIDE);
    w.U8(SIDE_ALARM);
    w.U8(0xFF);
    w.Str(g_own.name, 8);
    w.I32(0);
    w.Vec({x, y, z});
    net::Net().Send(proto::CH_RELIABLE, w);
}

void SendRepair(uint8_t to, int32_t health) {
    if (strcasecmp(g_own.name.c_str(), "blood") || !Helps(to)) return;
    SendSide(SIDE_REPAIR, to, g_own.name, health);
}

void SendBurglary(uint8_t op, int32_t value, float x, float y, float z) {
    bool joinedOne = g_job.owner != 0xFF && !strcasecmp(g_job.name.c_str(), "burgjb");
    if (!joinedOne && g_own.with.empty()) return;
    Writer w(proto::G_SIDE);
    w.U8(op);
    w.U8(joinedOne ? g_job.owner : 0xFF);
    w.Str("burgjb", 8);
    w.I32(value);
    w.Vec({x, y, z});
    net::Net().Send(proto::CH_RELIABLE, w);
}

}  // namespace coop::sidejobs
