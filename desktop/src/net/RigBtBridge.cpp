#include "net/RigBtBridge.h"

#include "api/RigCommandBus.h"
#include "api/RigJson.h"
#include "core/Logger.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2bth.h>
#include <windows.h>
#include <bluetoothapis.h>
#pragma comment(lib, "Ws2_32.lib")
#pragma comment(lib, "Bthprops.lib")
#endif

#include <algorithm>
#include <chrono>
#include <cstring>

namespace {

#ifdef _WIN32
using SocketT = SOCKET;
static constexpr SocketT kInvalidSocket = INVALID_SOCKET;
static SocketT asSocket(std::uintptr_t h) { return (SocketT)h; }
static std::uintptr_t asHandle(SocketT s) { return (std::uintptr_t)s; }

static bool sendAll(SocketT s, const char* data, std::size_t len) {
    std::size_t sent = 0;
    while (sent < len) {
        const int n = ::send(s, data + sent, static_cast<int>(len - sent), 0);
        if (n <= 0) return false;
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

static bool recvAll(SocketT s, char* data, std::size_t len) {
    std::size_t got = 0;
    while (got < len) {
        const int n = ::recv(s, data + got, static_cast<int>(len - got), 0);
        if (n <= 0) return false;
        got += static_cast<std::size_t>(n);
    }
    return true;
}

static std::string rg01Pack(const std::string& json) {
    std::string out;
    out.resize(8 + json.size());
    out[0] = 'R'; out[1] = 'G'; out[2] = '0'; out[3] = '1';
    const std::uint32_t n = static_cast<std::uint32_t>(json.size());
    out[4] = static_cast<char>(n & 0xFF);
    out[5] = static_cast<char>((n >> 8) & 0xFF);
    out[6] = static_cast<char>((n >> 16) & 0xFF);
    out[7] = static_cast<char>((n >> 24) & 0xFF);
    if (!json.empty()) std::memcpy(&out[8], json.data(), json.size());
    return out;
}

static bool rg01Unpack(const std::string& buf, std::string& json, std::size_t& consumed) {
    if (buf.size() < 8) return false;
    if (!(buf[0]=='R'&&buf[1]=='G'&&buf[2]=='0'&&buf[3]=='1')) return false;
    const std::uint32_t n = (static_cast<unsigned char>(buf[4])) |
                            (static_cast<unsigned char>(buf[5]) << 8) |
                            (static_cast<unsigned char>(buf[6]) << 16) |
                            (static_cast<unsigned char>(buf[7]) << 24);
    if (buf.size() < 8 + n) return false;
    json.assign(buf.data() + 8, n);
    consumed = 8 + n;
    return true;
}

static std::string pingReplyJson(double seq) {
    RigJson root = RigJson::makeObject();
    root.set("type", RigJson::makeString("pong"));
    RigJson data = RigJson::makeObject();
    data.set("seq", RigJson::makeNumber(seq));
    data.set("rttMs", RigJson::makeNumber(0.0));
    data.set("jitterMs", RigJson::makeNumber(0.0));
    data.set("packetLossPct", RigJson::makeNumber(0.0));
    root.set("data", std::move(data));
    return root.dump();
}

static bool readable(SocketT s, int timeoutMs) {
    fd_set rfds; FD_ZERO(&rfds); FD_SET(s, &rfds);
    timeval tv{}; tv.tv_sec = timeoutMs / 1000; tv.tv_usec = (timeoutMs % 1000) * 1000;
    const int r = ::select(0, &rfds, nullptr, nullptr, &tv);
    return r > 0 && FD_ISSET(s, &rfds);
}

static void setTimeouts(SocketT s, int ms) {
    DWORD t = static_cast<DWORD>(ms);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&t), sizeof(t));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&t), sizeof(t));
}

static GUID sppGuid() {
    // Standard SPP UUID 00001101-0000-1000-8000-00805F9B34FB
    GUID g{};
    g.Data1 = 0x00001101;
    g.Data2 = 0x0000;
    g.Data3 = 0x1000;
    g.Data4[0] = 0x80; g.Data4[1] = 0x00;
    g.Data4[2] = 0x00; g.Data4[3] = 0x80; g.Data4[4] = 0x5F; g.Data4[5] = 0x9B;
    g.Data4[6] = 0x34; g.Data4[7] = 0xFB;
    return g;
}
#endif

} // namespace

