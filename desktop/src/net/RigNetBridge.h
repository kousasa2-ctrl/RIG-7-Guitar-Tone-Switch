#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

class RigCommandBus;

// C++ network bridge for Rig-phone, protocol-compatible with
// legacy_python/src/rigpk/net_proto.py + Rig-phone client.py:
// - 8071 WebSocket /ws/control: RG01 JSON cmd -> RigCommandBus,
//   rep replies + periodic engine.state broadcasts.
// - 8072 WebSocket /ws/audio: RG01 audio JSON (base64 s16le) <->
//   RigCommandBus SPSC rings <-> AudioEngine callback input/output.
// - 8073 TCP: RG01 ping -> rtt reply (also tolerates bare connects).
//
// All socket work runs on bridge-owned threads; the audio callback
// never touches sockets (rings only). UI execution happens in the
// UI thread via RigCommandBus::submitAndWait()/pump().
class RigNetBridge {
public:
    explicit RigNetBridge(RigCommandBus& bus) : bus_(bus) {}
    ~RigNetBridge();

    RigNetBridge(const RigNetBridge&) = delete;
    RigNetBridge& operator=(const RigNetBridge&) = delete;

    // Binds all three ports and spawns accept threads. Returns false
    // (and cleans up) if any bind fails, e.g. another instance runs.
    bool start();
    void stop();
    bool running() const { return running_.load(std::memory_order_relaxed); }
    int activeClients() const;

    static constexpr std::uint16_t kControlPort = 8071;
    static constexpr std::uint16_t kAudioPort = 8072;
    static constexpr std::uint16_t kTcpPort = 8073;

private:
    enum class Role { Control, Audio, TcpPing };

    void acceptLoop(std::uintptr_t listenSocket, Role role);
    void controlClient(std::uintptr_t socket);
    void audioClient(std::uintptr_t socket);
    void tcpClient(std::uintptr_t socket);

    void trackClient(std::uintptr_t socket);
    void untrackClient(std::uintptr_t socket);

    RigCommandBus& bus_;
    std::atomic<bool> running_{false};
    std::atomic<bool> tunerBroadcastFast_{false};
    bool started_ = false;
    bool winsockStarted_ = false;

    std::uintptr_t controlListen_ = ~std::uintptr_t{0};
    std::uintptr_t audioListen_ = ~std::uintptr_t{0};
    std::uintptr_t tcpListen_ = ~std::uintptr_t{0};
    std::vector<std::thread> acceptThreads_;

    mutable std::mutex clientsMutex_;
    std::vector<std::uintptr_t> clients_;
};
