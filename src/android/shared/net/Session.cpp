#include "shared/net/Session.h"

#include <cstring>

#include <vector>

#include "common/config/version/Version.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/lang/Lang.h"

namespace coop::net {

using namespace proto;

Session& Net() {
    static Session s;
    return s;
}

std::string Session::PeerName(uint8_t id) const {
    auto it = m_peers.find(id);
    return it != m_peers.end() ? it->second.name : Format(TR("игрок %d", "player %d"), id);
}

void Session::Connect(const std::string& host, uint16_t port, const std::string& nick, const std::string& password,
                      const std::string& hostToken) {
    ForgetRejoin();  // the player's own join (or the host's to its own server) ends a way back
    m_nick = nick, m_password = password, m_hostToken = hostToken;
    m_lastHost = host, m_lastPort = port;
    Open(host, port);
}

void Session::Open(const std::string& host, uint16_t port) {
    m_client.Stop();
    m_dropped = false;
    m_peers.clear();
    m_myId = m_hostId = 255;
    m_invite.clear();
    m_failReason.clear();
    if (!m_client.Start(host, port)) {
        m_state = State::Failed;
        m_failReason = TR("Не удалось запустить сеть.", "Could not start the network.");
        if (m_rejoining) m_rejoining = false, m_rejoinAt = NowMs() + 5000;  // the next attempt in 5 s, not every frame
        return;
    }
    m_state = State::Connecting;
    LOGI("Подключаемся как %s", m_nick.c_str());  // the address is NetClient's to log: not a code, a public one in part
}

void Session::Disconnect() {
    ForgetRejoin();  // our own leaving
    m_dropped = false;
    bool was = Online();
    m_client.Stop();  // tells the server it was no timeout
    m_peers.clear();
    m_myId = m_hostId = 255;
    m_invite.clear();
    m_state = State::Offline;
    if (was && onOffline) onOffline("");
}

void Session::Ended(const std::string& reason) {
    m_client.Stop();
    m_peers.clear();
    m_myId = m_hostId = 255;
    m_invite.clear();
    m_failReason = reason;
    m_state = State::Failed;
    LOGW("%s", reason.c_str());
    if (onOffline) onOffline(reason);
}

void Session::Send(uint8_t channel, const Writer& w) { m_client.Send(channel, w); }

void Session::SendChat(const std::string& text) {
    Writer w(C_CHAT);
    w.Str(text, kMaxChatLen * 4);
    Send(CH_RELIABLE, w);
}

void Session::Update() {
    if (m_rejoinUntil && m_state == State::Failed) {
        if (NowMs() >= m_rejoinUntil) {
            m_rejoinUntil = 0;
            LOGW("Rejoin gave up: %s", m_failReason.c_str());
            if (onSystem)
                onSystem(TR("Не удалось переподключиться к хосту. Если хост создал игру заново, нужен новый код.",
                            "Could not reconnect to the host. If the host created the game again, you need a new code."),
                         0xFFFF6464);
        } else if (NowMs() >= m_rejoinAt) {
            m_rejoining = true;
            Open(m_lastHost, m_lastPort);
        }
    }
    if (m_state == State::Offline || m_state == State::Failed) return;
    if (m_client.TakeConnectEvent()) {
        Hello h;
        h.protocol = kProtocolVersion;
        h.version = COOP_VERSION_STR;
        h.name = m_nick;
        h.password = m_password;
        h.hostToken = m_hostToken;
        h.exeSize = 0;  // not gta_sa.exe: the server does not check it
        Writer w(C_HELLO);
        h.Write(w);
        Send(CH_RELIABLE, w);
    }
    std::vector<NetClient::Packet> in;
    m_client.Poll(in);
    for (const auto& p : in) {
        const uint8_t* d = p.data.data();
        size_t n = p.data.size();
        if (!n) continue;
        if (IsRelayed(d[0])) {
            // a player who left: its late state would make its character again
            if (n >= 2 && Online() && m_peers.count(d[1]) && m_handlers[d[0]]) {
                Reader r(d + 2, n - 2);
                m_handlers[d[0]](d[1], r);
            }
        } else {
            Reader r(d + 1, n - 1);
            HandleService(d[0], r);
        }
        if (m_state != State::Online && m_state != State::Connecting) return;  // a handler disconnected
    }
    if (m_client.TakeDisconnectEvent()) {
        std::string reason = m_failReason;
        // a kick set its reason before; a server that stops says so in its disconnect; the rest is the network's
        bool online = m_state == State::Online, stops = m_client.ByeData() == kByeServerStops;
        bool drop = online && reason.empty() && !stops;
        if (reason.empty())
            reason = online && stops ? TR("Хост закрыл игру.", "The host closed the game.")
                     : online ? TR("Соединение с сервером потеряно.", "Lost connection to the server.")
                     : m_client.NearbyMissing()
                         ? TR("Игра рядом не найдена. Подключитесь к точке доступа хоста по Wi-Fi.",
                              "No game nearby. Connect to the host's hotspot over Wi-Fi.")
                     : m_client.ViaCode() && m_client.SignalFailed()
                         ? TR("Хост не ответил: нет связи ни с одним сервером ntfy, через которые код приглашения открывает "
                              "путь к хосту. Возможно, они недоступны в вашей сети.",
                              "The host did not answer: none of the ntfy servers through which the invite code opens the way "
                              "to the host can be reached. They may be blocked in your network.")
                     // The host got our probes and nothing of its came here, UDP or TCP: the network between us keeps
                     // the host's packets out, which no port of the host opens (07.12.2026). The way through ZeroTier's
                     // servers (the host has a node) failed as well: its app would go no further.
                     : m_client.ViaCode() && m_client.ZtTried() && m_client.HeardByHost()
                         ? TR("Сервер не отвечает. Хост получает ваши пакеты, а его пакеты до вас не доходят ни по UDP, ни "
                              "по TCP, ни через серверы ZeroTier. Их не пропускает сеть между вами. Попробуйте другую сеть: "
                              "Wi-Fi вместо мобильного интернета или наоборот.",
                              "The server does not answer. The host gets your packets, but its packets do not reach you, by "
                              "UDP, by TCP or through ZeroTier's servers. The network between you keeps them out. Try another "
                              "network: Wi-Fi instead of mobile internet or the other way round.")
                     : m_client.ViaCode() && m_client.ZtTried()
                         ? TR("Сервер не отвечает. Код сработал, но путь к хосту не открылся ни напрямую, ни через серверы "
                              "ZeroTier. Поможет проброс порта на роутере хоста (UDP и TCP, по умолчанию 7788).",
                              "The server does not answer. The code worked, but the way to the host opened neither directly "
                              "nor through ZeroTier's servers. A port forwarded on the host's router (UDP and TCP, 7788 by "
                              "default) will help.")
                     // a host of an older version, with no ZeroTier node: ZeroTier of one network on both lets the code
                     // find the host through it by itself (JoinWay.h)
                     : m_client.ViaCode() && m_client.HeardByHost()
                         ? TR("Сервер не отвечает. Хост получает ваши пакеты, а его пакеты до вас не доходят ни по UDP, ни "
                              "по TCP. Их не пропускает сеть между вами. Поможет ZeroTier у обоих (код сам найдёт хоста через "
                              "него) или другая сеть: Wi-Fi вместо мобильного интернета или наоборот.",
                              "The server does not answer. The host gets your packets, but its packets do not reach you, by "
                              "UDP or TCP. The network between you keeps them out. ZeroTier on both sides (the code finds the "
                              "host through it by itself) or another network will help: Wi-Fi instead of mobile internet or "
                              "the other way round.")
                     : m_client.ViaCode()
                         ? TR("Сервер не отвечает. Код сработал, но путь к хосту не открылся. Так бывает, когда у одного из "
                              "вас мобильный интернет или NAT провайдера, который не пробить. Поможет ZeroTier у обоих (код "
                              "сам найдёт хоста через него) или проброс порта на роутере хоста (UDP и TCP, по умолчанию 7788).",
                              "The server does not answer. The code worked, but the way to the host did not open. This "
                              "happens when one of you is on mobile internet or behind a provider's NAT that cannot be "
                              "punched. ZeroTier on both sides (the code finds the host through it by itself) or a port "
                              "forwarded on the host's router (UDP and TCP, 7788 by default) will help.")
                         : TR("Сервер не отвечает.", "The server does not answer.");
        if (m_rejoining) {  // an attempt of the way back: the next one in 5 s while the minute lasts, no message each time
            m_rejoining = false;
            LOGI("Rejoin attempt failed: %s", reason.c_str());
            m_client.Stop();
            m_peers.clear();
            m_myId = m_hostId = 255;
            m_failReason = reason;
            m_state = State::Failed;
            m_rejoinAt = NowMs() + 5000;
            return;
        }
        Ended(reason);
        m_dropped = drop;
        if (drop && m_hostToken.empty() && !m_lastHost.empty()) {  // a partner's: not the host on its own server
            m_rejoinUntil = NowMs() + 60000, m_rejoinAt = NowMs() + 3000;
            LOGI("The connection dropped: rejoining for a minute");
            if (onSystem) onSystem(TR("Переподключаемся к хосту...", "Reconnecting to the host..."), 0xFFC8C8C8);
        }
    }
}

void Session::RequestWorld() {
    if (!Online() || IsHost()) return;
    Writer w(C_WORLD_REQUEST);
    Send(CH_BULK, w);
}

void Session::HandleService(uint8_t id, Reader& r) {
    auto system = [this](const std::string& t, uint32_t argb = 0xFFC8C8C8) {
        if (onSystem) onSystem(t, argb);
    };
    switch (id) {
        case S_WELCOME: {
            Welcome w;
            if (!w.Read(r)) break;
            m_myId = w.yourId;
            m_hostId = w.hostId;
            m_serverName = w.serverName;
            m_partnerTeleport = w.partnerTeleport;
            m_friendlyFire = w.friendlyFire;
            m_partnerCheats = w.partnerCheats;
            m_sharedLife = w.sharedLife;
            m_phoneHost = w.phoneHost;
            m_peers.clear();
            for (auto& p : w.players) m_peers[p.id] = Peer{p.id, p.name, p.isHost, 0};
            m_peers[m_myId] = Peer{m_myId, m_nick, m_myId == m_hostId, 0};
            m_state = State::Online;
            if (m_rejoining || m_rejoinUntil) LOGI("Rejoined the host");
            ForgetRejoin();
            LOGI("Вошли на сервер \"%s\" как игрок %d, хост: %d", m_serverName.c_str(), m_myId, m_hostId);
            system(IsHost() ? TR("Сервер запущен. Вы хост.", "The server is up. You are the host.")
                            : Format(TR("Вы подключились к серверу «%s».", "You joined the server \"%s\"."), m_serverName.c_str()));
            if (!w.motd.empty()) system(English() && !w.motdEn.empty() ? w.motdEn : w.motd, 0xFFA0C8FF);
            // the host's rules for this game, as the PC says them
            if (m_friendlyFire) system(TR("Урон по напарнику включён: вы можете ранить и убить друг друга.",
                                          "Friendly fire is on: you can hurt and kill each other."));
            if (!m_partnerTeleport && !IsHost())
                system(TR("Хост запретил напарникам команды /tp и /tphere.", "The host turned /tp and /tphere off for partners."));
            if (m_sharedLife) system(TR("Общая жизнь включена: если напарник погибнет, миссия хоста провалится.",
                                        "Shared life is on: if a partner dies, the host's mission fails."));
            if (!m_partnerCheats)
                system(IsHost() ? TR("Чит-коды запрещены всем, и вам тоже.", "Cheat codes are off for everyone, you too.")
                                : TR("Хост запретил чит-коды.", "The host turned cheat codes off."));
            if (!IsHost())
                system(TR("Сюжетные миссии запускает хост, а вы проходите их вместе с ним.",
                          "The host starts the story missions, and you play them together."));
            if (onOnline) onOnline();
            break;
        }
        case S_REJECT:
        case S_KICKED: {
            std::string reason = r.Str(), en = r.Str();
            if (English() && !en.empty()) reason = en;
            m_failReason = id == S_REJECT ? Format(TR("Не удалось войти: %s.", "Could not join: %s."), reason.c_str())
                           : reason.empty() ? std::string(TR("Вас выгнали с сервера.", "You were kicked from the server."))
                                            : Format(TR("Вас выгнали с сервера: %s.", "You were kicked from the server: %s."),
                                                     reason.c_str());
            LOGW("%s", m_failReason.c_str());
            break;
        }
        case S_PLAYER_JOIN: {
            Peer p;
            p.id = r.U8();
            p.name = r.Str(64);
            p.isHost = r.Bool();
            if (!r.Ok()) break;
            m_peers[p.id] = p;  // the server says it in the chat
            if (p.isHost) m_hostId = p.id;
            if (onPeerJoin) onPeerJoin(p.id);
            break;
        }
        case S_PLAYER_LEAVE: {
            uint8_t pid = r.U8();
            if (!r.Ok()) break;
            if (onPeerLeave) onPeerLeave(pid);
            m_peers.erase(pid);
            break;
        }
        case S_HOST_CHANGED: {
            m_hostId = r.U8();
            m_phoneHost = false;  // the phone's server ends with its game: a new host is another game's player
            for (auto& [pid, p] : m_peers) p.isHost = pid == m_hostId;
            break;
        }
        case S_CHAT: {
            uint8_t from = r.U8();
            uint32_t rgba = r.U32();
            std::string text = r.Str(), en = r.Str();
            if (!r.Ok()) break;
            if (from == kServerId) {
                uint32_t argb = (rgba & 0xFF) << 24 | (rgba >> 8);  // RGBA on the wire
                system(English() && !en.empty() ? en : text, argb);
            } else if (onChat) {
                onChat(from, text);
            }
            break;
        }
        case S_PINGS: {
            uint8_t n = r.U8();
            for (uint8_t i = 0; i < n && r.Ok(); ++i) {
                uint8_t pid = r.U8();
                uint16_t ping = r.U16();
                auto it = m_peers.find(pid);
                if (it != m_peers.end()) it->second.ping = ping;
            }
            break;
        }
        case S_INVITE: {
            std::string code = r.Str(32);
            if (!r.Ok() || code.empty() || code == m_invite) break;
            m_invite = code;
            if (onInvite) onInvite(code);
            break;
        }
        case S_WORLD_BEGIN: {
            uint32_t size = r.U32();
            m_worldCrc = r.U32();
            m_worldLabel = r.Str(128);
            m_world.assign(r.Ok() && size <= 8 * 1024 * 1024 ? size : 0, 0);
            break;
        }
        case S_WORLD_CHUNK: {
            uint32_t off = r.U32();
            auto bytes = r.Bytes(kWorldChunk);
            // off + size wraps in 32 bits: the bound is checked without the sum
            if (!r.Ok() || off > m_world.size() || bytes.size() > m_world.size() - off) break;
            memcpy(m_world.data() + off, bytes.data(), bytes.size());
            break;
        }
        case S_WORLD_END: {
            if (m_world.empty()) break;
            if (Crc32(m_world.data(), m_world.size()) != m_worldCrc) {
                LOGE("The host's world came damaged");
                if (++m_worldRetries <= 3) RequestWorld();  // three times at most: one too big comes damaged for ever
            } else {
                m_worldRetries = 0;
                if (onWorld) onWorld(m_world, m_worldLabel);
            }
            m_world.clear();
            break;
        }
        default:  // the profiles: not on the phone yet
            break;
    }
}

}  // namespace coop::net
