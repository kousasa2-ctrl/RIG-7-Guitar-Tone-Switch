#include "net/RigNetBridge.h"

#include "core/Logger.h"

#include "api/RigCommandBus.h"
#include "api/RigJson.h"
#include "net/Rg01.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr std::uintptr_t kInvalid = ~std::uintptr_t{0};
constexpr std::size_t kMaxFramePayload = 16 * 1024 * 1024;
constexpr unsigned int kAudioRate = 48000;  // phone link is negotiated at 48 kHz

SOCKET asSocket(std::uintptr_t v) { return static_cast<SOCKET>(v); }
std::uintptr_t asHandle(SOCKET v) { return static_cast<std::uintptr_t>(v); }

// ------------------------------------------------------------------ SHA-1
struct Sha1 {
    std::uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    std::uint64_t totalBits = 0;
    unsigned char block[64]{};
    std::size_t blockLen = 0;

    static std::uint32_t rol(std::uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }
    void process(const unsigned char* data) {
        std::uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<std::uint32_t>(data[i * 4]) << 24) |
                   (static_cast<std::uint32_t>(data[i * 4 + 1]) << 16) |
                   (static_cast<std::uint32_t>(data[i * 4 + 2]) << 8) |
                   static_cast<std::uint32_t>(data[i * 4 + 3]);
        }
        for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            std::uint32_t f = 0, k = 0;
            if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
            const std::uint32_t tmp = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = tmp;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    void update(const unsigned char* data, std::size_t len) {
        totalBits += static_cast<std::uint64_t>(len) * 8;
        while (len > 0) {
            const std::size_t take = (std::min)(len, sizeof(block) - blockLen);
            std::memcpy(block + blockLen, data, take);
            blockLen += take;
            data += take;
            len -= take;
            if (blockLen == sizeof(block)) {
                process(block);
                blockLen = 0;
            }
        }
    }
    std::array<unsigned char, 20> finish() {
        const std::uint64_t bits = totalBits;
        const unsigned char pad = 0x80;
        update(&pad, 1);
        const unsigned char zero = 0;
        while (blockLen != 56) update(&zero, 1);
        // update() above already counted padding bits; append the true
        // length directly instead of via update() to avoid double count.
        unsigned char lenBytes[8];
        for (int i = 0; i < 8; ++i)
            lenBytes[i] = static_cast<unsigned char>((bits >> (56 - i * 8)) & 0xFF);
        std::memcpy(block + blockLen, lenBytes, 8);
        process(block);
        std::array<unsigned char, 20> out{};
        for (int i = 0; i < 5; ++i) {
            out[i * 4] = static_cast<unsigned char>((h[i] >> 24) & 0xFF);
            out[i * 4 + 1] = static_cast<unsigned char>((h[i] >> 16) & 0xFF);
            out[i * 4 + 2] = static_cast<unsigned char>((h[i] >> 8) & 0xFF);
            out[i * 4 + 3] = static_cast<unsigned char>(h[i] & 0xFF);
        }
        return out;
    }
};

std::string wsAcceptKey(const std::string& key) {
    Sha1 sha;
    const std::string material = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    sha.update(reinterpret_cast<const unsigned char*>(material.data()), material.size());
    const auto digest = sha.finish();
    return base64Encode(digest.data(), digest.size());
}

// ------------------------------------------------------------------ socket io
bool sendAll(SOCKET s, const void* data, std::size_t len) {
    const char* p = static_cast<const char*>(data);
    while (len > 0) {
        const int sent = ::send(s, p, static_cast<int>(len), 0);
        if (sent <= 0) return false;
        p += sent;
        len -= static_cast<std::size_t>(sent);
    }
    return true;
}

// Reads exactly len bytes. Retries on timeout while `running` is true.
bool readExact(SOCKET s, void* data, std::size_t len, const std::atomic<bool>& running) {
    auto* p = static_cast<char*>(data);
    while (len > 0) {
        const int got = ::recv(s, p, static_cast<int>(len), 0);
        if (got == 0) return false;
        if (got < 0) {
            const int err = WSAGetLastError();
            if ((err == WSAETIMEDOUT || err == WSAEWOULDBLOCK) && running.load())
                continue;
            return false;
        }
        p += got;
        len -= static_cast<std::size_t>(got);
    }
    return true;
}

