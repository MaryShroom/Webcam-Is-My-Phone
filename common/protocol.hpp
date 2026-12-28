#pragma once

#include <array>
#include <cstdint>
#include <cstring>

namespace mycam {

inline constexpr std::array<char, 4> kMagic{'M', 'C', 'A', 'M'};
inline constexpr uint16_t kProtoVersionMajor = 2;
inline constexpr uint16_t kProtoVersionMinor = 0;

enum class MsgType : uint16_t {
    Hello   = 1,
    Ack     = 2,
    SpsPps  = 3,
    Idr     = 4,
    PFrame  = 5,
    Ctrl    = 6,
    Ping    = 7,
    Pong    = 8,
};

enum Flags : uint32_t {
    FlagNone      = 0,
    FlagKeyFrame  = 1u << 0,
    FlagCodecHevc = 1u << 1,
    FlagEndStream = 1u << 2,
};

// Wire layout (24 bytes, big-endian network order for multi-byte integers):
// [0..3]   magic[4]     = "MCAM"
// [4..5]   msg_type     (uint16_t)
// [6..9]   flags        (uint32_t)
// [10..17] pts_us       (uint64_t)
// [18..21] payload_len  (uint32_t)
// [22..23] reserved     (uint16_t, 0)
inline constexpr size_t kHeaderSize = 24;

struct PacketHeader {
    std::array<char, 4> magic = kMagic;
    MsgType msg_type = MsgType::Ping;
    uint32_t flags = FlagNone;
    uint64_t pts_us = 0;
    uint32_t payload_len = 0;
    uint16_t reserved = 0;
};

inline uint16_t load_be16(const uint8_t* p) {
    return static_cast<uint16_t>((uint16_t(p[0]) << 8) | uint16_t(p[1]));
}

inline uint32_t load_be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
    (uint32_t(p[2]) << 8)  | uint32_t(p[3]);
}

inline uint64_t load_be64(const uint8_t* p) {
    return (uint64_t(p[0]) << 56) | (uint64_t(p[1]) << 48) |
    (uint64_t(p[2]) << 40) | (uint64_t(p[3]) << 32) |
    (uint64_t(p[4]) << 24) | (uint64_t(p[5]) << 16) |
    (uint64_t(p[6]) << 8)  | uint64_t(p[7]);
}

inline void store_be16(uint8_t* p, uint16_t v) {
    p[0] = uint8_t(v >> 8);
    p[1] = uint8_t(v);
}

inline void store_be32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v >> 24);
    p[1] = uint8_t(v >> 16);
    p[2] = uint8_t(v >> 8);
    p[3] = uint8_t(v);
}

inline void store_be64(uint8_t* p, uint64_t v) {
    p[0] = uint8_t(v >> 56);
    p[1] = uint8_t(v >> 48);
    p[2] = uint8_t(v >> 40);
    p[3] = uint8_t(v >> 32);
    p[4] = uint8_t(v >> 24);
    p[5] = uint8_t(v >> 16);
    p[6] = uint8_t(v >> 8);
    p[7] = uint8_t(v);
}

inline void encode_header(const PacketHeader& h, uint8_t out[kHeaderSize]) {
    std::memcpy(out, h.magic.data(), 4);
    store_be16(out + 4, static_cast<uint16_t>(h.msg_type));
    store_be32(out + 6, h.flags);
    store_be64(out + 10, h.pts_us);
    store_be32(out + 18, h.payload_len);
    store_be16(out + 22, h.reserved);
}

inline bool decode_header(const uint8_t in[kHeaderSize], PacketHeader& out) {
    std::memcpy(out.magic.data(), in, 4);
    if (out.magic != kMagic) return false;
    out.msg_type    = static_cast<MsgType>(load_be16(in + 4));
    out.flags       = load_be32(in + 6);
    out.pts_us      = load_be64(in + 10);
    out.payload_len = load_be32(in + 18);
    out.reserved    = load_be16(in + 22);
    return true;
}

} // namespace mycam
