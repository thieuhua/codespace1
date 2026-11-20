#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace phone {
using Bytes = std::vector<uint8_t>;
using View = std::span<const uint8_t>;
struct ProtocolError : std::runtime_error { using runtime_error::runtime_error; };
uint16_t be16(View b);
uint32_t be32(View b);
uint64_t be64(View b);
void put(Bytes& b, uint64_t value, unsigned count);
std::string deviceName(View b);
enum class Codec { Disabled, H264, H265, Opus };
Codec parseCodec(View b, bool video);
struct Header {
    bool session{}, config{}, key{}, clientResize{};
    uint64_t pts{};
    uint32_t size{}, width{}, height{};
};
Header parseHeader(View b, bool video);
struct Position { uint32_t x{}, y{}; uint16_t width{}, height{}; };
Bytes key(uint8_t action, uint32_t code, uint32_t repeat = 0, uint32_t meta = 0);
Bytes text(std::string value);
Bytes touch(uint8_t action, Position p, uint16_t pressure, uint32_t actionButton, uint32_t buttons);
Bytes scroll(Position p, float horizontal, float vertical, uint32_t buttons = 0);
Bytes back(uint8_t action);
Bytes displayPower(bool on);
Bytes ack(uint64_t received, uint32_t audioBufferMs);
// Device-to-client control message prefix: returns bytes still to read after it.
size_t deviceMessagePrefixSize(uint8_t type);
size_t deviceMessagePayloadSize(uint8_t type, View prefix);
}