bool readable(SOCKET s, int timeoutMs) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(s, &fds);
    timeval tv{};
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
    return ::select(0, &fds, nullptr, nullptr, &tv) > 0;
}

void setTimeouts(SOCKET s, int recvMs) {
    DWORD t = static_cast<DWORD>(recvMs);
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&t), sizeof(t));
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&t), sizeof(t));
}

// Sends one unfragmented server->client frame (never masked).
bool wsSendFrame(SOCKET s, unsigned char opcode, const std::string& payload) {
    std::string header;
    header += static_cast<char>(0x80 | opcode);
    const std::size_t len = payload.size();
    if (len < 126) {
        header += static_cast<char>(len);
    } else if (len < 65536) {
        header += static_cast<char>(126);
        header += static_cast<char>((len >> 8) & 0xFF);
        header += static_cast<char>(len & 0xFF);
    } else {
        header += static_cast<char>(127);
        for (int shift = 56; shift >= 0; shift -= 8)
            header += static_cast<char>((len >> shift) & 0xFF);
    }
    if (!sendAll(s, header.data(), header.size())) return false;
    return sendAll(s, payload.data(), payload.size());
}

// Reads one (possibly fragmented) client frame. Returns false on
// close/error. opcodeOut receives the first frame's opcode.
bool wsReadFrame(SOCKET s, std::string& payloadOut, unsigned char& opcodeOut,
                 const std::atomic<bool>& running) {
    payloadOut.clear();
    bool first = true;
    while (running.load()) {
        unsigned char head[2]{};
        if (!readExact(s, head, 2, running)) return false;
        const bool fin = (head[0] & 0x80) != 0;
        const unsigned char opcode = head[0] & 0x0F;
        const bool masked = (head[1] & 0x80) != 0;
        std::uint64_t len = head[1] & 0x7F;
        if (len == 126) {
            unsigned char ext[2]{};
            if (!readExact(s, ext, 2, running)) return false;
            len = (static_cast<std::uint64_t>(ext[0]) << 8) | ext[1];
        } else if (len == 127) {
            unsigned char ext[8]{};
            if (!readExact(s, ext, 8, running)) return false;
            len = 0;
            for (unsigned char b : ext) len = (len << 8) | b;
        }
        if (len > kMaxFramePayload) return false;
        unsigned char mask[4]{};
        if (masked && !readExact(s, mask, 4, running)) return false;
        std::string chunk(len, '\0');
        if (len > 0 && !readExact(s, chunk.data(), len, running)) return false;
        if (masked) {
            for (std::size_t i = 0; i < chunk.size(); ++i)
                chunk[i] = static_cast<char>(chunk[i] ^ mask[i % 4]);
        }
        if (first) {
            opcodeOut = opcode;
            first = false;
            if (opcode == 0x8) return false;  // close
        }
        payloadOut += chunk;
        if (fin) return true;
    }
    return false;
}

std::string headerValue(const std::string& headers, const std::string& name) {
    std::string lower = headers;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    std::string needle = name;
    for (char& c : needle) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const std::size_t pos = lower.find(needle);
    if (pos == std::string::npos) return "";
    std::size_t begin = pos + needle.size();
    while (begin < headers.size() && (headers[begin] == ' ' || headers[begin] == '\t')) ++begin;
    const std::size_t end = headers.find('\r', begin);
    return headers.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
}

bool wsHandshake(SOCKET s, const std::atomic<bool>& running) {
    std::string request;
    char buf[4096];
    while (request.find("\r\n\r\n") == std::string::npos && request.size() < 16384) {
        const int got = ::recv(s, buf, sizeof(buf), 0);
        if (got <= 0) {
            if (WSAGetLastError() == WSAETIMEDOUT && running.load()) continue;
            return false;
        }
        request.append(buf, static_cast<std::size_t>(got));
    }
    const std::string key = headerValue(request, "Sec-WebSocket-Key:");
    if (key.empty()) return false;
    const std::string response =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " + wsAcceptKey(key) + "\r\n\r\n";
    return sendAll(s, response.data(), response.size());
}

std::string stateCommandJson() {
    RigJson cmd = RigJson::makeObject();
    cmd.set("type", RigJson::makeString("cmd"));
    cmd.set("op", RigJson::makeString("engine.state"));
    cmd.set("ts", RigJson::makeNumber(0));
    cmd.set("data", RigJson::makeObject());
    return cmd.dump();
}