RigBtBridge::RigBtBridge(RigCommandBus& bus) : bus_(bus) {}
RigBtBridge::~RigBtBridge() { stop(); }

void RigBtBridge::setError(std::string msg) {
    std::lock_guard<std::mutex> lock(errMutex_);
    lastError_ = std::move(msg);
}
std::string RigBtBridge::lastError() const {
    std::lock_guard<std::mutex> lock(errMutex_);
    return lastError_;
}
std::string RigBtBridge::localRadioName() const { return radioName_; }

int RigBtBridge::activeClients() const {
    std::lock_guard<std::mutex> lock(clientsMutex_);
    return static_cast<int>(clients_.size());
}
void RigBtBridge::trackClient(std::uintptr_t socket) {
    std::lock_guard<std::mutex> lock(clientsMutex_);
    clients_.push_back(socket);
}
void RigBtBridge::untrackClient(std::uintptr_t socket) {
    std::lock_guard<std::mutex> lock(clientsMutex_);
    clients_.erase(std::remove(clients_.begin(), clients_.end(), socket), clients_.end());
}

bool RigBtBridge::start() {
#ifdef _WIN32
    if (running_.load()) return true;

    WSADATA wsa{};
    const int wsaErr = WSAStartup(MAKEWORD(2, 2), &wsa);
    if (wsaErr != 0) {
        setError("WSAStartup failed: " + std::to_string(wsaErr));
        riglog::warn("RigBtBridge: " + lastError());
        return false;
    }

    // Probe Bluetooth radio (soft fail if no adapter / BT off)
    BLUETOOTH_FIND_RADIO_PARAMS rp{}; rp.dwSize = sizeof(rp);
    HANDLE hRadio = nullptr;
    HBLUETOOTH_RADIO_FIND hFind = BluetoothFindFirstRadio(&rp, &hRadio);
    if (hFind == nullptr) {
        const DWORD err = GetLastError();
        setError("Bluetooth radio not found (err=" + std::to_string(err) + ")");
        riglog::warn("RigBtBridge: Bluetooth unavailable, bridge disabled. " + lastError());
        WSACleanup();
        return false;
    }
    BLUETOOTH_RADIO_INFO info{}; info.dwSize = sizeof(info);
    if (BluetoothGetRadioInfo(hRadio, &info) == ERROR_SUCCESS) {
        // szName is wide
        char name[256] = {};
        WideCharToMultiByte(CP_UTF8, 0, info.szName, -1, name, sizeof(name), nullptr, nullptr);
        radioName_ = name;
        riglog::info(std::string("RigBtBridge: radio=") + radioName_);
    }
    CloseHandle(hRadio);
    BluetoothFindRadioClose(hFind);

    SOCKET s = ::socket(AF_BTH, SOCK_STREAM, BTHPROTO_RFCOMM);
    if (s == INVALID_SOCKET) {
        const int err = WSAGetLastError();
        setError("BT socket failed: " + std::to_string(err));
        riglog::warn("RigBtBridge: " + lastError());
        WSACleanup();
        return false;
    }

    SOCKADDR_BTH sa{};
    sa.addressFamily = AF_BTH;
    sa.btAddr = 0;
    GUID nullGuid{};
    sa.serviceClassId = nullGuid;
    sa.port = BT_PORT_ANY;
    if (::bind(s, reinterpret_cast<SOCKADDR*>(&sa), sizeof(sa)) == SOCKET_ERROR) {
        const int err = WSAGetLastError();
        setError("BT bind failed: " + std::to_string(err));
        riglog::warn("RigBtBridge: " + lastError());
        closesocket(s);
        WSACleanup();
        return false;
    }

    int len = sizeof(sa);
    if (::getsockname(s, reinterpret_cast<SOCKADDR*>(&sa), &len) == SOCKET_ERROR) {
        const int err = WSAGetLastError();
        setError("BT getsockname failed: " + std::to_string(err));
        riglog::warn("RigBtBridge: " + lastError());
        closesocket(s);
        WSACleanup();
        return false;
    }
    const ULONG port = sa.port;
    riglog::info("RigBtBridge: RFCOMM bound port=" + std::to_string(port));

    // Register SDP service (SPP) so Android createRfcommSocketToServiceRecord can find us.
    CSADDR_INFO addrInfo{};
    SOCKADDR_BTH localAddr = sa;
    localAddr.serviceClassId = sppGuid();
    addrInfo.LocalAddr.lpSockaddr = reinterpret_cast<LPSOCKADDR>(&localAddr);
    addrInfo.LocalAddr.iSockaddrLength = sizeof(localAddr);
    addrInfo.iSocketType = SOCK_STREAM;
    addrInfo.iProtocol = BTHPROTO_RFCOMM;

    WSAQUERYSETW qs{};
    qs.dwSize = sizeof(qs);
    qs.lpszServiceInstanceName = const_cast<LPWSTR>(L"Rig PK RG01 Control");
    qs.lpServiceClassId = const_cast<GUID*>(&localAddr.serviceClassId);
    qs.lpszComment = const_cast<LPWSTR>(L"Rig PK Bluetooth RG01 control channel");
    qs.dwNameSpace = NS_BTH;
    qs.dwNumberOfCsAddrs = 1;
    qs.lpcsaBuffer = &addrInfo;

    if (WSASetServiceW(&qs, RNRSERVICE_REGISTER, 0) == SOCKET_ERROR) {
        const int err = WSAGetLastError();
        // Not fatal: log and continue listening (some clients may connect by port)
        riglog::warn("RigBtBridge: SDP register failed err=" + std::to_string(err) + " (RFCOMM listen still active)");
        sdpRegistered_ = false;
    } else {
        sdpRegistered_ = true;
        riglog::info("RigBtBridge: SDP SPP service registered (UUID 00001101-0000-1000-8000-00805F9B34FB)");
    }

    if (::listen(s, SOMAXCONN) == SOCKET_ERROR) {
        const int err = WSAGetLastError();
        setError("BT listen failed: " + std::to_string(err));
        riglog::warn("RigBtBridge: " + lastError());
        if (sdpRegistered_) { WSASetServiceW(&qs, RNRSERVICE_DELETE, 0); sdpRegistered_ = false; }
        closesocket(s);
        WSACleanup();
        return false;
    }

    listenSock_ = asHandle(s);
    running_.store(true);
    acceptThread_ = std::thread(&RigBtBridge::acceptLoop, this, listenSock_);
    riglog::info("RigBtBridge: listening (RFCOMM control, RG01 framing)");
    return true;
#else
    setError("Bluetooth not supported on this platform");
    return false;
#endif
}

