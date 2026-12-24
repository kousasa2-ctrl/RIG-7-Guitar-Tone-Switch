#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class RigCommandBus;

class RigBtBridge {
public:
    explicit RigBtBridge(RigCommandBus& bus);
    ~RigBtBridge();

    bool start();
    void stop();

    int activeClients() const;
    bool running() const { return running_.load(); }
    std::string lastError() const;
    std::string localRadioName() const;

private:
    void acceptLoop(std::uintptr_t listenSocket);
    void clientLoop(std::uintptr_t socketHandle);
    void trackClient(std::uintptr_t socket);
    void untrackClient(std::uintptr_t socket);
    void setError(std::string msg);

    RigCommandBus& bus_;
    std::atomic<bool> running_{false};
    std::thread acceptThread_;
    std::uintptr_t listenSock_ = 0; // SOCKET
    std::uintptr_t sdpHandle_ = 0;  // handle from WSASetService (opaque)
    bool sdpRegistered_ = false;

    mutable std::mutex clientsMutex_;
    std::vector<std::uintptr_t> clients_;

    mutable std::mutex errMutex_;
    std::string lastError_;
    std::string radioName_;
};
