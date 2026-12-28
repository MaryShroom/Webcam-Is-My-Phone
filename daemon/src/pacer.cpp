#include "pacer.hpp"
#include "control_server.hpp"
#include "shm_preview.hpp"

#include <algorithm>
#include <thread>

void run_pacer_loop(V4l2Sink& sink,
                    SharedFrameSlot& slot,
                    std::atomic<bool>& running,
                    wimp::ShmPreviewWriter* preview,
                    wimp::ControlState* ctrl_state) {
    const int w = 1280;
    const int h = 720;
    const auto offline_frame = V4l2Sink::make_offline_frame(w, h);
    const auto frame_period = std::chrono::milliseconds(1000 / 30);
    const auto offline_grace = std::chrono::milliseconds(600);

    std::vector<uint8_t> scratch(sink.frame_bytes());
    auto next_tick = std::chrono::steady_clock::now();

    while (running.load(std::memory_order_relaxed)) {
        const auto now = std::chrono::steady_clock::now();
        next_tick = std::max(next_tick + frame_period, now);

        const uint8_t* frame_ptr = offline_frame.data();
        bool is_live = false;
        {
            std::lock_guard<std::mutex> lk(slot.mtx);
            const auto age = now - slot.last_live_tp;
            if (slot.has_live && age <= offline_grace &&
                slot.latest_bgr4.size() == sink.frame_bytes()) {
                scratch = slot.latest_bgr4;
                frame_ptr = scratch.data();
                is_live = true;
            }
        }

        if (preview && preview->is_open()) {
            preview->publish(frame_ptr, sink.frame_bytes(), is_live);
        }

        const bool wrote = sink.write_frame(frame_ptr, sink.frame_bytes());
        if (ctrl_state) {
            ctrl_state->stream_live.store(is_live, std::memory_order_release);
            if (wrote) {
                ctrl_state->frames_written.fetch_add(1, std::memory_order_relaxed);
            }
        }

        std::this_thread::sleep_until(next_tick);
    }
}
