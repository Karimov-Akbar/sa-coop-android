#include "common/api/nat-traversal/TracePath.h"

// The phone's own: the PC's file asks Windows' ICMP service (IcmpSendEcho) and its adapters' list
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <linux/errqueue.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/ip_icmp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/lib/util/Util.h"

namespace coop::nat {

// A ping socket, which Android gives an app without rights (net.ipv4.ping_group_range): the kernel fills the echo's
// identifier and sum. A router's "time exceeded" comes on the socket's error queue (IP_RECVERR) with its address.
std::string TracePath(uint32_t ipNet, const std::atomic<bool>& quit) {
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
    if (s < 0) return Format("(no ICMP here, error %d)", errno);
    int on = 1;
    setsockopt(s, IPPROTO_IP, IP_RECVERR, &on, sizeof(on));
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = ipNet;
    std::string hops, end = "the address itself did not answer";
    for (int ttl = 1, silent = 0; ttl <= 20 && silent < 4; ++ttl) {
        if (quit) {
            end = "stopped";
            break;
        }
        setsockopt(s, IPPROTO_IP, IP_TTL, &ttl, sizeof(ttl));
        uint8_t echo[sizeof(icmphdr) + 8] = {};
        auto* h = (icmphdr*)echo;
        h->type = ICMP_ECHO;
        h->un.echo.sequence = htons((uint16_t)ttl);
        memcpy(echo + sizeof(icmphdr), "SA-COOP", 8);
        sendto(s, echo, sizeof(echo), 0, (sockaddr*)&to, sizeof(to));
        int got = 0;  // 1: a router on the way, 2: the address, 3: a router says it cannot be reached
        uint32_t hop = 0;
        int type = 0, code = 0;
        uint64_t deadline = NowMs() + 800;
        for (int reads = 0; !got && reads < 32; ++reads) {  // older answers of this socket are read past
            int64_t left = (int64_t)(deadline - NowMs());
            pollfd p{s, POLLIN, 0};
            if (left <= 0 || poll(&p, 1, (int)left) <= 0) break;
            uint8_t buf[256];
            sockaddr_in from{};
            socklen_t fromLen = sizeof(from);
            ssize_t n = recvfrom(s, buf, sizeof(buf), MSG_DONTWAIT, (sockaddr*)&from, &fromLen);
            if (n >= (ssize_t)sizeof(icmphdr)) {
                const auto* r = (const icmphdr*)buf;
                if (r->type == ICMP_ECHOREPLY && ntohs(r->un.echo.sequence) == ttl) got = 2, hop = from.sin_addr.s_addr;
                continue;
            }
            char control[512];
            iovec iov{buf, sizeof(buf)};
            sockaddr_in dest{};
            msghdr m{};
            m.msg_name = &dest;
            m.msg_namelen = sizeof(dest);
            m.msg_iov = &iov;
            m.msg_iovlen = 1;
            m.msg_control = control;
            m.msg_controllen = sizeof(control);
            n = recvmsg(s, &m, MSG_ERRQUEUE | MSG_DONTWAIT);
            // the error's data is our echo as it went: its number tells the hop
            if (n < (ssize_t)sizeof(icmphdr) || ntohs(((const icmphdr*)buf)->un.echo.sequence) != ttl) continue;
            for (cmsghdr* c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) {
                if (c->cmsg_level != IPPROTO_IP || c->cmsg_type != IP_RECVERR) continue;
                const auto* e = (const sock_extended_err*)CMSG_DATA(c);
                if (e->ee_origin != SO_EE_ORIGIN_ICMP) continue;
                hop = ((const sockaddr_in*)SO_EE_OFFENDER(e))->sin_addr.s_addr;
                type = e->ee_type, code = e->ee_code;
                got = type == ICMP_TIME_EXCEEDED ? 1 : 3;
            }
        }
        hops += hops.empty() ? "" : ", ";
        if (!got) {
            hops += "*";
            ++silent;
            continue;
        }
        silent = 0;
        hops += IpForLog(hop);
        if (got == 2) {
            end = Format("reached in %d hops", ttl);
            break;
        }
        if (got == 3) {
            end = Format("that router says the address is unreachable, ICMP %d/%d", type, code);
            break;
        }
    }
    close(s);
    return (hops.empty() ? "" : hops + " ") + "(" + end + ")";
}

// The interface the system routes packets to that address through: wlan0, rmnet_data0 (mobile data), tun0 (a VPN's)
std::string WayOut(uint32_t ipNet) {
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) return "unknown";
    sockaddr_in to{}, me{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = ipNet;
    to.sin_port = htons(9);
    socklen_t len = sizeof(me);
    bool known = connect(s, (sockaddr*)&to, sizeof(to)) == 0 && getsockname(s, (sockaddr*)&me, &len) == 0;
    close(s);
    if (!known) return "unknown";
    std::string name = "unknown";
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return name;
    for (ifaddrs* a = list; a; a = a->ifa_next)
        if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && a->ifa_name &&
            ((const sockaddr_in*)a->ifa_addr)->sin_addr.s_addr == me.sin_addr.s_addr) {
            name = a->ifa_name;
            break;
        }
    freeifaddrs(list);
    return name;
}

}  // namespace coop::nat
