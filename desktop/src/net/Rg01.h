#pragma once

#include <cstddef>
#include <string>

// RG01 framing identical to legacy_python/src/rigpk/net_proto.py:
//   "RG01" (4 bytes) + little-endian u32 payload length + JSON payload.
// Audio payloads are s16le PCM carried base64 inside the audio JSON.
std::string rg01Pack(const std::string& jsonPayload);

// On a complete frame: copies payload to jsonOut, sets consumed to the
// frame size and returns true. On incomplete/invalid data returns false
// with consumed == 0 (caller keeps the buffer), mirroring unpack_msg.
bool rg01Unpack(const std::string& buffer, std::string& jsonOut, std::size_t& consumed);

std::string base64Encode(const void* data, std::size_t len);
std::string base64Decode(const std::string& text);  // empty on invalid input

// s16le <-> float conversion helpers for the phone audio path.
float s16ToFloat(short v);
short floatToS16(float v);
