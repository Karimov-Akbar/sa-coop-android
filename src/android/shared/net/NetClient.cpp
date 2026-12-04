#include "shared/net/NetClient.h"

#include <arpa/inet.h>
#include <enet/enet.h>

#include <algorithm>
#include <string>
#include <vector>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/api/net/Net.h"
#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"  // GetTickCount64, Windows' own on the PC
#include "shared/config/Config.h"
#include "shared/platform/exits/Exits.h"

namespace coop {

namespace {
// joining by invite code: STUN answers and the host's punch packets come to our ENet socket
uint8_t g_stunTx[12];
nat::Endpoint g_mapped;
std::atomic<bool> g_stunWaiting{false};
ENetAddress g_lanServer{};  // answer to the LAN discovery
std::atomic<bool> g_signalFailed{false};  // the invite code's channel (ntfy.sh) did not take our address
std::atomic<bool> g_viaCode{false};       // the last connection went by an invite code
std::atomic<bool> g_nearby{false}, g_nearbyFound{false};  // the last one looked for a server nearby, and found one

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
    if (!nat::IsStunPacket(d, n)) return 0;
    nat::Endpoint ep;
    if (g_stunWaiting && nat::ParseStunResponse(d, n, g_stunTx, ep)) {
        g_mapped = ep;
        g_stunWaiting = false;
    }
    return 1;
}

// Tells the host (through the signalling channel) where our socket is seen from the internet, so it can
// open its NAT for us, and opens ours towards it. A host with UPnP is reachable without this.
// The host's TURN relay (if it runs one) is announced on the same channel: "RELAY ip:port".
ENetAddress FindRelay(uint64_t secret) {
    ENetAddress relay{};
    nat::HttpResponse r =
        nat::HttpRequest("GET", std::string(nat::kDefaultSignalUrl) + "/" + nat::SignalTopic(secret) + "/json?poll=1&since=all");
    for (size_t at = 0; r.status == 200 && (at = r.body.find("\"message\":\"RELAY ", at)) != std::string::npos; ++at) {
        size_t start = at + 17, end = r.body.find('"', start);
        nat::Endpoint ep;
        if (end != std::string::npos && nat::Endpoint::Parse(r.body.substr(start, end - start), ep)) relay = {ep.ip, ep.port};
    }
    return relay;
}

// quit: the game's thread waits for this one in Stop(), and "Cancel" held the game still for all of it: five STUN servers
// 1.5 s each, then two requests to the signalling server of 6 s a phase when it does not answer. Between the steps it
// ends now; a request already going is waited out.
void PrepareNat(ENetHost* client, ENetAddress& server, ENetAddress& relay, uint64_t secret, const std::atomic<bool>& quit) {
    client->intercept = &Intercept;
    g_mapped = {};
    g_signalFailed = false;
    for (const std::string& s : nat::StunServers()) {
        if (quit) return;
        size_t colon = s.rfind(':');
        ENetAddress stun{};
        if (enet_address_set_host(&stun, s.substr(0, colon).c_str()) != 0) continue;
        stun.port = (enet_uint16)atoi(s.c_str() + colon + 1);
        uint8_t req[20];
        nat::BuildStunRequest(req, g_stunTx);
        g_stunWaiting = true;
        ENetBuffer buf = net::Buffer(sizeof(req), req);
        enet_socket_send(client->socket, &stun, &buf, 1);
        ENetEvent ev;
        for (int i = 0; i < 30 && g_stunWaiting && !quit; ++i) enet_host_service(client, &ev, 50);
        if (g_mapped.Valid()) break;
    }
    g_stunWaiting = false;
    if (quit) return;
    if (g_mapped.Valid()) {
        bool ok = nat::SignalPublish(nat::kDefaultSignalUrl, nat::SignalTopic(secret), "PUNCH " + g_mapped.ToString());
        g_signalFailed = !ok;
        // addresses in the log without their last two numbers: players post it when something fails
        LOGI("Наш внешний адрес: %s. Хост %s", g_mapped.ForLog().c_str(), ok ? "оповещён" : "не оповещён (нет связи с ntfy)");
        if (ok && !quit) relay = FindRelay(secret);  // the host allows our address on its relay when it gets the message
        if (relay.host) LOGI("У хоста есть ретранслятор: %s", nat::Endpoint{relay.host, relay.port}.ForLog().c_str());
    } else {
        LOGW("Внешний адрес не определён (STUN недоступен). Подключаемся напрямую");
    }
    if (g_mapped.Valid() && g_mapped.ip == server.host) {
        // The same public address as the host: most NATs cannot loop back, look for it in our network. Asked once and
        // waited for a second, the one broadcast was often lost on Wi-Fi (nothing sends it again): the join went by
        // the router's outer address then, and that connection fell within 5 to 20 s, time after time (30.11.2026:
        // eight losses in seven minutes, none in the one run that found the host here). Asked every 200 ms for 2 s,
        // to all of the network and to our own /24 (some routers pass only the second).
        g_lanServer = {};
        enet_socket_set_option(client->socket, ENET_SOCKOPT_BROADCAST, 1);
        ENetBuffer disc = net::Buffer(sizeof(nat::kDiscoverMagic) - 1, nat::kDiscoverMagic);
        uint32_t own = nat::LocalIp();
        ENetEvent ev;
        for (int round = 0; round < 10 && !g_lanServer.host && !quit; ++round) {
            for (enet_uint16 port : {(enet_uint16)7788, server.port}) {
                ENetAddress bc{ENET_HOST_BROADCAST, port};
                enet_socket_send(client->socket, &bc, &disc, 1);
                if (own) {
                    ENetAddress subnet{own | htonl(0xFF), port};
                    enet_socket_send(client->socket, &subnet, &disc, 1);
                }
            }
            for (int i = 0; i < 4 && !g_lanServer.host && !quit; ++i) enet_host_service(client, &ev, 50);
        }
        if (g_lanServer.host) {
            char ip[64];
            enet_address_get_host_ip(&g_lanServer, ip, sizeof(ip));
            LOGI("Хост найден в локальной сети: %s:%u", ip, g_lanServer.port);
            server = g_lanServer;
            return;
        }
        LOGW("Хост с нашим внешним адресом в локальной сети не ответил. Идём через внешний адрес");
    }
    ENetBuffer punch = net::Buffer(sizeof(nat::kPunchMagic) - 1, nat::kPunchMagic);
    for (int i = 0; i < 3; ++i) enet_socket_send(client->socket, &server, &punch, 1);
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
    // Not for an invite code nor the loopback of our own server: those take the default network, as before.
    in_addr typed{};
    bool local = host.empty() || (inet_pton(AF_INET, host.c_str(), &typed) == 1 && nat::IsPrivateIp(typed.s_addr) &&
                                  (ntohl(typed.s_addr) >> 24) != 127);
    m_wifi = local ? localnet::FindWifi() : localnet::Wifi{};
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
    g_viaCode = nat::ParseInviteCode(host, codeEp, secret);
    g_nearby = host.empty(), g_nearbyFound = false;
    auto fail = [&] {
        enet_host_destroy(client);
        m_state = State::Disconnected;
        m_disconnectEvent = true;
    };
    // the Wi-Fi's own network for a server in it (see Start): one without internet is no default network
    auto overWifi = [&] {
        if (!m_wifi.handle) return;
        bool bound = localnet::Bind(client->socket, m_wifi.handle);
        LOGI("Wi-Fi %s: %s", m_wifi.iface.c_str(), bound ? "соединение идёт через неё" : "привязать соединение не удалось");
    };
    if (g_viaCode) {
        addr.host = codeEp.ip;
        addr.port = codeEp.port;
        LOGI("Код приглашения: хост %s", codeEp.ForLog().c_str());
        PrepareNat(client, addr, relay, secret, m_quit);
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
    // direct (or punched) first; the relay when that does not answer within 4 s
    bool useRelay = relay.host && Cfg().forceRelay;
    uint64_t relayAt = relay.host && !useRelay ? GetTickCount64() + 4000 : 0;
    auto viaRelay = [client] {  // what the connect handshake tells the server (net::kRelayMtu)
        client->mtu = net::kRelayMtu;
        enet_host_bandwidth_limit(client, net::kRelayBandwidth, 0);
    };
    // A phone's line is taken as a relay's from the start: small datagrams and at most 8 KB of the server's unacknowledged
    // on the way. The same end as through a relay (the server silent from its first large send, the world, till the
    // connection fell) came on Wi-Fi beside a PC host, again and again (30.11.2026).
    viaRelay();
    ENetPeer* peer = enet_host_connect(client, useRelay ? &relay : &addr, proto::CH_COUNT, 0);
    if (!peer) {
        enet_host_destroy(client);
        m_state = State::Disconnected;
        m_disconnectEvent = true;
        return;
    }
    // a lossy line (2-6 %) dropped the connection now and then: 15 s before a silent peer counts as gone, 20 s at most
    enet_peer_timeout(peer, 0, 15000, 20000);
    LOGI("Подключение к %s:%u...", g_viaCode ? "хосту по коду" : g_nearby ? nat::IpToString(addr.host).c_str() : nat::IpForLog(host).c_str(),
         addr.port);

    std::vector<Packet> outLocal;
    bool connected = false;
    // the connection just before it ended, for the log: ENet resets the peer before it reports the end
    enet_uint32 lastLoss = 0, lastInTransit = 0, lastHeard = 0;
    // The server stops acknowledging: said once, with what still came from it (30.11.2026: connections lost again and
    // again within a minute of the join in one Wi-Fi network, and no log told whether the line was dead both ways,
    // one way, or for the reliable packets alone)
    enet_uint32 gotAtAck = 0, gotBytesAtAck = 0, sentAtAck = 0, quietTold = 0;
    while (!m_quit) {
        // flush outgoing
        {
            std::lock_guard<std::mutex> lock(m_outMutex);
            outLocal.swap(m_out);
        }
        if (connected) {
            for (auto& p : outLocal) {
                ENetPacket* pkt = net::MakePacket(p.data.data(), p.data.size(), p.channel);
                if (enet_peer_send(peer, p.channel, pkt) != 0) enet_packet_destroy(pkt);
                m_bytesOut += p.data.size();
            }
        }
        outLocal.clear();

        if (!connected && relayAt && (GetTickCount64() >= relayAt || peer->state == ENET_PEER_STATE_DISCONNECTED)) {
            LOGI("Напрямую сервер не отвечает. Подключаемся через ретранслятор");
            enet_peer_reset(peer);
            viaRelay();
            peer = enet_host_connect(client, &relay, proto::CH_COUNT, 0);
            relayAt = 0;
            if (!peer) break;
            enet_peer_timeout(peer, 0, 15000, 20000);
        }

        ENetEvent ev;
        int rc = enet_host_service(client, &ev, 2);
        while (rc > 0) {
            switch (ev.type) {
                case ENET_EVENT_TYPE_CONNECT:
                    connected = true;
                    m_state = State::Connected;
                    m_connectEvent = true;
                    LOGI("Соединение с сервером установлено (MTU %u); память: %s", peer->mtu, exits::Memory().c_str());
                    break;
                case ENET_EVENT_TYPE_DISCONNECT:
                    if (!connected && relayAt) {
                        relayAt = 1;  // the direct attempt gave up: switch to the relay above
                        break;
                    }
                    LOGW("Соединение с сервером %s", connected ? "потеряно" : "не установлено");
                    if (connected)
                        LOGI("Перед разрывом: пинг %u мс, потери %.1f%%, без подтверждения %u байт, сервер молчал %u мс, код %u; "
                             "за время молчания пришло %u датаграмм (%u байт), ушло %u; Wi-Fi: %s; память: %s",
                             m_rtt.load(), lastLoss * 100.0 / (double)ENET_PEER_PACKET_LOSS_SCALE, lastInTransit,
                             enet_time_get() - lastHeard, ev.data, client->totalReceivedPackets - gotAtAck,
                             client->totalReceivedData - gotBytesAtAck, client->totalSentPackets - sentAtAck,
                             WifiNow().c_str(), exits::Memory().c_str());
                    connected = false;
                    m_state = State::Disconnected;
                    m_disconnectEvent = true;
                    m_quit = true;
                    break;
                case ENET_EVENT_TYPE_RECEIVE: {
                    m_bytesIn += ev.packet->dataLength;
                    Packet p{ev.channelID, std::vector<uint8_t>(ev.packet->data, ev.packet->data + ev.packet->dataLength)};
                    enet_packet_destroy(ev.packet);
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
                         lastLoss * 100.0 / (double)ENET_PEER_PACKET_LOSS_SCALE, lastInTransit, WifiNow().c_str());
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
            ENetPacket* pkt = net::MakePacket(p.data.data(), p.data.size(), p.channel);
            if (enet_peer_send(peer, p.channel, pkt) != 0) enet_packet_destroy(pkt);
        }
        outLocal.clear();
        // graceful quit: data = 1 tells the server it was not a timeout
        enet_peer_disconnect_later(peer, 1);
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
