#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/lib/buffer/Buffer.h"
#include "shared/platform/localnet/LocalNet.h"

namespace coop {

// ENet client running in its own thread. The game thread enqueues outgoing packets and polls
// incoming ones once per frame, so network latency never stalls rendering.
class NetClient {
public:
    enum class State { Idle, Connecting, Connected, Disconnected };

    struct Packet {
        uint8_t channel;
        std::vector<uint8_t> data;
    };

    ~NetClient() { Stop(); }

    // host empty: the server is looked for nearby (this phone's Wi-Fi, a friend's hotspot it is connected to)
    bool Start(const std::string& host, uint16_t port);
    void Stop();  // graceful disconnect

    void Send(uint8_t channel, const Writer& w);
    void Send(uint8_t channel, const uint8_t* data, size_t size);
    // Moves all received packets into `out`. Connection events are reported through State().
    void Poll(std::vector<Packet>& out);

    State GetState() const { return m_state.load(); }
    uint32_t Rtt() const { return m_rtt.load(); }
    // Set when a Connected -> Disconnected transition happened (cleared by the caller).
    bool TakeDisconnectEvent() { return m_disconnectEvent.exchange(false); }
    bool TakeConnectEvent() { return m_connectEvent.exchange(false); }
    uint64_t BytesIn() const { return m_bytesIn.load(); }
    uint64_t BytesOut() const { return m_bytesOut.load(); }
    // the last connect by an invite code could not reach its channel (ntfy.sh): the host never heard of us
    bool SignalFailed() const;
    bool ViaCode() const;  // the last connection went by an invite code
    // the last join by code: the host said our probes came, and none of its answers came here
    bool HeardByHost() const;
    bool ZtTried() const;  // and the way through ZeroTier was tried too (the host has a node)
    uint32_t ByeData() const { return m_byeData.load(); }  // the data of the server's disconnect (proto::kByeServerStops)
    bool NearbyMissing() const;  // the last one looked for a server nearby and found none

private:
    void ThreadMain(std::string host, uint16_t port);

    std::thread m_thread;
    std::atomic<bool> m_quit{false};
    std::atomic<State> m_state{State::Idle};
    std::atomic<uint32_t> m_rtt{0};
    std::atomic<bool> m_disconnectEvent{false};
    std::atomic<bool> m_connectEvent{false};
    std::atomic<uint64_t> m_bytesIn{0}, m_bytesOut{0};
    std::atomic<uint32_t> m_byeData{0};
    localnet::Wifi m_wifi;  // the Wi-Fi network for a server in it (looked for in Start, on the game's thread: Java)

    std::mutex m_outMutex;
    std::vector<Packet> m_out;
    std::mutex m_inMutex;
    std::vector<Packet> m_in;
};

}  // namespace coop