void RigBtBridge::stop() {
#ifdef _WIN32
    if (!running_.exchange(false) && listenSock_ == 0) return;
    SOCKET ls = asSocket(listenSock_);
    if (ls != 0 && ls != INVALID_SOCKET) {
        ::shutdown(ls, SD_BOTH);
        ::closesocket(ls);
    }
    listenSock_ = 0;

    {
        std::lock_guard<std::mutex> lock(clientsMutex_);
        for (std::uintptr_t c : clients_) {
            SOCKET cs = asSocket(c);
            if (cs != 0 && cs != INVALID_SOCKET) { ::shutdown(cs, SD_BOTH); ::closesocket(cs); }
        }
        clients_.clear();
    }

    if (acceptThread_.joinable()) acceptThread_.join();

    if (sdpRegistered_) {
        // Re-registering delete needs a query set; simplest is to just note it.
        // (SDP entry is removed on socket close/process exit in practice.)
        sdpRegistered_ = false;
    }
    WSACleanup();
    riglog::info("RigBtBridge: stopped");
#endif
}

void RigBtBridge::acceptLoop(std::uintptr_t listenSocket) {
#ifdef _WIN32
    SOCKET ls = asSocket(listenSocket);
    while (running_.load()) {
        if (!readable(ls, 500)) continue;
        SOCKADDR_BTH peer{}; int peerLen = sizeof(peer);
        SOCKET c = ::accept(ls, reinterpret_cast<SOCKADDR*>(&peer), &peerLen);
        if (c == INVALID_SOCKET) continue;
        char addr[64] = {};
        std::snprintf(addr, sizeof(addr), "%012llX", static_cast<unsigned long long>(peer.btAddr));
        riglog::info(std::string("RigBtBridge: accept peer=") + addr + " port=" + std::to_string(peer.port));
        // larger send timeout for big RG01 frames (preset.list pages) over RFCOMM
    {
        DWORD rt = 2000; DWORD st = 5000;
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rt), sizeof(rt));
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&st), sizeof(st));
    }
    trackClient(asHandle(c));
        std::thread([this, c, peerStr = std::string(addr)]() {
            clientLoop(asHandle(c));
            untrackClient(asHandle(c));
            ::closesocket(c);
            riglog::info("RigBtBridge: disconnect peer=" + peerStr);
        }).detach();
    }
