#include "shared/api/tcp-gate/TcpGate.h"

// The phone's copy of the PC's file: POSIX sockets and poll() in place of Winsock and select(), the rest as there
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

#include "common/api/nat-traversal/TcpWay.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"

namespace coop::server {

uint32_t LoopbackOf(uint32_t ipNet) {
    uint32_t h = ntohl(ipNet) * 2654435761u;
    return htonl(0x7F000000u | (1 + (h >> 24) % 254) << 16 | ((h >> 8) & 0xFF) << 8 | (1 + (h & 0xFF) % 254));
}

namespace {
// Connections at once: still saying hello (a port scanner holds one 5 s at most), and taken ones; from one address
constexpr size_t kMaxConns = 16, kMaxWelcomed = 8, kMaxPerAddress = 4;

void NonBlocking(int s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK); }
bool Later(int err) { return err == EWOULDBLOCK || err == EAGAIN || err == EINTR; }
}  // namespace

bool TcpGate::Start(uint16_t gamePort, const nat::CodeKeyBox* keys) {
    m_port = gamePort, m_keys = keys;
    m_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (m_listen < 0) return false;
    // Linux gives a port to a second listener only with SO_REUSEPORT on both (Windows needed SO_EXCLUSIVEADDRUSE): not
    // set, so nobody else's listener takes our friends
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(gamePort);
    if (bind(m_listen, (sockaddr*)&a, sizeof(a)) != 0 || listen(m_listen, 8) != 0) {
        close(m_listen);
        m_listen = -1;
        return false;
    }
    NonBlocking(m_listen);
    m_quit = false;
    m_thread = std::thread(&TcpGate::Thread, this);
    return true;
}

void TcpGate::Stop() {
    m_quit = true;
    if (m_thread.joinable()) m_thread.join();
    if (m_listen >= 0) close(m_listen);
    m_listen = -1;
}

bool TcpGate::FriendAt(uint32_t ip, uint16_t port, nat::Endpoint& from) {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_friends.find((uint64_t)ip << 16 | port);
    if (it == m_friends.end()) return false;
    from = it->second;
    return true;
}

void TcpGate::Accept(uint64_t now) {
    sockaddr_in from{};
    socklen_t len = sizeof(from);
    int s = accept(m_listen, (sockaddr*)&from, &len);
    if (s < 0) return;
    size_t same = std::count_if(m_conns.begin(), m_conns.end(), [&](const Conn& c) { return c.from.ip == from.sin_addr.s_addr; });
    if (m_conns.size() >= kMaxConns || same >= kMaxPerAddress) {
        close(s);
        return;
    }
    NonBlocking(s);
    int on = 1;  // datagrams go at once: they are a game's
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    Conn c;
    c.tcp = s;
    c.from = {from.sin_addr.s_addr, ntohs(from.sin_port)};
    c.openedMs = c.heardMs = now;
    m_conns.push_back(std::move(c));
}

bool TcpGate::Welcome(Conn& c, const uint8_t proof[crypto::kMacLen]) {
    c.udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (c.udp < 0) return false;
    sockaddr_in me{};
    me.sin_family = AF_INET;
    me.sin_addr.s_addr = LoopbackOf(c.from.ip);
    if (bind(c.udp, (sockaddr*)&me, sizeof(me)) != 0) {
        me.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // not seen to happen: the friend is then counted as the relay's are
        if (bind(c.udp, (sockaddr*)&me, sizeof(me)) != 0) return false;
    }
    socklen_t len = sizeof(me);
    getsockname(c.udp, (sockaddr*)&me, &len);
    sockaddr_in game{};
    game.sin_family = AF_INET;
    game.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    game.sin_port = htons(m_port);
    if (connect(c.udp, (sockaddr*)&game, sizeof(game)) != 0) return false;
    NonBlocking(c.udp);
    c.key = (uint64_t)me.sin_addr.s_addr << 16 | ntohs(me.sin_port);
    c.out.append(nat::kTcpWelcome, sizeof(nat::kTcpWelcome) - 1);
    c.out.append((const char*)proof, crypto::kMacLen);
    c.welcomed = true;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_friends[c.key] = c.from;
    return true;
}

void TcpGate::Close(Conn& c, const char* why) {
    // every joiner opens one beside its UDP probes and lets it go when UDP takes it: only one ENet used goes to the log
    if (why && c.welcomed && c.fromCount)
        LOGI("TCP: соединение с %s закрыто (%s): %llu с, датаграмм ему %u, от него %u", nat::IpForLog(c.from.ip).c_str(), why,
             (unsigned long long)((NowMs() - c.openedMs) / 1000), c.toCount, c.fromCount);
    close(c.tcp);
    if (c.udp >= 0) close(c.udp);
    c.tcp = c.udp = -1;
    if (c.welcomed) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_friends.erase(c.key);
    }
}

