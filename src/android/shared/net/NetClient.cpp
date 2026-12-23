#include "shared/net/NetClient.h"

#include <arpa/inet.h>
#include <enet/enet.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "common/api/nat-traversal/JoinWay.h"
#include "common/api/nat-traversal/NatTraversal.h"
#include "common/api/nat-traversal/TracePath.h"
#include "common/api/net/Kex.h"
#include "common/api/net/Net.h"
#include "common/api/protocol/Protocol.h"
#include "common/lib/crypto/Crypto.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"  // GetTickCount64, Windows' own on the PC
#include "shared/config/Config.h"
#include "shared/lang/Lang.h"
#include "shared/platform/exits/Exits.h"

namespace coop {

namespace {
ENetAddress g_lanServer{};  // answer to the discovery of a server nearby
std::atomic<bool> g_signalFailed{false};  // no signalling server took our address: the host never heard of us
std::atomic<bool> g_viaCode{false};       // the last connection went by an invite code
std::atomic<bool> g_heardByHost{false};   // our probes reached the host and none of its answers came here
std::atomic<bool> g_ztTried{false};       // the host has a ZeroTier node: the way through it was tried too
std::atomic<bool> g_nearby{false}, g_nearbyFound{false};  // the last one looked for a server nearby, and found one

// looking for a server nearby: its answer, and the punches and STUN replies of nobody's business kept away from ENet
int ENET_CALLBACK Intercept(ENetHost* h, ENetEvent*) {
    const uint8_t* d = h->receivedData;
    size_t n = h->receivedDataLength;
    if (n >= sizeof(nat::kPunchMagic) - 1 && !memcmp(d, nat::kPunchMagic, sizeof(nat::kPunchMagic) - 1)) return 1;
    size_t hereLen = sizeof(nat::kHereMagic) - 1;
    if (n > hereLen && n < hereLen + 6 && !memcmp(d, nat::kHereMagic, hereLen)) {
        g_lanServer.host = h->receivedAddress.host;
        g_lanServer.port = (enet_uint16)atoi(std::string((const char*)d + hereLen, n - hereLen).c_str());
        return 1;
    }
    return nat::IsStunPacket(d, n) ? 1 : 0;
}

// A server nearby, with no code and no address typed: phones play each other through one's hotspot, with internet or
// without (30.11.2026), and a hotspot without internet gives no invite code. Every server answers kDiscoverMagic on its
// port (Internet::Intercept). Asked of the Wi-Fi's gateway (the phone whose hotspot this is: the hotspot's address is
// random on Android 11 and later), of every local network's broadcast and of all of them, on 7788 and on the port
// field's, every 200 ms for 3 s. The socket goes over the Wi-Fi network: one without internet is no default network
// while mobile data is on.
bool FindNearby(ENetHost* client, const localnet::Wifi& wifi, uint16_t port, ENetAddress& found, const std::atomic<bool>& quit) {
    client->intercept = &Intercept;
    g_lanServer = {};
    enet_socket_set_option(client->socket, ENET_SOCKOPT_BROADCAST, 1);
    std::vector<enet_uint32> hosts = {ENET_HOST_BROADCAST};
    if (wifi.gateway) hosts.push_back(wifi.gateway);
    for (const localnet::Iface& i : localnet::LocalInterfaces()) hosts.push_back(i.ip | ~i.mask);
    std::vector<ENetAddress> to;
    for (enet_uint32 h : hosts)
        for (enet_uint16 p : {(enet_uint16)7788, (enet_uint16)port})
            if (std::none_of(to.begin(), to.end(), [&](const ENetAddress& a) { return a.host == h && a.port == p; })) to.push_back({h, p});
    ENetBuffer disc = net::Buffer(sizeof(nat::kDiscoverMagic) - 1, nat::kDiscoverMagic);
    ENetEvent ev;
    for (int round = 0; round < 15 && !g_lanServer.host && !quit; ++round) {
        for (const ENetAddress& a : to) enet_socket_send(client->socket, &a, &disc, 1);
        for (int i = 0; i < 4 && !g_lanServer.host && !quit; ++i) enet_host_service(client, &ev, 50);
    }
    if (!g_lanServer.host || !g_lanServer.port) return false;
    found = g_lanServer;
    return true;
}

// The phone's Wi-Fi as it is now, for the lines of a silent server: twice on 30.11.2026 we sent nothing for 15 s and found
// no Wi-Fi to join through for a minute after, the phone's own Wi-Fi gone rather than the game's line
std::string WifiNow() {
    std::string out;
    for (const localnet::Iface& i : localnet::LocalInterfaces())
        if (!i.name.compare(0, 4, "wlan")) out += (out.empty() ? "" : ", ") + i.name;
    return out.empty() ? "нет" : out;
}
}  // namespace

bool NetClient::Start(const std::string& host, uint16_t port) {
    Stop();
    if (!net::Init()) {
        LOGE("enet init failed");
        return false;
    }
    // A server nearby, or one at an address in a Wi-Fi of ours, goes over that Wi-Fi (Java here, on the game's thread).
    // An invite code's way may lead into that Wi-Fi too (the host in the same network): its Wi-Fi is looked up as well,
    // and the socket goes over it only if the way found is there. The loopback of our own server takes the default.
    in_addr typed{};
    bool isIp = inet_pton(AF_INET, host.c_str(), &typed) == 1;
    bool local = host.empty() || (isIp && nat::IsPrivateIp(typed.s_addr) && (ntohl(typed.s_addr) >> 24) != 127);
    m_wifi = local || (!host.empty() && !isIp) ? localnet::FindWifi() : localnet::Wifi{};
    m_quit = false;
    m_state = State::Connecting;
    m_thread = std::thread(&NetClient::ThreadMain, this, host, port);
    return true;
}

void NetClient::Stop() {
    if (m_thread.joinable()) {
        m_quit = true;
        m_thread.join();
        net::Shutdown();
    }
    m_state = State::Idle;
    std::lock_guard<std::mutex> a(m_outMutex);
    m_out.clear();
    // what came after the last poll (a refusal's reason, a world chunk) belonged to that connection: it was handled
    // in the next one ("the world arrived damaged")
    std::lock_guard<std::mutex> b(m_inMutex);
    m_in.clear();
}

void NetClient::Send(uint8_t channel, const Writer& w) { Send(channel, w.Data(), w.Size()); }

void NetClient::Send(uint8_t channel, const uint8_t* data, size_t size) {
    if (m_state != State::Connected || size == 0) return;
    std::lock_guard<std::mutex> lock(m_outMutex);
    m_out.push_back(Packet{channel, std::vector<uint8_t>(data, data + size)});
}

void NetClient::Poll(std::vector<Packet>& out) {
    std::lock_guard<std::mutex> lock(m_inMutex);
    if (m_in.empty()) return;
    if (out.empty()) {
        out.swap(m_in);
    } else {
        for (auto& p : m_in) out.push_back(std::move(p));
        m_in.clear();
    }
}

bool NetClient::SignalFailed() const { return g_signalFailed; }
bool NetClient::ViaCode() const { return g_viaCode; }
bool NetClient::HeardByHost() const { return g_heardByHost; }
bool NetClient::ZtTried() const { return g_ztTried; }
bool NetClient::NearbyMissing() const { return g_nearby && !g_nearbyFound; }

void NetClient::ThreadMain(std::string host, uint16_t port) {
    ENetHost* client = enet_host_create(nullptr, 1, proto::CH_COUNT, 0, 0);
    if (!client) {
        LOGE("enet_host_create failed");
        m_state = State::Disconnected;
        m_disconnectEvent = true;
        return;
    }
    enet_host_compress_with_range_coder(client);
    client->mtu = net::kPhoneMtu;
    net::Limit(client);
    ENetAddress addr{}, relay{};
    nat::Endpoint codeEp;
    uint64_t secret = 0;
    bool verified = false, hostKnown = false;
    std::shared_ptr<nat::SignalReplies> told;  // our address on the signalling servers, until they all answered
    std::unique_ptr<nat::TcpTunnel> tcp;       // the way to the host over TCP (TcpWay.h), taken or still on its way
    std::unique_ptr<nat::ZtTunnel> zt;         // and through ZeroTier (ZtWay.h): our node lives as long as the way
    // A join by code no probe of which came back: the way to the host traced meanwhile, for the log. Its hops show
    // whether the routers past our own answer at all, which the host's trace to us cannot tell (08.12.2026).
    std::thread tracer;
    struct JoinAtEnd {
        std::thread& t;
        ~JoinAtEnd() {
            if (t.joinable()) t.join();
        }
    } joinTracer{tracer};
    g_signalFailed = false;
    g_heardByHost = false;
    g_ztTried = false;
    m_byeData = 0;
    g_viaCode = nat::ParseInviteCode(host, codeEp, secret);
    // the code's keys (crypto::KeysOfCode, ~80 ms): the probes' proofs, its channel, and the key exchange's auth key
    crypto::CodeKeys keys;
    g_nearby = host.empty(), g_nearbyFound = false;
    auto fail = [&] {
        enet_host_destroy(client);
        m_state = State::Disconnected;
        m_disconnectEvent = true;
    };
    // the Wi-Fi's own network for a server in it (see Start): one without internet is no default network
    bool wifiBound = false;
    auto overWifi = [&] {
        if (!m_wifi.handle) return;
        wifiBound = localnet::Bind(client->socket, m_wifi.handle);
        LOGI("Wi-Fi %s: %s", m_wifi.iface.c_str(), wifiBound ? "соединение идёт через неё" : "привязать соединение не удалось");
    };
    if (g_viaCode) {
        // every address of the host at once, the fastest answer the way (common JoinWay.h, as the PC's)
        LOGI("Код приглашения: хост %s", codeEp.ForLog().c_str());
        keys = crypto::KeysOfCode(codeEp.ip, codeEp.port, secret);
        nat::Way way = nat::FindWay(client, codeEp, keys, m_quit, Utf8ToWide(Cfg().dir + "/zerotier/"));
        addr = way.server, relay = way.relay, verified = way.verified, hostKnown = way.hostKnown, told = way.told;
        g_heardByHost = way.heard && !way.verified;
        g_ztTried = way.ztTried && !way.verified;
        tcp = std::move(way.tcp);
        zt = std::move(way.zt);
        // A direct answer came, however late or lossy the line: the game goes that way as before ZeroTier was built in,
        // and our node (started after 2 s without an answer) stops at once instead of waiting as a fallback
        if (verified) zt.reset();
        if (!verified && !m_quit)
            tracer = std::thread([this, ip = codeEp.ip] { LOGI("The way to the host: %s", nat::TracePath(ip, m_quit).c_str()); });
    } else if (g_nearby) {
        LOGI("Ищем игру рядом: Wi-Fi %s, шлюз %s", m_wifi.handle ? m_wifi.iface.c_str() : "нет",
             m_wifi.gateway ? nat::IpToString(m_wifi.gateway).c_str() : "нет");
        overWifi();
        if (!FindNearby(client, m_wifi, port, addr, m_quit)) {
            LOGW("Игра рядом не найдена");
            return fail();
        }
        g_nearbyFound = true;
        LOGI("Игра рядом: %s:%u", nat::IpToString(addr.host).c_str(), addr.port);
    } else if (enet_address_set_host(&addr, host.c_str()) != 0) {
        LOGE("Не удалось определить адрес сервера \"%s\"", host.c_str());
        return fail();
    } else if (m_wifi.handle && localnet::InSubnetOf(addr.host, m_wifi.iface)) {
        overWifi();
    }
    if (!codeEp.Valid() && !g_nearby) addr.port = port;
    // The way a probe came back from first. TCP when no probe came back (the host took it, so the UDP way is what is
    // shut), and when the direct way does not take the connection within 5 s; then ZeroTier the same way, through its
    // servers most likely (a straight TCP line is the shorter one); the relay so when there is neither (4 s for a host
    // that does not answer probes, an older one). A host that answers probes and none came back: the relay at once.
    auto tcpTaken = [&tcp] { return tcp && tcp->Poll() == 1; };
    auto ztTaken = [&zt] { return zt && zt->Poll() == 1; };
    bool viaTcp = !verified && !Cfg().forceRelay && tcpTaken() && tcp->Open();
    bool viaZt = !verified && !viaTcp && !Cfg().forceRelay && ztTaken() && zt->Open();
    bool useRelay = !viaTcp && !viaZt && relay.host && (Cfg().forceRelay || (hostKnown && !verified));
    uint64_t fallbackAt =
        !viaTcp && !viaZt && !useRelay && (tcp || zt || relay.host) ? GetTickCount64() + (verified ? 5000 : 4000) : 0;
    auto viaRelay = [client] {  // what the connect handshake tells the server (net::kRelayMtu)
        client->mtu = net::kRelayMtu;
        enet_host_bandwidth_limit(client, net::kRelayBandwidth, 0);
    };
    // A phone's line is taken as a relay's from the start: small datagrams and at most 8 KB of the server's unacknowledged
    // on the way. The same end as through a relay (the server silent from its first large send, the world, till the
    // connection fell) came on Wi-Fi beside a PC host, again and again (30.11.2026).
    viaRelay();
    ENetAddress target = viaTcp ? tcp->Local() : viaZt ? zt->Local() : useRelay ? relay : addr;
    // A code's way straight into our Wi-Fi goes over it, as a typed address there does. Left to the default network,
    // the socket follows it: a phone with mobile data on may move its default there, and packets to the host's address
    // in the Wi-Fi then leave by mobile data and reach no one (13.12.2026: a phone beside its PC host sent 674 datagrams
    // in 15 s, the host heard none, while the host's own came; that this was the way, is a guess: the lines below log it)
    if (g_viaCode && !viaTcp && !viaZt && !useRelay && m_wifi.handle && localnet::InSubnetOf(addr.host, m_wifi.iface)) overWifi();
    // the lines of a silent server: where an unbound socket's packets to it would leave now, and whether ours is bound
    auto lineNow = [&] {
        return WifiNow() + Format("; к серверу система ведёт через %s, сокет %s", nat::WayOut(target.host).c_str(),
                                  wifiBound ? "привязан к Wi-Fi" : "по сети по умолчанию");
    };
    ENetPeer* peer = enet_host_connect(client, &target, proto::CH_COUNT, 0);
    if (!peer) {
        enet_host_destroy(client);
        m_state = State::Disconnected;
        m_disconnectEvent = true;
        return;
    }
    // a lossy line (2-6 %) dropped the connection now and then: 15 s before a silent peer counts as gone, 20 s at most
    enet_peer_timeout(peer, 0, 15000, 20000);
    LOGI("Подключение к %s%s...",
         viaTcp || viaZt ? codeEp.ForLog().c_str() : nat::Endpoint{target.host, target.port}.ForLog().c_str(),
         !g_viaCode ? "" : viaTcp ? " (по TCP)" : viaZt ? " (через ZeroTier)" : useRelay ? " (ретранслятор хоста)" : " (по коду)");

    std::vector<Packet> outLocal;
    bool connected = false;  // ENet's connection: the key exchange runs over it, the game only once it is `secure`
    // The connection's key exchange (api/net/Kex.h, protocol 68, as the PC's): our hello goes first, plain; the game's
    // own packets, the Hello with its password the first, only once the server's answer made the channel, sealed both ways
    crypto::KexPair kexPair;
    net::KexHello kexHello;
    crypto::Channel channel;
    bool secure = false;
    uint64_t kexSentAt = 0;
    uint32_t unopened = 0;  // sealed packets that did not open (changed on the way, or not this connection's)
    std::vector<uint8_t> sealed, opened;
    // a failed exchange ends the join with its reason, as the server's own refusal would (Session: S_REJECT)
    auto refuse = [this](const char* reason) {
        Writer w(proto::S_REJECT);
        w.Str(reason);
        w.Str("");
        std::lock_guard<std::mutex> lock(m_inMutex);
        m_in.push_back(Packet{proto::CH_RELIABLE, std::vector<uint8_t>(w.Data(), w.Data() + w.Size())});
    };
    // the connection just before it ended, for the log: ENet resets the peer before it reports the end
    enet_uint32 lastLoss = 0, lastInTransit = 0, lastHeard = 0;
    // The server stops acknowledging: said once, with what still came from it (30.11.2026: connections lost again and
    // again within a minute of the join in one Wi-Fi network, and no log told whether the line was dead both ways,
    // one way, or for the reliable packets alone)
    enet_uint32 gotAtAck = 0, gotBytesAtAck = 0, sentAtAck = 0, quietTold = 0;
    while (!m_quit) {
        if (told && told->Finished()) {  // read by the failure's message, long after: they all answer within 6 s
            g_signalFailed = told->ok == 0;
            told.reset();
        }
        // flush outgoing
        {
            std::lock_guard<std::mutex> lock(m_outMutex);
            outLocal.swap(m_out);
        }
        if (secure) {
            for (auto& p : outLocal) {
                channel.Seal(p.data.data(), p.data.size(), sealed);
                ENetPacket* pkt = net::MakePacket(sealed.data(), sealed.size(), p.channel);
                if (enet_peer_send(peer, p.channel, pkt) != 0) enet_packet_destroy(pkt);
                m_bytesOut += p.data.size();
            }
        }
        outLocal.clear();
        // a server that took the connection and never answered the exchange (no older version: those refuse it)
        if (connected && !secure && kexSentAt && GetTickCount64() - kexSentAt > 10000) {
            kexSentAt = 0;
            LOGW("The server took the connection and did not answer the key exchange in 10 s");
            refuse(TR("сервер не ответил на запрос защищённого соединения", "the server did not answer the secure handshake"));
            enet_peer_disconnect(peer, 0);
        }

        if (!connected && fallbackAt && (GetTickCount64() >= fallbackAt || peer->state == ENET_PEER_STATE_DISCONNECTED)) {
            fallbackAt = 0;
            viaTcp = tcpTaken() && tcp->Open();
            viaZt = !viaTcp && ztTaken() && zt->Open();
            if (viaTcp || viaZt || relay.host) {
                LOGI("Напрямую сервер не отвечает. Подключаемся %s", viaTcp ? "по TCP" : viaZt ? "через ZeroTier" : "через ретранслятор");
                enet_peer_reset(peer);
                viaRelay();
                target = viaTcp ? tcp->Local() : viaZt ? zt->Local() : relay;
                peer = enet_host_connect(client, &target, proto::CH_COUNT, 0);
                if (!peer) break;
                enet_peer_timeout(peer, 0, 15000, 20000);
            }
        }

        ENetEvent ev;
        int rc = enet_host_service(client, &ev, 2);
        while (rc > 0) {
            switch (ev.type) {
                case ENET_EVENT_TYPE_CONNECT: {
                    connected = true;
                    // the key exchange's first half; the game learns of the connection with the second (S_KEX)
                    kexPair = crypto::NewKexPair();
                    kexHello = net::NewKexHello(kexPair, g_viaCode);
                    Writer kw(proto::C_HELLO);
                    kexHello.Write(kw);
                    ENetPacket* kp = net::MakePacket(kw.Data(), kw.Size(), proto::CH_RELIABLE);
                    if (enet_peer_send(peer, proto::CH_RELIABLE, kp) != 0) enet_packet_destroy(kp);
                    kexSentAt = GetTickCount64();
                    LOGI("Соединение с сервером установлено (MTU %u%s); память: %s", peer->mtu,
                         viaTcp ? ", по TCP" : viaZt ? ", через ZeroTier" : "", exits::Memory().c_str());
                    if (viaZt) LOGI("ZeroTier: the host's node is reached %s", zt->WayToHost().c_str());
                    if (!viaTcp) tcp.reset();  // the direct way took it: the host's TCP end is let go
                    if (!viaZt) zt.reset();    // and our ZeroTier node stops
                    break;
                }
                case ENET_EVENT_TYPE_DISCONNECT:
                    if (!connected && fallbackAt && (tcpTaken() || ztTaken() || relay.host)) {
                        fallbackAt = 1;  // the direct attempt gave up: switch to TCP, ZeroTier or the relay above
                        break;
                    }
                    // a join by code that failed: the interface our packets to the host leave through (a VPN's own
                    // when it carries them), for its log (08.12.2026)
                    if (!connected && g_viaCode)
                        LOGI("This phone: packets to the host leave through %s; IPv6 here: %s", nat::WayOut(codeEp.ip).c_str(),
                             nat::HasGlobalIpv6() ? "yes" : "no");
                    m_byeData = ev.data;  // a server that stops says so (proto::kByeServerStops)
                    LOGW("Соединение с сервером %s", connected ? "потеряно" : "не установлено");
                    if (connected)
                        LOGI("Перед разрывом: пинг %u мс, потери %.1f%%, без подтверждения %u байт, сервер молчал %u мс, код %u; "
                             "за время молчания пришло %u датаграмм (%u байт), ушло %u; Wi-Fi: %s; память: %s",
                             m_rtt.load(), lastLoss * 100.0 / (double)ENET_PEER_PACKET_LOSS_SCALE, lastInTransit,
                             enet_time_get() - lastHeard, ev.data, client->totalReceivedPackets - gotAtAck,
                             client->totalReceivedData - gotBytesAtAck, client->totalSentPackets - sentAtAck,
                             lineNow().c_str(), exits::Memory().c_str());
                    connected = false;
                    m_state = State::Disconnected;
                    m_disconnectEvent = true;
                    m_quit = true;
                    break;
                case ENET_EVENT_TYPE_RECEIVE: {
                    m_bytesIn += ev.packet->dataLength;
                    const uint8_t* data = ev.packet->data;
                    size_t size = ev.packet->dataLength;
                    Packet p{ev.channelID, {}};
                    if (!secure) {
                        // before the exchange's end: its answer, or the server's refusal (another version, a wrong
                        // password three times), plain as an older server sends it; nothing else
                        uint8_t id = size ? data[0] : 0;
                        if (id == proto::S_KEX) {
                            net::KexReply reply;
                            Reader kr(data + 1, size - 1);
                            bool ok = reply.Read(kr) &&
                                      net::ClientFinish(kexPair, kexHello, reply, g_viaCode ? keys.auth : nullptr, channel);
                            memset(kexPair.priv, 0, sizeof(kexPair.priv));
                            enet_packet_destroy(ev.packet);
                            if (ok) {
                                secure = true;
                                m_state = State::Connected;
                                m_connectEvent = true;
                                LOGI("Связь с сервером защищена%s", g_viaCode ? ": сервер подтвердил код приглашения" : " (вход по адресу, без кода)");
                            } else {
                                LOGW("The server did not prove the invite code in the key exchange");
                                refuse(TR("сервер не подтвердил код приглашения. Код устарел, потому что хост создал игру заново, или это "
                                          "чужой сервер",
                                          "the server did not confirm the invite code. The code is old because the host created the game "
                                          "again, or this is someone else's server"));
                                enet_peer_disconnect(peer, 0);
                            }
                            break;
                        }
                        if (id == proto::S_REJECT || id == proto::S_KICKED) p.data.assign(data, data + size);
                        enet_packet_destroy(ev.packet);
                        if (p.data.empty()) break;
                    } else {
                        bool ok = channel.Open(data, size, opened);
                        enet_packet_destroy(ev.packet);
                        if (!ok) {
                            if (++unopened <= 3 || unopened % 100 == 0) LOGW("A sealed packet from the server did not open (%u so far)", unopened);
                            break;
                        }
                        p.data.swap(opened);
                    }
                    std::lock_guard<std::mutex> lock(m_inMutex);
                    // a game that stands (a long load, a hang, alt-tab without run_in_background) piled up every state
                    // and applied them all at once, stale: past a few thousand only the reliable ones are kept
                    if (m_in.size() > 4000 && (p.channel == proto::CH_STATE || p.channel == proto::CH_VOICE)) break;
                    m_in.push_back(std::move(p));
                    break;
                }
                default:
                    break;
            }
            if (m_quit) break;
            rc = enet_host_check_events(client, &ev);
        }
        if (connected) {
            m_rtt = peer->roundTripTime;
            lastLoss = peer->packetLoss;
            lastInTransit = peer->reliableDataInTransit;
            lastHeard = peer->lastReceiveTime;
            enet_uint32 quiet = lastHeard ? enet_time_get() - lastHeard : 0;
            if (quiet < 1000) {
                if (quietTold) LOGI("Сервер снова подтверждает пакеты (молчал %u мс)", quietTold);
                quietTold = 0;
                gotAtAck = client->totalReceivedPackets, gotBytesAtAck = client->totalReceivedData, sentAtAck = client->totalSentPackets;
            } else if (quiet > 3000 && quiet < 0x80000000u) {
                if (!quietTold)
                    LOGW("Сервер %u мс не подтверждает наши пакеты: за это время от него пришло %u датаграмм (%u байт), ушло %u; "
                         "пинг %u мс, дроссель %u из 32, потери %.1f%%, без подтверждения %u байт; Wi-Fi: %s",
                         quiet, client->totalReceivedPackets - gotAtAck, client->totalReceivedData - gotBytesAtAck,
                         client->totalSentPackets - sentAtAck, peer->roundTripTime, peer->packetThrottle,
                         lastLoss * 100.0 / (double)ENET_PEER_PACKET_LOSS_SCALE, lastInTransit, lineNow().c_str());
                quietTold = quiet;
            }
        }
    }

    if (connected) {
        // what the game queued last goes first (the partner's profile on leaving): enet_peer_disconnect drops the
        // queues, enet_peer_disconnect_later sends them and then disconnects
        {
            std::lock_guard<std::mutex> lock(m_outMutex);
            outLocal.swap(m_out);
        }
        for (auto& p : outLocal) {
            if (!secure) break;
            channel.Seal(p.data.data(), p.data.size(), sealed);
            ENetPacket* pkt = net::MakePacket(sealed.data(), sealed.size(), p.channel);
            if (enet_peer_send(peer, p.channel, pkt) != 0) enet_packet_destroy(pkt);
        }
        outLocal.clear();
        // graceful quit: data = 1 tells the server it was not a timeout
        enet_peer_disconnect_later(peer, proto::kByeLeaving);
        ENetEvent ev;
        uint64_t deadline = GetTickCount64() + 1000;
        while (GetTickCount64() < deadline && enet_host_service(client, &ev, 50) >= 0) {
            if (ev.type == ENET_EVENT_TYPE_RECEIVE) enet_packet_destroy(ev.packet);
            if (ev.type == ENET_EVENT_TYPE_DISCONNECT) break;
        }
        enet_peer_reset(peer);
    }
    enet_host_destroy(client);
    if (m_state != State::Disconnected) {
        m_state = State::Disconnected;
    }
}

}  // namespace coop
