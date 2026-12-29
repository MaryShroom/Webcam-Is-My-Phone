#pragma once

#include "decoder.hpp"
#include "transform.hpp"

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <mutex>

namespace wimp {

struct ControlState {
    std::atomic<int> rotation_deg{0};
    std::atomic<bool> mirror_horizontal{false};
    std::atomic<bool> letterbox{true};
    std::atomic<int> backend{static_cast<int>(DecodeBackend::Software)};
    std::atomic<bool> stream_live{false};
    std::atomic<uint64_t> frames_written{0};
    std::atomic<int> camera_facing{0};       // 0 = back, 1 = front
    std::atomic<int> back_cam_index{0};
    std::atomic<int> back_cam_count{1};
    std::atomic<int> pending_cam_action{0};  // 0 = none, 1 = toggle, 2 = cycle_back, 3 = set_front, 4 = set_back
    std::mutex serial_mtx;
    std::string adb_serial;
    std::atomic<uint64_t> serial_epoch{0};
    std::atomic<bool> rearm_adb_requested{false};
};

class ControlServer {
public:
    ControlServer() = default;
    ~ControlServer();

    ControlServer(const ControlServer&) = delete;
    ControlServer& operator=(const ControlServer&) = delete;

    static std::string default_socket_path();

    bool start(const std::string& socket_path, ControlState& state);
    void stop();
    bool is_running() const noexcept { return running_.load(std::memory_order_acquire); }

private:
    void accept_loop();
    void handle_client(int client_fd);
    std::string execute_command(const std::string& line);

    std::string socket_path_;
    ControlState* state_ = nullptr;
    int listen_fd_ = -1;
    std::atomic<bool> running_{false};
    std::thread thread_;
};

} // namespace wimp
