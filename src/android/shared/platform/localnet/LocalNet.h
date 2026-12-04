#pragma once
// The phone's own local networks, for a game of phones through one's hotspot (with internet or without): the Wi-Fi this
// phone is a client of (ConnectivityManager through Java), the interfaces of its own hotspot and the other local ones
// (getifaddrs). A Wi-Fi without internet is no default network while mobile data is on: a socket left to the default
// network sent its packets to the mobile network and reached no one in the Wi-Fi.
#include <cstdint>
#include <string>
#include <vector>

namespace coop::localnet {

struct Iface {
    std::string name;
    uint32_t ip = 0, mask = 0;  // network order
};
// The IPv4 interfaces of a local network, up and with a private address: Wi-Fi, a hotspot, USB and Bluetooth tethering,
// Ethernet (by their names; mobile data and VPNs are not among them)
std::vector<Iface> LocalInterfaces();

struct Wifi {
    uint64_t handle = 0;   // Network.getNetworkHandle(), 0: no Wi-Fi network
    std::string iface;     // its interface (LinkProperties.getInterfaceName), empty when not known
    uint32_t gateway = 0;  // its default route's IPv4 gateway (the phone whose hotspot it is), network order, 0: none
};
// The Wi-Fi network this phone is a client of. Java: on a thread the VM knows (the game's).
Wifi FindWifi();
// That socket's traffic over that network (android_setsocknetwork); false when it could not be done
bool Bind(int fd, uint64_t handle);
// ip (network order) is in the subnet of the interface of that name
bool InSubnetOf(uint32_t ip, const std::string& iface);

// Where friends nearby reach the server of this phone: its hotspot's and its Wi-Fi's addresses. Game thread, looked at
// every 3 s at most.
struct Address {
    bool hotspot = false;  // this phone's own hotspot (or tethering), not a Wi-Fi it is a client of
    std::string text;      // "192.168.43.1:7788"
};
std::vector<Address> HostAddresses(uint16_t port);

}  // namespace coop::localnet
