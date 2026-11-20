#include "protocol.hpp"
#include <algorithm>
#include <cmath>

namespace phone {
static void need(View b, size_t n) {
    if (b.size() != n) throw ProtocolError("invalid field length");
}
uint16_t be16(View b) { need(b, 2); return uint16_t((b[0] << 8) | b[1]); }
uint32_t be32(View b) { need(b, 4); uint32_t v = 0; for (auto c : b) v = (v << 8) | c; return v; }
uint64_t be64(View b) { need(b, 8); uint64_t v = 0; for (auto c : b) v = (v << 8) | c; return v; }
void put(Bytes& b, uint64_t v, unsigned n) { for (unsigned i = n; i; --i) b.push_back(uint8_t(v >> ((i - 1) * 8))); }
std::string deviceName(View b) {
    need(b, 64);
    auto end = std::find(b.begin(), b.end(), 0);
    if (end == b.end()) throw ProtocolError("device name has no terminator");
    return {b.begin(), end};
}
Codec parseCodec(View b, bool video) {
    auto v = be32(b);
    if (v == 1) throw ProtocolError("server stream configuration error");
    if (!v && !video) return Codec::Disabled;
    if (video && v == 0x68323634) return Codec::H264;
    if (video && v == 0x68323635) return Codec::H265;
    if (!video && v == 0x6f707573) return Codec::Opus;
    throw ProtocolError("unsupported codec id: " + std::to_string(v));
}
Header parseHeader(View b, bool video) {
    need(b, 12);
    Header h;
    h.session = (b[0] & 0x80) != 0;
    if (h.session) {
        if (!video || (be32(b.first(4)) & ~0x80000001U)) throw ProtocolError("invalid session flags");
        h.clientResize = b[3] & 1;
        h.width = be32(b.subspan(4, 4)); h.height = be32(b.subspan(8, 4));
        if (!h.width || !h.height || h.width > 16384 || h.height > 16384) throw ProtocolError("invalid session dimensions");
    } else {
        auto flags = be64(b.first(8));
        h.config = flags & (1ULL << 62); h.key = flags & (1ULL << 61);
        h.pts = flags & ((1ULL << 61) - 1);
        h.size = be32(b.subspan(8, 4));
        if (!h.size || h.size > 64 * 1024 * 1024) throw ProtocolError("invalid media packet size");
    }
    return h;
}
static void position(Bytes& b, Position p) { put(b,p.x,4); put(b,p.y,4); put(b,p.width,2); put(b,p.height,2); }
Bytes key(uint8_t action, uint32_t code, uint32_t repeat, uint32_t meta) {
    Bytes b{0, action}; put(b,code,4); put(b,repeat,4); put(b,meta,4); return b;
}
Bytes text(std::string value) {
    // Same UTF-8 boundary truncation and 300-byte limit as control_msg.c.
    size_t n = std::min<size_t>(300, value.size());
    if (n < value.size()) while (n && (uint8_t(value[n]) & 0xc0) == 0x80) --n;
    Bytes b{1}; put(b,n,4); b.insert(b.end(),value.begin(),value.begin()+n); return b;
}
Bytes touch(uint8_t action, Position p, uint16_t pressure, uint32_t actionButton, uint32_t buttons) {
    Bytes b{2,action}; put(b,UINT64_MAX,8); position(b,p); put(b,pressure,2); put(b,actionButton,4); put(b,buttons,4); return b;
}
Bytes scroll(Position p, float horizontal, float vertical, uint32_t buttons) {
    auto fixed = [](float v) { return uint16_t(int16_t(std::clamp(int(std::clamp(v/16, -1.0f, 1.0f)*32768),-32768,32767))); };
    Bytes b{3}; position(b,p); put(b,fixed(horizontal),2); put(b,fixed(vertical),2); put(b,buttons,4); return b;
}
Bytes back(uint8_t action) { return {4,action}; }
Bytes displayPower(bool on) { return {10,uint8_t(on)}; }
Bytes ack(uint64_t received, uint32_t audioBufferMs) { Bytes b{1,0,0,0}; put(b,received,8); put(b,audioBufferMs,4); return b; }
size_t deviceMessagePrefixSize(uint8_t type) {
    switch(type) { case 0: case 2: return 4; case 1: return 8; default: throw ProtocolError("unknown device control message"); }
}
size_t deviceMessagePayloadSize(uint8_t type, View prefix) {
    need(prefix,deviceMessagePrefixSize(type));
    size_t size = type == 0 ? be32(prefix) : type == 2 ? be16(prefix.subspan(2,2)) : 0;
    if (size > (1 << 18) - 5) throw ProtocolError("oversized device control message");
    return size;
}
}
