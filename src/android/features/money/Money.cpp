#include "features/money/Money.h"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/chat/Chat.h"

namespace coop::money {

namespace {

using game::Cmd;

enum : uint8_t { OP_NOW = 1, OP_GIVE = 2, OP_GOT = 3, OP_SHARE = 4 };
constexpr int32_t kMaxMoney = 999999999;  // the HUD's nine digits
void* (*FindPlayerPed)(int) = nullptr;
int32_t g_sent = INT32_MIN;
uint64_t g_sentMs = 0;
std::map<uint8_t, int32_t> g_money;   // the others' (OP_NOW)
std::map<uint8_t, int64_t> g_unsure;  // our gifts to each that have not come there yet
// money to us while our game loads (the PC's g_incoming): it waits for our player, dropped it was nobody's
struct Incoming {
    uint8_t from;
    int32_t amount;
    bool share;        // the courier's share from the host
    std::string back;  // ours back: the name of the one it never reached
};
std::vector<Incoming> g_incoming;
bool Ready() { return FindPlayerPed && FindPlayerPed(-1); }

int32_t Mine() {
    int32_t m = 0;
    Cmd(0x010B).I(0).Out(&m).Run();  // STORE_SCORE
    return m;
}

void Send(uint8_t op, uint8_t to, int32_t amount) {
    Writer w(proto::G_MONEY);
    w.U8(op);
    if (op == OP_GIVE || op == OP_GOT) w.U8(to);
    w.I32(amount);
    net::Net().Send(proto::CH_RELIABLE, w);
}

void Take(const Incoming& in) {
    int32_t room = kMaxMoney - std::max(0, Mine());
    Cmd(0x0109).I(0).I(std::min(in.amount, std::max(room, 0))).Run();  // ADD_SCORE
    if (!in.back.empty()) {
        chat::Add(Format(TR("Игрок %s не получил деньги. Вам вернулись $%d.", "%s did not get the money. $%d came back to you."),
                         in.back.c_str(), in.amount),
                  0xFFC8C8C8);
        LOGI("Gift of $%d to player %d never came: given back", in.amount, in.from);
    } else if (in.share) {
        chat::Add(Format(TR("Ваша доля денег курьера: $%d.", "Your share of the courier's cash: $%d."), in.amount), 0xFFC8C8C8);
        LOGI("Courier share: $%d", in.amount);
    } else {
        Send(OP_GOT, in.from, in.amount);
        chat::Add(Format(TR("%s передаёт вам $%d.", "%s gives you $%d."), net::Net().PeerName(in.from).c_str(), in.amount), 0xFFC8C8C8);
        LOGI("Money from player %d: $%d", in.from, in.amount);
    }
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    uint8_t to = op == OP_NOW ? 0xFF : r.U8();
    int32_t amount = r.I32();
    auto& session = net::Net();
    if (!r.Ok() || from == session.MyId()) return;
    if (op == OP_NOW) {
        g_money[from] = amount;
        return;
    }
    if (op == OP_GOT) {  // our gift came there
        if (auto it = g_unsure.find(from); to == session.MyId() && it != g_unsure.end() && (it->second -= amount) <= 0) g_unsure.erase(it);
        return;
    }
    if ((op != OP_GIVE && op != OP_SHARE) || amount <= 0 || amount > kMaxMoney || to != session.MyId()) return;
    if (op == OP_SHARE && from != session.HostId()) return;
    Incoming in{from, amount, op == OP_SHARE, {}};
    if (Ready()) Take(in);
    else g_incoming.push_back(in);
}

}  // namespace

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    if (FindPlayerPed) net::Net().SetHandler(proto::G_MONEY, Handle);
}

void Clear() {
    g_money.clear();
    g_unsure.clear();
    g_incoming.clear();
}

void OnPeerJoin() { g_sent = INT32_MIN; }  // the newcomer hears ours at once

void OnPeerLeave(uint8_t id) {
    g_money.erase(id);
    auto it = g_unsure.find(id);
    if (it == g_unsure.end()) return;
    int32_t back = (int32_t)std::min<int64_t>(it->second, kMaxMoney);
    g_unsure.erase(it);
    if (back <= 0) return;
    // with our own world loading it waits as a gift does: dropped, the money was nobody's
    std::string who = net::Net().PeerName(id);
    Incoming in{id, back, false, who.empty() ? "?" : who};
    if (Ready()) Take(in);
    else g_incoming.push_back(in);
}

bool Of(uint8_t id, int32_t& money) {
    if (id == net::Net().MyId()) {
        if (!Ready()) return false;
        money = Mine();
        return true;
    }
    auto it = g_money.find(id);
    if (it == g_money.end()) return false;
    money = it->second;
    return true;
}

bool Give(uint8_t to, int32_t amount, std::string& error) {
    auto& session = net::Net();
    auto theirs = g_money.find(to);
    int32_t mine = FindPlayerPed && FindPlayerPed(-1) ? Mine() : 0;
    if (!session.Online() || !session.Peers().count(to)) {
        error = TR("Этот игрок уже вышел из игры.", "This player has already left.");
    } else if (!FindPlayerPed || !FindPlayerPed(-1)) {
        error = TR("Деньги можно передавать только во время игры.", "You can only give money while you are in the game.");
    } else if (amount <= 0) {
        error = TR("Введите сумму.", "Enter an amount.");
    } else if (amount > mine) {
        error = Format(TR("У вас всего $%d.", "You only have $%d."), std::max(mine, 0));
    } else if (theirs != g_money.end() && (int64_t)theirs->second + amount > kMaxMoney) {
        error = Format(TR("Игрок %s не сможет взять столько: больше $%d иметь нельзя.", "%s cannot hold that much: the limit is $%d."),
                       session.PeerName(to).c_str(), kMaxMoney);
    } else {
        Cmd(0x0109).I(0).I(-amount).Run();  // ADD_SCORE
        g_unsure[to] += amount;
        Send(OP_GIVE, to, amount);
        chat::Add(Format(TR("Вы передали $%d игроку %s.", "You gave $%d to %s."), amount, session.PeerName(to).c_str()), 0xFFC8C8C8);
        LOGI("Money to player %d: $%d", to, amount);
        return true;
    }
    return false;
}

void Update() {
    auto& session = net::Net();
    if (!FindPlayerPed || !session.Online() || !FindPlayerPed(-1)) {
        g_sent = INT32_MIN;  // the next session hears ours at once
        return;
    }
    if (!g_incoming.empty()) {
        for (const Incoming& in : g_incoming) Take(in);
        g_incoming.clear();
    }
    uint64_t now = NowMs();
    if (now - g_sentMs < 500) return;
    int32_t mine = Mine();
    if (mine == g_sent && now - g_sentMs < 10000) return;
    g_sent = mine, g_sentMs = now;
    Send(OP_NOW, 0xFF, mine);
}

}  // namespace coop::money
