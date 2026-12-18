#include "common/api/nat-traversal/TcpWay.h"

// The phone's copy of the PC's file: POSIX sockets in place of Winsock, the rest as there
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"

namespace coop::nat {

void TcpFrame(std::string& out, const uint8_t* data, size_t len) {
    out.push_back((char)(len & 0xFF));
    out.push_back((char)(len >> 8));
    out.append((const char*)data, len);
}

bool TcpUnframe(std::string& in, std::vector<std::string>& out) {
    size_t at = 0;
    while (in.size() - at >= 2) {
        size_t len = (size_t)(uint8_t)in[at] | (size_t)(uint8_t)in[at + 1] << 8;
        if (len == 0 || len > kTcpMaxDatagram) return false;
        if (in.size() - at - 2 < len) break;
        out.emplace_back(in, at + 2, len);
        at += 2 + len;
    }
    in.erase(0, at);
    return true;
}

namespace {
void NonBlocking(int s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK); }
bool Later(int err) { return err == EWOULDBLOCK || err == EAGAIN || err == EINTR; }
}  // namespace

TcpTunnel::~TcpTunnel() {
    m_quit = true;
    if (m_thread.joinable()) m_thread.join();
    if (m_tcp != ENET_SOCKET_NULL) close(m_tcp);
    if (m_udp != ENET_SOCKET_NULL) close(m_udp);
}

bool TcpTunnel::Begin(const Endpoint& host, const crypto::CodeKeys& keys) {
    m_startMs = NowMs();
    m_tcp = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (m_tcp < 0) {
        m_tcp = ENET_SOCKET_NULL;
        m_state = -1, m_why = "no socket";
        return false;
    }
    NonBlocking(m_tcp);
    int on = 1;  // datagrams go at once: they are a game's
    setsockopt(m_tcp, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = host.ip;
    to.sin_port = htons(host.port);
    if (connect(m_tcp, (sockaddr*)&to, sizeof(to)) != 0 && errno != EINPROGRESS) {
        m_state = -1, m_why = Format("error %d", errno);
        return false;
    }
    memcpy(m_key, keys.probe, sizeof(m_key));
    crypto::Random(m_nonce, sizeof(m_nonce));
    uint8_t proof[crypto::kMacLen];
    crypto::Proof(m_key, 'P', m_nonce, proof);
    m_hello.assign(kTcpHello, sizeof(kTcpHello) - 1);
    m_hello.append((const char*)m_nonce, sizeof(m_nonce));
    m_hello.append((const char*)proof, sizeof(proof));
    return true;
}

int TcpTunnel::Poll() {
    if (m_state != 0) return m_state;
    auto fail = [this](std::string why) {
        m_why = std::move(why);
        return m_state = -1;
    };
    if (!m_connected) {
        pollfd p{m_tcp, POLLOUT, 0};
        if (poll(&p, 1, 0) > 0) {
            int err = 0;
            socklen_t len = sizeof(err);
            getsockopt(m_tcp, SOL_SOCKET, SO_ERROR, &err, &len);
            if (err) return fail(err == ECONNREFUSED ? "refused: nothing takes connections there" : Format("error %d", err));
            m_connected = (p.revents & POLLOUT) != 0;
        }
    }
    if (m_connected && !m_hello.empty()) {
        ssize_t n = send(m_tcp, m_hello.data(), m_hello.size(), MSG_NOSIGNAL);
        if (n > 0) m_hello.erase(0, (size_t)n);
        else if (!Later(errno)) return fail("closed at once");
    }
    if (m_connected) {
        char buf[256];
        ssize_t n = recv(m_tcp, buf, sizeof(buf), 0);
        if (n == 0) return fail("closed without a word: an older server, or another code's");
        if (n < 0 && !Later(errno)) return fail(Format("error %d", errno));
        if (n > 0) m_rx.append(buf, (size_t)n);
        if (m_rx.size() >= kTcpWelcomeLen) {
            constexpr size_t magic = sizeof(kTcpWelcome) - 1;
            if (memcmp(m_rx.data(), kTcpWelcome, magic) != 0) return fail("another program answers there");
            if (!crypto::ProofValid(m_key, 'A', m_nonce, (const uint8_t*)m_rx.data() + magic))
                return fail("a server answers there without the code's proof");
            m_rx.erase(0, kTcpWelcomeLen);  // anything after it is datagrams already: Pump() takes them
            return m_state = 1;
        }
    }
    if (NowMs() - m_startMs > 6000) return fail(m_connected ? "connected, but no answer to the hello in 6 s" : "no answer in 6 s");
    return 0;
}

bool TcpTunnel::Open() {
    if (m_state != 1) return false;
    if (m_thread.joinable()) return true;
    m_udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (m_udp < 0) {
        m_udp = ENET_SOCKET_NULL;
        return false;
    }
    sockaddr_in me{};
    me.sin_family = AF_INET;
    me.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(me);
    if (bind(m_udp, (sockaddr*)&me, sizeof(me)) != 0 || getsockname(m_udp, (sockaddr*)&me, &len) != 0) {
        close(m_udp);
        m_udp = ENET_SOCKET_NULL;
        return false;
    }
    NonBlocking(m_udp);
    m_local.host = me.sin_addr.s_addr;
    m_local.port = ntohs(me.sin_port);
    m_thread = std::thread(&TcpTunnel::Pump, this);
    return true;
}

void TcpTunnel::Pump() {
    std::string in = std::move(m_rx), out, why = "closed by the host";
    std::vector<std::string> got;
    sockaddr_in game{};  // ENet's socket: the first that sends here
    bool gameKnown = false;
    char buf[8192];
    while (!m_quit) {
        pollfd p[2] = {{m_udp, POLLIN, 0}, {m_tcp, (short)(POLLIN | (out.empty() ? 0 : POLLOUT)), 0}};
        if (poll(p, 2, 20) < 0 && errno != EINTR) {
            why = Format("error %d", errno);
            break;
        }
        if (p[0].revents & POLLIN)
            for (;;) {  // every datagram ENet left meanwhile
                sockaddr_in from{};
                socklen_t fromLen = sizeof(from);
                ssize_t n = recvfrom(m_udp, buf, sizeof(buf), 0, (sockaddr*)&from, &fromLen);
                if (n <= 0) break;
                if (!gameKnown) game = from, gameKnown = true;
                if (from.sin_addr.s_addr != game.sin_addr.s_addr || from.sin_port != game.sin_port) continue;
                if (out.size() < kTcpMaxQueued) TcpFrame(out, (const uint8_t*)buf, (size_t)n);
            }
        if (p[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t n = recv(m_tcp, buf, sizeof(buf), 0);
            if (n == 0 || (n < 0 && !Later(errno))) break;
            if (n > 0) {
                in.append(buf, (size_t)n);
                if (!TcpUnframe(in, got)) {
                    why = "a broken stream";
                    break;
                }
                for (const std::string& d : got)
                    if (gameKnown) sendto(m_udp, d.data(), d.size(), 0, (sockaddr*)&game, sizeof(game));
                got.clear();
            }
        }
        if (!out.empty()) {
            ssize_t n = send(m_tcp, out.data(), out.size(), MSG_NOSIGNAL);
            if (n > 0) out.erase(0, (size_t)n);
            else if (!Later(errno)) break;
        }
    }
    if (!m_quit) LOGI("The TCP way to the host ended: %s", why.c_str());
    m_closed = true;
}

}  // namespace coop::nat