std::string pingReplyJson(double seq) {
    RigJson reply = RigJson::makeObject();
    reply.set("type", RigJson::makeString("rtt"));
    reply.set("ts", RigJson::makeNumber(0));
    RigJson data = RigJson::makeObject();
    data.set("seq", RigJson::makeNumber(seq));
    data.set("rtt_ms", RigJson::makeNumber(0.0));
    reply.set("data", std::move(data));
    return reply.dump();
}

}  // namespace

// ------------------------------------------------------------------ lifecycle

RigNetBridge::~RigNetBridge() { stop(); }

bool RigNetBridge::start() {
    if (started_) return true;
    WSADATA wsa{};
    if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
    winsockStarted_ = true;

    auto makeListener = [&](std::uint16_t port) -> std::uintptr_t {
        SOCKET listenSock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listenSock == INVALID_SOCKET) return kInvalid;
        const char reuse = 1;
        ::setsockopt(listenSock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(port);
        if (::bind(listenSock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::listen(listenSock, 8) != 0) {
            ::closesocket(listenSock);
            return kInvalid;
        }
        return asHandle(listenSock);
    };

    controlListen_ = makeListener(kControlPort);
    audioListen_ = makeListener(kAudioPort);
    tcpListen_ = makeListener(kTcpPort);
    if (controlListen_ == kInvalid || audioListen_ == kInvalid || tcpListen_ == kInvalid) {
        stop();
        return false;
    }

    running_.store(true);
    started_ = true;
    acceptThreads_.emplace_back(&RigNetBridge::acceptLoop, this, controlListen_, Role::Control);
    acceptThreads_.emplace_back(&RigNetBridge::acceptLoop, this, audioListen_, Role::Audio);
    acceptThreads_.emplace_back(&RigNetBridge::acceptLoop, this, tcpListen_, Role::TcpPing);
    return true;
}

void RigNetBridge::stop() {
    if (!started_ && !winsockStarted_) return;
    running_.store(false);
    for (std::uintptr_t listenSock : {controlListen_, audioListen_, tcpListen_}) {
        if (listenSock != kInvalid) ::closesocket(asSocket(listenSock));
    }
    controlListen_ = audioListen_ = tcpListen_ = kInvalid;
    {
        std::lock_guard<std::mutex> lock(clientsMutex_);
        for (std::uintptr_t client : clients_) {
            ::shutdown(asSocket(client), SD_BOTH);
            ::closesocket(asSocket(client));
        }
        clients_.clear();
    }
    for (auto& thread : acceptThreads_) {
        if (thread.joinable()) thread.join();
    }
    acceptThreads_.clear();
    started_ = false;
    if (winsockStarted_) {
        ::WSACleanup();
        winsockStarted_ = false;
    }
}

int RigNetBridge::activeClients() const {
    std::lock_guard<std::mutex> lock(clientsMutex_);
    return static_cast<int>(clients_.size());
}

void RigNetBridge::trackClient(std::uintptr_t socket) {
    std::lock_guard<std::mutex> lock(clientsMutex_);
    clients_.push_back(socket);
}
void RigNetBridge::untrackClient(std::uintptr_t socket) {
    std::lock_guard<std::mutex> lock(clientsMutex_);
    clients_.erase(std::remove(clients_.begin(), clients_.end(), socket), clients_.end());
}

static const char* roleName(int role) {
    // 0=Control,1=Audio,2=TcpPing (matches RigNetBridge::Role)
    switch (role) {
        case 0: return "control";
        case 1: return "audio";
        case 2: return "tcp-ping";
        default: return "unknown";
    }
}

void RigNetBridge::acceptLoop(std::uintptr_t listenSocket, Role role) {
    SOCKET listenSock = asSocket(listenSocket);
    while (running_.load()) {
        if (!readable(listenSock, 500)) continue;
        sockaddr_in peer{};
        int peerLen = sizeof(peer);
        SOCKET client = ::accept(listenSock, reinterpret_cast<sockaddr*>(&peer), &peerLen);
        if (client == INVALID_SOCKET) continue;
        char ip[64] = {};
        ::inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
        const int peerPort = static_cast<int>(::ntohs(peer.sin_port));
        riglog::info(std::string("RigNetBridge: accept role=") + roleName(static_cast<int>(role)) + " peer=" + ip + ":" + std::to_string(peerPort));
        setTimeouts(client, 250);
        trackClient(asHandle(client));
        auto spawn = [&](void (RigNetBridge::*fn)(std::uintptr_t)) {
            std::thread([this, fn, handle = asHandle(client), r = role, peerStr = std::string(ip) + ":" + std::to_string(peerPort)]() {
                (this->*fn)(handle);
                untrackClient(handle);
                ::closesocket(asSocket(handle));
                riglog::info(std::string("RigNetBridge: disconnect role=") + roleName(static_cast<int>(r)) + " peer=" + peerStr);
            }).detach();
        };
        switch (role) {
            case Role::Control: spawn(&RigNetBridge::controlClient); break;
            case Role::Audio: spawn(&RigNetBridge::audioClient); break;
            case Role::TcpPing: spawn(&RigNetBridge::tcpClient); break;
        }
    }
}

// ------------------------------------------------------------------ clients

void RigNetBridge::controlClient(std::uintptr_t socketHandle) {
    SOCKET s = asSocket(socketHandle);
    if (!wsHandshake(s, running_)) { riglog::warn("RigNetBridge: control handshake failed"); return; }
    setTimeouts(s, 250);

    auto sendState = [&]() {
        const std::string reply = bus_.submitAndWait(stateCommandJson(), 5000);
        // Fast broadcast only while tuner is active (compact payload, no history array).
        const bool tunerActive = (reply.find("\"tuner_state\"") != std::string::npos) &&
                                 (reply.find("\"active\":true") != std::string::npos);
        tunerBroadcastFast_.store(tunerActive, std::memory_order_relaxed);
        const bool ok = wsSendFrame(s, 0x2, rg01Pack(reply));
        if (!ok) riglog::warn("RigNetBridge: control sendState failed bytes=" + std::to_string(reply.size()));
        return ok;
    };
    if (!sendState()) { riglog::warn("RigNetBridge: control initial state send failed"); return; }
    riglog::info("RigNetBridge: control initial state sent");
    auto lastBroadcast = std::chrono::steady_clock::now();

    while (running_.load()) {
        if (readable(s, 200)) {
            std::string payload;
            unsigned char opcode = 0;
            if (!wsReadFrame(s, payload, opcode, running_)) return;
            if (opcode == 0x9) {  // ping -> pong
                if (!wsSendFrame(s, 0xA, payload)) return;
                continue;
            }
            if (opcode != 0x1 && opcode != 0x2) continue;
            std::string jsonPayload;
            std::size_t consumed = 0;
            if (!rg01Unpack(payload, jsonPayload, consumed)) jsonPayload = payload;
            RigJson cmd;
            if (!RigJson::parse(jsonPayload, cmd)) continue;
            const std::string type = cmd.findString("type");
            if (type == "ping") {
                const RigJson* data = cmd.find("data");
                const double seq = data ? data->findNumber("seq", 0.0) : 0.0;
                if (!wsSendFrame(s, 0x2, rg01Pack(pingReplyJson(seq)))) return;
            } else if (type == "cmd" || !cmd.findString("op").empty()) {
                const std::string op = cmd.findString("op");
                if (op == "preset.load" || op == "param.set" || op == "preset.next" || op == "preset.prev" ||
                    op == "engine.set_toggle" || op == "preset.toggle_favorite" || op == "metronome.set") {
                    riglog::info("RigNetBridge: cmd op=" + op);
                }
                // preset.list can be huge (1000+). Page it to keep WS frames transport-safe.
                if (op == "preset.list" || op == "presets") {
                    RigJson req;
                    RigJson::parse(jsonPayload, req);
                    const RigJson* d = req.find("data");
                    const int reqOffset = d ? static_cast<int>(d->findNumber("offset", 0.0)) : 0;
                    const int reqLimit  = d ? static_cast<int>(d->findNumber("limit", 200.0)) : 200;
                    // Build full list once, then slice into a new reply.
                    const std::string full = bus_.submitAndWait(jsonPayload, 10000);
                    RigJson fullR;
                    if (RigJson::parse(full, fullR)) {
                        const RigJson* data = fullR.find("data");
                        const RigJson* val = data ? data->find("value") : nullptr;
                        const RigJson* presets = val ? val->find("presets") : nullptr;
                        if (presets && presets->isArray()) {
                            const int total = static_cast<int>(presets->arr.size());
                            const int start = reqOffset < 0 ? 0 : reqOffset;
                            const int lim = reqLimit < 1 ? 200 : reqLimit;
                            const int end = (start + lim < total) ? (start + lim) : total;
                            RigJson page = RigJson::makeArray();
                            for (int i = start; i < end && i < total; ++i) page.push(presets->arr[i]);
                            RigJson v = RigJson::makeObject();
                            v.set("presets", std::move(page));
                            v.set("current", RigJson::makeString(val->findString("current")));
                            v.set("count", RigJson::makeNumber(static_cast<double>(total)));
                            v.set("offset", RigJson::makeNumber(static_cast<double>(start)));
                            v.set("limit", RigJson::makeNumber(static_cast<double>(lim)));
                            v.set("has_more", RigJson::makeBool(end < total));
                            // forward categories dict (compact filter metadata) if present
                            const RigJson* cats = val->find("categories");
                            if (cats) v.set("categories", *cats);
                            RigJson rep = RigJson::makeObject();
                            rep.set("type", RigJson::makeString("rep"));
                            rep.set("op", RigJson::makeString(op));
                            rep.set("ts", RigJson::makeNumber(0));
                            RigJson dataOut = RigJson::makeObject();
                            dataOut.set("ok", RigJson::makeBool(true));
                            dataOut.set("orig_op", RigJson::makeString(op));
                            dataOut.set("value", std::move(v));
                            rep.set("data", std::move(dataOut));
                            const std::string reply = rep.dump();
                            riglog::info("RigNetBridge: cmd op=preset.list ok=true total=" + std::to_string(total) + " offset=" + std::to_string(start) + " sent=" + std::to_string((end > start) ? (end - start) : 0) + " replyBytes=" + std::to_string(reply.size()));
                            if (!wsSendFrame(s, 0x2, rg01Pack(reply))) { riglog::warn("RigNetBridge: send reply failed op=preset.list bytes=" + std::to_string(reply.size())); return; }
                            continue;
                        }
                    }
                    // fallback
                    if (!wsSendFrame(s, 0x2, rg01Pack(full))) { riglog::warn("RigNetBridge: send reply failed op=preset.list (fallback)"); return; }
                    continue;
                }
                const std::string reply = bus_.submitAndWait(jsonPayload, 10000);
                if (op == "preset.load" || op == "param.set" || op == "param.list") {
                    RigJson rj;
                    if (RigJson::parse(reply, rj)) {
                        const RigJson* data = rj.find("data");
                        const bool ok = data ? data->findBool("ok", false) : false;
                        riglog::info(std::string("RigNetBridge: cmd op=") + op + " ok=" + (ok ? "true" : "false") + " replyBytes=" + std::to_string(reply.size()));
                    }
                }
                if (!wsSendFrame(s, 0x2, rg01Pack(reply))) { riglog::warn("RigNetBridge: send reply failed op=" + op + " bytes=" + std::to_string(reply.size())); return; }
            }
        }
        const auto now = std::chrono::steady_clock::now();
        // 12-15Hz while tuner is active (smooth enough, low traffic), 5Hz otherwise. Payload is compact (no history array).
        const auto interval = tunerBroadcastFast_.load(std::memory_order_relaxed)
                                  ? std::chrono::milliseconds(75)
                                  : std::chrono::milliseconds(200);
        if (now - lastBroadcast >= interval) {
            lastBroadcast = now;
            if (!sendState()) return;
        }
    }
}

void RigNetBridge::audioClient(std::uintptr_t socketHandle) {
    SOCKET s = asSocket(socketHandle);
    if (!wsHandshake(s, running_)) return;
    setTimeouts(s, 250);
    bus_.setPhoneAudioActive(true);

    unsigned long long seq = 0;
    std::vector<short> samples;
    std::vector<float> interleaved;
    std::vector<char> pcmBytes;
    while (running_.load()) {
        if (readable(s, 10)) {
            std::string payload;
            unsigned char opcode = 0;
            if (!wsReadFrame(s, payload, opcode, running_)) break;
            if (opcode == 0x9) {
                if (!wsSendFrame(s, 0xA, payload)) break;
                continue;
            }
            if (opcode != 0x1 && opcode != 0x2) continue;
            std::string jsonPayload;
            std::size_t consumed = 0;
            if (!rg01Unpack(payload, jsonPayload, consumed)) continue;
            RigJson msg;
            if (!RigJson::parse(jsonPayload, msg) || msg.findString("type") != "audio") continue;
            const RigJson* data = msg.find("data");
            if (!data) continue;
            const int channels = static_cast<int>(data->findNumber("channels", 2));
            const std::string pcm = base64Decode(data->findString("pcm"));
            const std::size_t frameBytes = channels >= 2 ? 4 : 2;
            const std::size_t frames = pcm.size() / frameBytes;
            if (frames == 0) continue;
            samples.resize(frames * (channels >= 2 ? 2 : 1));
            std::memcpy(samples.data(), pcm.data(), frames * frameBytes);
            interleaved.resize(frames * 2);
            for (std::size_t i = 0; i < frames; ++i) {
                const float l = s16ToFloat(samples[i * (channels >= 2 ? 2 : 1)]);
                const float r = channels >= 2 && samples.size() > i * 2 + 1
                                    ? s16ToFloat(samples[i * 2 + 1])
                                    : l;
                interleaved[i * 2] = l;
                interleaved[i * 2 + 1] = r;
            }
            bus_.phoneInRing().writeStereo(interleaved.data(), frames);
        }
        // Drain processed audio back to the phone (oldest first, drop on overflow).
        const std::size_t availFrames = bus_.phoneOutRing().availableRead() / 2;
        if (availFrames > 0) {
            const std::size_t frames = (std::min)(availFrames, std::size_t{2048});
            interleaved.resize(frames * 2);
            const std::size_t got = bus_.phoneOutRing().readStereo(interleaved.data(), frames);
            if (got > 0) {
                std::vector<short> outSamples(got * 2);
                for (std::size_t i = 0; i < got * 2; ++i) outSamples[i] = floatToS16(interleaved[i]);
                const char* pcmPtr = reinterpret_cast<const char*>(outSamples.data());
                pcmBytes.assign(pcmPtr, pcmPtr + outSamples.size() * sizeof(short));
                RigJson frame = RigJson::makeObject();
                frame.set("type", RigJson::makeString("audio"));
                frame.set("ts", RigJson::makeNumber(0));
                RigJson data = RigJson::makeObject();
                data.set("seq", RigJson::makeNumber(static_cast<double>(seq++)));
                data.set("rate", RigJson::makeNumber(static_cast<double>(kAudioRate)));
                data.set("channels", RigJson::makeNumber(2.0));
                data.set("bytes_len", RigJson::makeNumber(static_cast<double>(pcmBytes.size())));
                data.set("pcm", RigJson::makeString(base64Encode(pcmBytes.data(), pcmBytes.size())));
                frame.set("data", std::move(data));
                if (!wsSendFrame(s, 0x2, rg01Pack(frame.dump()))) break;
            }
        }
    }
    bus_.setPhoneAudioActive(false);
}

void RigNetBridge::tcpClient(std::uintptr_t socketHandle) {
    SOCKET s = asSocket(socketHandle);
    setTimeouts(s, 250);
    std::string buffer;
    char chunk[4096];
    while (running_.load()) {
        const int got = ::recv(s, chunk, sizeof(chunk), 0);
        if (got == 0) return;
        if (got < 0) {
            if (WSAGetLastError() == WSAETIMEDOUT && running_.load()) continue;
            return;
        }
        buffer.append(chunk, static_cast<std::size_t>(got));
        // Plain-text ping (used by Rig-phone connectivity probe).
        if (buffer.find("ping") != std::string::npos || buffer.find("PING") != std::string::npos) {
            static const char kPong[] = "PONG\n";
            riglog::info("RigNetBridge: tcp ping -> PONG");
            if (!sendAll(s, kPong, sizeof(kPong) - 1)) return;
            buffer.clear();
            continue;
        }
        std::string json;
        std::size_t consumed = 0;
        while (rg01Unpack(buffer, json, consumed)) {
            buffer.erase(0, consumed);
            RigJson msg;
            if (!RigJson::parse(json, msg)) continue;
            const RigJson* data = msg.find("data");
            if (msg.findString("type") == "ping") {
                const double seq = data ? data->findNumber("seq", 0.0) : 0.0;
                const std::string reply = rg01Pack(pingReplyJson(seq));
                riglog::info("RigNetBridge: tcp RG01 ping seq=" + std::to_string(seq) + " -> reply");
                if (!sendAll(s, reply.data(), reply.size())) return;
            }
        }
        if (buffer.size() > kMaxFramePayload) return;
    }
}

