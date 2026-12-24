#include "net/Rg01.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace {
constexpr char kMagic[] = "RG01";
constexpr std::size_t kHeaderSize = 8;
constexpr std::uint32_t kMaxPayload = 16 * 1024 * 1024;

void appendLe32(std::string& out, std::uint32_t v) {
    out += static_cast<char>(v & 0xFF);
    out += static_cast<char>((v >> 8) & 0xFF);
    out += static_cast<char>((v >> 16) & 0xFF);
    out += static_cast<char>((v >> 24) & 0xFF);
}
std::uint32_t readLe32(const char* p) {
    const auto* u = reinterpret_cast<const unsigned char*>(p);
    return static_cast<std::uint32_t>(u[0]) | (static_cast<std::uint32_t>(u[1]) << 8) |
           (static_cast<std::uint32_t>(u[2]) << 16) | (static_cast<std::uint32_t>(u[3]) << 24);
}

const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
int b64Value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}
}  // namespace

std::string rg01Pack(const std::string& jsonPayload) {
    std::string out;
    out.reserve(kHeaderSize + jsonPayload.size());
    out.append(kMagic, 4);
    appendLe32(out, static_cast<std::uint32_t>(jsonPayload.size()));
    out += jsonPayload;
    return out;
}

bool rg01Unpack(const std::string& buffer, std::string& jsonOut, std::size_t& consumed) {
    consumed = 0;
    if (buffer.size() < kHeaderSize) return false;
    if (std::memcmp(buffer.data(), kMagic, 4) != 0) return false;
    const std::uint32_t len = readLe32(buffer.data() + 4);
    if (len > kMaxPayload) return false;
    if (buffer.size() < kHeaderSize + len) return false;
    jsonOut.assign(buffer.data() + kHeaderSize, len);
    consumed = kHeaderSize + len;
    return true;
}

std::string base64Encode(const void* data, std::size_t len) {
    const auto* p = static_cast<const unsigned char*>(data);
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (std::size_t i = 0; i < len; i += 3) {
        const std::size_t rem = len - i;
        const std::uint32_t a = p[i];
        const std::uint32_t b = rem > 1 ? p[i + 1] : 0;
        const std::uint32_t c = rem > 2 ? p[i + 2] : 0;
        out += kB64[a >> 2];
        out += kB64[((a & 3) << 4) | (b >> 4)];
        out += rem > 1 ? kB64[((b & 15) << 2) | (c >> 6)] : '=';
        out += rem > 2 ? kB64[c & 63] : '=';
    }
    return out;
}

std::string base64Decode(const std::string& text) {
    std::string out;
    out.reserve(text.size() * 3 / 4);
    int vals[4];
    int n = 0;
    for (char c : text) {
        if (c == '=') break;
        const int v = b64Value(c);
        if (v < 0) continue;  // skip whitespace/junk tolerant like the python decoder
        vals[n++] = v;
        if (n == 4) {
            out += static_cast<char>((vals[0] << 2) | (vals[1] >> 4));
            out += static_cast<char>(((vals[1] & 15) << 4) | (vals[2] >> 2));
            out += static_cast<char>(((vals[2] & 3) << 6) | vals[3]);
            n = 0;
        }
    }
    if (n == 2) {
        out += static_cast<char>((vals[0] << 2) | (vals[1] >> 4));
    } else if (n == 3) {
        out += static_cast<char>((vals[0] << 2) | (vals[1] >> 4));
        out += static_cast<char>(((vals[1] & 15) << 4) | (vals[2] >> 2));
    }
    return out;
}

float s16ToFloat(short v) { return static_cast<float>(v) / 32768.0f; }

short floatToS16(float v) {
    const float clamped = (std::max)(-1.0f, (std::min)(1.0f, v));
    return static_cast<short>(clamped * 32767.0f);
}
