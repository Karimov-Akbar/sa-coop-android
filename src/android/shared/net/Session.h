#pragma once
// The phone's network session: the same messages, byte for byte, as the PC's (src/client/shared/api/net-session), on the
// same server. ENet runs on a thread of its own (NetClient, the PC's): a loading screen or the game in the background
// would not service it, and the server drops a player silent for 15 s. The handlers run on the game's thread (Update).
#include <cstdint>
#include <functional>
#include <map>
#include <vector>
#include <string>

#include "common/api/protocol/Protocol.h"
#include "common/lib/buffer/Buffer.h"
#include "shared/net/NetClient.h"

namespace coop::net {

struct Peer {
    uint8_t id = 0;
    std::string name;
    bool isHost = false;
    uint16_t ping = 0;
};

class Session {
public:
    enum class State { Offline, Connecting, Online, Failed };
    using Handler = void (*)(uint8_t from, Reader& r);

    // host: an address or an invite code
    void Connect(const std::string& host, uint16_t port, const std::string& nick, const std::string& password,
                 const std::string& hostToken = "");
    void Disconnect();
    void Update();  // once a frame, game thread

    State GetState() const { return m_state; }
    bool Online() const { return m_state == State::Online; }
    bool IsHost() const { return Online() && m_myId == m_hostId; }
    uint8_t MyId() const { return m_myId; }
    uint8_t HostId() const { return m_hostId; }
    const std::string& FailReason() const { return m_failReason; }
    // the last session ended by the network: no kick, no stop of the host's server, not our own leaving
    bool Dropped() const { return m_dropped; }
    const std::string& ServerName() const { return m_serverName; }
    const std::string& Invite() const { return m_invite; }  // the server's invite code, empty until it is known
    bool TeleportAllowed() const { return IsHost() || m_partnerTeleport; }  // the host's choice for /tp and /tphere
    bool PartnerTeleport() const { return m_partnerTeleport; }
    bool FriendlyFire() const { return m_friendlyFire; }  // the host's choice: the players can hurt each other
    bool PartnerCheats() const { return m_partnerCheats; }  // the host's choice: cheat codes work (0.3.6: off is off for the host too)
    bool SharedLife() const { return m_sharedLife; }  // the host's choice: a partner's death fails the host's story mission
    // the host plays on a phone (its server runs in its game): its world comes as no PC save, its story as G_HOST_VARS
    bool PhoneHost() const { return Online() && m_phoneHost; }
    // Who tells our screen a story now (the PC's MissionSource): the host's mission, and the side job of another player
    // we joined (G_SIDE) its texts, marks, markers and clocks. The host's own side job (SIDE_LEADS) only to who joined it.
    bool FromStory(uint8_t from) const {
        return (!IsHost() && from == m_hostId && !m_hostLeads) || (from != 255 && from == m_sideOwner);
    }
    void SetSideOwner(uint8_t id) { m_sideOwner = id; }
    uint8_t SideOwner() const { return m_sideOwner; }  // the other player's side job we joined, 255: none
    void SetHostLeads(bool on) { m_hostLeads = on; }
    const std::map<uint8_t, Peer>& Peers() const { return m_peers; }
    std::string PeerName(uint8_t id) const;
    uint32_t Rtt() const { return m_client.Rtt(); }

    void Send(uint8_t channel, const Writer& w);
    void SendChat(const std::string& text);
    void SetHandler(uint8_t msgId, Handler h) { m_handlers[msgId] = h; }

    // texts for the chat: the server's and the session's own (colour ARGB), another player's line
    std::function<void(const std::string& text, uint32_t argb)> onSystem;
    std::function<void(uint8_t from, const std::string& text)> onChat;
    std::function<void()> onOnline;
    std::function<void(uint8_t id)> onPeerJoin, onPeerLeave;
    std::function<void(const std::string& reason)> onOffline;
    std::function<void(const std::string& code)> onInvite;
    // the host's world (its save, as the PC's partner takes it: S_WORLD_*), whole and checked by its CRC
    std::function<void(const std::vector<uint8_t>& save, const std::string& label)> onWorld;
    void RequestWorld();  // C_WORLD_REQUEST: the server sends the host's latest world

private:
    void HandleService(uint8_t id, Reader& r);
    void Ended(const std::string& reason);  // the connection is over: the state, the peers, onOffline
    void Open(const std::string& host, uint16_t port);  // the connection with the names and password set
    void ForgetRejoin() { m_rejoinUntil = 0, m_rejoining = false; }

    NetClient m_client;
    State m_state = State::Offline;
    std::string m_nick, m_password, m_hostToken, m_failReason, m_serverName, m_invite;
    uint8_t m_myId = 255, m_hostId = 255;
    bool m_partnerTeleport = true;
    bool m_friendlyFire = false;
    bool m_partnerCheats = true;
    bool m_sharedLife = false;
    bool m_phoneHost = false;
    uint8_t m_sideOwner = 255;
    bool m_hostLeads = false;
    std::map<uint8_t, Peer> m_peers;
    Handler m_handlers[256] = {};
    std::vector<uint8_t> m_world;
    uint32_t m_worldCrc = 0;
    std::string m_worldLabel;
    int m_worldRetries = 0;
    // A partner's way back after its connection dropped: the same code or address again for a minute, an attempt 3 s
    // after the drop and 5 s after each failed one, quietly (the PC's Flow, 0.3.6). The host's world comes anew, as at
    // any join.
    std::string m_lastHost;
    uint16_t m_lastPort = 0;
    bool m_dropped = false, m_rejoining = false;
    uint64_t m_rejoinUntil = 0, m_rejoinAt = 0;
};

Session& Net();

}  // namespace coop::net