#else
    (void)listenSocket;
#endif
}

void RigBtBridge::clientLoop(std::uintptr_t socketHandle) {
#ifdef _WIN32
    SOCKET s = asSocket(socketHandle);
    std::string buffer;
    char chunk[4096];

    auto sendState = [&]() -> bool {
        RigJson cmd = RigJson::makeObject();
        cmd.set("type", RigJson::makeString("cmd"));
        cmd.set("op", RigJson::makeString("engine.state"));
        cmd.set("ts", RigJson::makeNumber(0));
        cmd.set("data", RigJson::makeObject());
        const std::string reply = bus_.submitAndWait(cmd.dump(), 5000);
        const std::string frame = rg01Pack(reply);
        return sendAll(s, frame.data(), frame.size());
    };

    // initial push
    if (!sendState()) return;
    auto lastPush = std::chrono::steady_clock::now();

    while (running_.load()) {
        if (readable(s, 200)) {
            const int got = ::recv(s, chunk, sizeof(chunk), 0);
            if (got == 0) return;
            if (got < 0) {
                const int err = WSAGetLastError();
                if (err == WSAETIMEDOUT) { /* fall through to periodic push */ }
                else { riglog::warn("RigBtBridge: recv err=" + std::to_string(err)); return; }
            } else {
                buffer.append(chunk, static_cast<std::size_t>(got));
                std::string json;
                std::size_t consumed = 0;
                while (rg01Unpack(buffer, json, consumed)) {
                    buffer.erase(0, consumed);
                    RigJson msg;
                    if (!RigJson::parse(json, msg)) continue;
                    const std::string type = msg.findString("type");
                    if (type == "ping") {
                        const RigJson* data = msg.find("data");
                        const double seq = data ? data->findNumber("seq", 0.0) : 0.0;
                        const std::string rep = rg01Pack(pingReplyJson(seq));
                        if (!sendAll(s, rep.data(), rep.size())) return;
                    } else if (type == "cmd" || !msg.findString("op").empty()) {
                        const std::string op = msg.findString("op");
                        if (op == "preset.load" || op == "param.set" || op == "preset.next" || op == "preset.prev" || op == "engine.set_toggle") {
                            riglog::info("RigBtBridge: cmd op=" + op);
                        }
                        const std::string reply = bus_.submitAndWait(json, 10000);
                        if (op == "preset.load" || op == "param.set") {
                            RigJson rj; if (RigJson::parse(reply, rj)) {
                                const RigJson* data = rj.find("data");
                                const bool ok = data ? data->findBool("ok", false) : false;
                                riglog::info(std::string("RigBtBridge: cmd op=") + op + " ok=" + (ok ? "true" : "false"));
                            }
                        }
                        // Page preset.list to keep RFCOMM frames transport-safe.
                        if (op == "preset.list" || op == "presets") {
                            const RigJson* d = msg.find("data");
                            const int reqOffset = d ? static_cast<int>(d->findNumber("offset", 0.0)) : 0;
                            const int reqLimit  = d ? static_cast<int>(d->findNumber("limit", 200.0)) : 200;
                            RigJson fullR;
                            if (RigJson::parse(reply, fullR)) {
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
                                    const std::string paged = rep.dump();
                                    riglog::info("RigBtBridge: preset.list total=" + std::to_string(total) + " offset=" + std::to_string(start) + " sent=" + std::to_string((end>start)?(end-start):0));
                                    const std::string frame = rg01Pack(paged);
                                    if (!sendAll(s, frame.data(), frame.size())) { riglog::warn("RigBtBridge: send failed op=preset.list"); return; }
                                    continue;
                                }
                            }
                        }
                        const std::string frame = rg01Pack(reply);
                        if (!sendAll(s, frame.data(), frame.size())) { riglog::warn("RigBtBridge: send failed op=" + op); return; }
                    }
                }
                // guard
                if (buffer.size() > 2 * 1024 * 1024) { riglog::warn("RigBtBridge: buffer overflow, drop client"); return; }
            }
        }
        const auto now = std::chrono::steady_clock::now();
        if (now - lastPush >= std::chrono::milliseconds(200)) {
            lastPush = now;
            if (!sendState()) return;
        }
    }
#else
    (void)socketHandle;
#endif
}
