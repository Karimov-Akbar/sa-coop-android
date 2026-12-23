#include "features/teleport/Teleport.h"

#include <algorithm>
#include <cctype>
#include <strings.h>
#include <string>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "shared/game/Game.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/Dialogs.h"
#include "shared/ui/chat/Chat.h"

namespace coop::teleport {

bool (*hostOnMission)() = nullptr;

namespace {

enum : uint8_t { OP_GO = 1, OP_BRING = 2, OP_YES = 3, OP_NO = 4 };
constexpr uint64_t kAnswerMs = 20000;
constexpr uint32_t kGrey = 0xFFC8C8C8, kRed = 0xFFFF6464;

struct Request {
    uint8_t who = 0xFF;
    bool bring = false;
    uint64_t until = 0;
};
std::vector<Request> g_asked;  // ours, each until its answer
// our yes to its /tphere: that player's G_TELEPORT may move ours until then, no other move is taken
uint8_t g_bringFrom = 0xFF;
uint64_t g_bringUntil = 0;

using game::Field;

void* Me() {
    static auto findPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    return findPlayerPed ? findPlayerPed(-1) : nullptr;
}
bool InCar(void* ped) { return (Field<uint8_t>(ped, 0x585) & 1) && Field<void*>(ped, 0x708); }  // bInVehicle, m_pVehicle

// our CJ held in a vehicle FREEZE_CAR_POSITION froze (CPhysical's bDontApplySpeed, 0x2000 of +0x64): a mission parked it
// out of the world (ZERO4's RC part), and one who came over fell into the bay with 4 stars of a closed city (the PC's
// 30-31.10)
bool OwnCarFrozen() {
    void* me = Me();
    return me && InCar(me) && (Field<uint32_t>(Field<void*>(me, 0x708), 0x64) & 0x2000);
}

// The PC's TeleportAllowed. Into a building only through its door: one moved in skipped the game's entry (the interior's
// people, its light, the door), and the two games saw that interior differently. The host's story mission is the
// exception: it takes the host to places with no door at all (a plane's hold in "Stowaway"), and the partner belongs
// there. Nobody is brought into a building, nor beside us while a mission holds us in place.
bool Allowed(uint8_t who, bool bring) {
    void* me = Me();
    float x, y, z;
    int8_t area;
    int mode;
    if (!me || !players::StateOf(who, x, y, z, area, mode)) {
        chat::Add(TR("Напарник ещё не вошёл в игру.", "Your partner is not in the game yet."), kRed);
        return false;
    }
    if (!bring && area != 0) {
        if (who != net::Net().HostId() || !(hostOnMission && hostOnMission())) {
            chat::Add(TR("Нельзя переместиться к напарнику, пока он в здании.",
                         "You cannot teleport to your partner while they are inside a building."), kRed);
            return false;
        }
        if (InCar(me)) {
            chat::Add(TR("Чтобы переместиться к напарнику в здание, сначала выйдите из машины.",
                         "Get out of the vehicle first to teleport to your partner inside a building."), kRed);
            return false;
        }
    }
    if (bring && game::PlayerArea(me) != 0) {  // CEntity::m_nAreaCode, or the interior a script shows
        chat::Add(TR("Нельзя переместить напарника к себе, пока вы в здании.",
                     "You cannot teleport your partner to you while you are inside a building."), kRed);
        return false;
    }
    if (bring && OwnCarFrozen()) {
        chat::Add(TR("Сейчас нельзя переместить напарника к себе: миссия держит вас на месте.",
                     "You cannot teleport your partner to you now: the mission is holding you in place."), kRed);
        return false;
    }
    return true;
}

void Send(uint8_t op, uint8_t to) {
    Writer w(proto::G_TP_ASK);
    w.U8(op);
    w.U8(to);
    net::Net().Send(proto::CH_RELIABLE, w);
}

auto AskedOf(uint8_t who) {
    return std::find_if(g_asked.begin(), g_asked.end(), [who](const Request& q) { return q.who == who; });
}

void HandleAsk(uint8_t from, Reader& r) {
    uint8_t op = r.U8(), to = r.U8();
    auto& session = net::Net();
    if (!r.Ok() || to != session.MyId() || !session.Peers().count(from)) return;
    std::string name = session.PeerName(from);
    if (op == OP_GO || op == OP_BRING) {
        // the host turned these off for its partners: a partner's game that asks all the same gets a no
        if (from != session.HostId() && !session.PartnerTeleport()) return Send(OP_NO, from);
        if (op == OP_GO && OwnCarFrozen()) {  // ours held out of the world by a mission: our game says no by itself
            LOGI("Teleport request from %s: no, our CJ is held in a frozen vehicle", name.c_str());
            return Send(OP_NO, from);
        }
        bool bring = op == OP_BRING;
        LOGI("Teleport request from %s (%s)", name.c_str(), bring ? "/tphere" : "/tp");
        if (!ui::DialogsAvailable()) return Send(OP_NO, from);  // AML 1.4.0: no way to ask our player
        uint64_t asked = NowMs();
        ui::AskYesNo(bring ? Format(TR("%s зовёт вас к себе", "%s asks you to teleport to them"), name.c_str())
                           : Format(TR("%s хочет переместиться к вам", "%s wants to teleport to you"), name.c_str()),
                     "", TR("Да", "Yes"), TR("Нет", "No"), [from, bring, asked](bool yes) {
                         if (NowMs() - asked > kAnswerMs) return;  // the asker gave up by now
                         if (yes && bring) g_bringFrom = from, g_bringUntil = NowMs() + kAnswerMs;
                         Send(yes ? OP_YES : OP_NO, from);
                     });
        return;
    }
    auto asked = AskedOf(from);
    if (asked == g_asked.end() || (op != OP_YES && op != OP_NO)) return;
    Request q = *asked;
    g_asked.erase(asked);
    if (op == OP_NO) return chat::Add(Format(TR("%s не разрешает переместиться.", "%s declines the teleport."), name.c_str()), kGrey);
    LOGI("Teleport request to %s: yes", name.c_str());
    if (!Allowed(from, q.bring)) return;  // the rules again: things changed while it answered
    if (q.bring) {
        if (players::Bring(from)) chat::Add(Format(TR("Игрок %s перемещён к вам.", "%s was teleported to you."), name.c_str()), kGrey);
    } else if (players::GoTo(from)) {
        chat::Add(Format(TR("Вы переместились к игроку %s.", "You teleported to %s."), name.c_str()), kGrey);
    }
}

void HandleTeleport(uint8_t from, Reader& r) {
    uint8_t target = r.U8();
    float x = r.F32(), y = r.F32(), z = r.F32();
    int8_t area = r.I8();
    auto& session = net::Net();
    if (!r.Ok() || target != session.MyId() || area < 0) return;
    // only the move we said yes to a moment ago: no game moves our player anywhere at any time
    if (g_bringFrom != from || NowMs() > g_bringUntil) return;
    g_bringFrom = 0xFF;
    players::BroughtBy(from, x, y, z, area);
    chat::Add(Format(TR("Игрок %s переместил вас к себе.", "%s teleported you over."), session.PeerName(from).c_str()), kGrey);
}

}  // namespace

void Install() {
    net::Net().SetHandler(proto::G_TP_ASK, HandleAsk);
    net::Net().SetHandler(proto::G_TELEPORT, HandleTeleport);
}

void Ask(uint8_t who, bool bring) {
    auto& session = net::Net();
    if (!session.TeleportAllowed())
        return chat::Add(TR("Хост запретил напарникам команды /tp и /tphere.",
                            "The host has turned off /tp and /tphere for partners."), kRed);
    if (!Allowed(who, bring)) return;
    std::string name = session.PeerName(who);
    if (AskedOf(who) != g_asked.end())
        return chat::Add(Format(TR("Запрос игроку %s уже отправлен. Ждём ответа.",
                                   "The request to %s has already been sent. Waiting for an answer."),
                                name.c_str()), kGrey);
    Send(bring ? OP_BRING : OP_GO, who);
    g_asked.push_back({who, bring, NowMs() + kAnswerMs});
    chat::Add(Format(TR("Запрос отправлен игроку %s.", "The request to %s has been sent."), name.c_str()), kGrey);
    LOGI("Teleport request to %s (%s)", name.c_str(), bring ? "/tphere" : "/tp");
}

bool Command(const std::string& line) {
    if (line.size() < 3 || line[0] != '/') return false;
    size_t sp = line.find(' ');
    std::string cmd = line.substr(1, sp == std::string::npos ? std::string::npos : sp - 1);
    std::string arg = sp == std::string::npos ? "" : Trim(line.substr(sp + 1));
    for (char& c : cmd) c = (char)tolower((unsigned char)c);
    if (cmd != "tp" && cmd != "tphere") return false;
    auto& s = net::Net();
    if (!s.Online()) return true;
    uint8_t who = 0xFF;
    int others = 0;
    for (auto& [id, peer] : s.Peers()) {
        if (id == s.MyId()) continue;
        ++others;
        if (arg.empty() || arg == std::to_string(id) || !strcasecmp(peer.name.c_str(), arg.c_str())) who = id;
    }
    if (!arg.empty() && who == 0xFF) {
        chat::Add(Format(TR("Игрока %s нет в игре.", "There is no player %s in the game."), arg.c_str()), kRed);
        return true;
    }
    if (arg.empty() && others != 1) {
        std::string list;
        for (auto& [id, peer] : s.Peers())
            if (id != s.MyId()) list += Format("%s/%s %d (%s)", list.empty() ? "" : ", ", cmd.c_str(), id, peer.name.c_str());
        chat::Add(others ? Format(TR("Напишите команду с номером игрока: %s.",
                                     "Type the command with a player's number: %s."), list.c_str())
                         : TR("В игре больше никого нет.", "There is nobody else in the game."),
                  kGrey);
        return true;
    }
    Ask(who, cmd == "tphere");
    return true;
}

void Update() {
    for (auto it = g_asked.begin(); it != g_asked.end();) {
        if (NowMs() < it->until) {
            ++it;
            continue;
        }
        chat::Add(Format(TR("Игрок %s не ответил на запрос.", "%s did not answer the request."),
                         net::Net().PeerName(it->who).c_str()), kGrey);
        it = g_asked.erase(it);
    }
}

void Clear() {
    g_asked.clear();
    g_bringFrom = 0xFF;
}

void OnPeerLeave(uint8_t id) {
    std::erase_if(g_asked, [id](const Request& q) { return q.who == id; });
    if (g_bringFrom == id) g_bringFrom = 0xFF;
}

}  // namespace coop::teleport
