#pragma once

#include <cstdint>
#include <vector>
#include <mutex>
#include <condition_variable>
#include <optional>
#include <array>

enum class FrameType : uint8_t {
    CTRL = 0,
    NON_IDR = 1,
    IDR = 5,
    SPS = 7,
    PPS = 8,
    AUD = 9,
};

struct AccessUnit {
    uint64_t seq = 0;
    uint64_t pts_us = 0;
    bool is_idr = false;
    bool has_sps_pps = false;
    std::vector<uint8_t> annexb; // Start-code prefixed NALs
};

struct CtrlPacket {
    std::vector<uint8_t> payload;
};
