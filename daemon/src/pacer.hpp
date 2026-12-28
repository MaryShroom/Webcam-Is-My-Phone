#pragma once

#include "v4l2_sink.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <vector>

namespace wimp {
    class ShmPreviewWriter;
    struct ControlState;
} // namespace wimp

struct SharedFrameSlot {
    std::mutex mtx;
    std::vector<uint8_t> latest_bgr4;
    std::chrono::steady_clock::time_point last_live_tp{};
    bool has_live = false;
};

void run_pacer_loop(V4l2Sink& sink,
                    SharedFrameSlot& slot,
                    std::atomic<bool>& running,
                    wimp::ShmPreviewWriter* preview = nullptr,
                    wimp::ControlState* ctrl_state = nullptr);