void TcpGate::Serve(Conn& c, bool readable, bool fromGame, uint64_t now) {
    char buf[8192];
    if (readable) {
        ssize_t n = recv(c.tcp, buf, sizeof(buf), 0);
        if (n == 0 || (n < 0 && !Later(errno))) return Close(c, "the friend closed it");
        if (n > 0) {
            c.heardMs = now;
            c.in.append(buf, (size_t)n);
            if (!c.welcomed && c.in.size() >= nat::kTcpHelloLen) {
                // Only the code's proof is let in, silently: nobody learns there is a server here without the code
                constexpr size_t magic = sizeof(nat::kTcpHello) - 1;
                const uint8_t* nonce = (const uint8_t*)c.in.data() + magic;
                crypto::CodeKeys keys;
                size_t taken = std::count_if(m_conns.begin(), m_conns.end(), [](const Conn& o) { return o.welcomed; });
                if (memcmp(c.in.data(), nat::kTcpHello, magic) != 0 || !m_keys->Get(keys) ||
                    !crypto::ProofValid(keys.probe, 'P', nonce, nonce + crypto::kNonceLen) || taken >= kMaxWelcomed)
                    return Close(c, nullptr);
                uint8_t proof[crypto::kMacLen];
                crypto::Proof(keys.probe, 'A', nonce, proof);
                if (!Welcome(c, proof)) return Close(c, "no socket for it");
                c.in.erase(0, nat::kTcpHelloLen);
            }
            if (c.welcomed) {
                std::vector<std::string> got;
                if (!nat::TcpUnframe(c.in, got)) return Close(c, "a broken stream");
                for (const std::string& d : got) send(c.udp, d.data(), d.size(), 0);
                if (!c.fromCount && !got.empty()) LOGI("TCP: %s подключается по TCP", nat::IpForLog(c.from.ip).c_str());
                c.fromCount += (uint32_t)got.size();
            }
        }
    }
    if (fromGame)
        for (;;) {  // every datagram the server sent meanwhile
            ssize_t n = recv(c.udp, buf, sizeof(buf), 0);
            if (n <= 0) break;
            if (c.out.size() < nat::kTcpMaxQueued) nat::TcpFrame(c.out, (const uint8_t*)buf, (size_t)n);
            ++c.toCount;
        }
    if (!c.out.empty()) {
        ssize_t n = send(c.tcp, c.out.data(), c.out.size(), MSG_NOSIGNAL);
        if (n > 0) c.out.erase(0, (size_t)n);
        else if (!Later(errno)) return Close(c, "the friend closed it");
    }
    if (!c.welcomed && now - c.openedMs > 5000) return Close(c, nullptr);
    // ENet says something every second: a minute of silence is a friend gone without a word
    if (c.welcomed && now - c.heardMs > 60000) return Close(c, "silent for a minute");
}

void TcpGate::Thread() {
    std::vector<pollfd> fds;
    while (!m_quit) {
        // the listener first, then each connection's TCP end and its socket towards the game
        fds.assign(1, pollfd{m_listen, POLLIN, 0});
        for (const Conn& c : m_conns) {
            fds.push_back({c.tcp, (short)(POLLIN | (c.out.empty() ? 0 : POLLOUT)), 0});
            fds.push_back({c.udp, POLLIN, 0});  // -1 until welcomed: poll() skips it
        }
        int ready = poll(fds.data(), (nfds_t)fds.size(), 20);
        if (ready < 0 && errno != EINTR) Sleep(20);  // not seen to happen: no loop at full speed meanwhile
        uint64_t now = NowMs();
        for (size_t i = 0; i < m_conns.size(); ++i) {
            const pollfd& t = fds[1 + 2 * i];
            const pollfd& u = fds[2 + 2 * i];
            Serve(m_conns[i], ready > 0 && (t.revents & (POLLIN | POLLHUP | POLLERR)),
                  ready > 0 && m_conns[i].udp >= 0 && (u.revents & POLLIN), now);
        }
        std::erase_if(m_conns, [](const Conn& c) { return c.tcp < 0; });
        if (ready > 0 && (fds[0].revents & POLLIN)) Accept(now);
    }
    for (Conn& c : m_conns) Close(c, "the server stops");
    m_conns.clear();
}

}  // namespace coop::server
