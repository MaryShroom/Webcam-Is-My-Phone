#pragma once

#include "decoder.hpp"
#include "transform.hpp"

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace wimp {

struct ControlState {
    std::atomic<int> rotation_deg{0};
    std::atomic<bool> mirror_horizontal{false};
    std::atomic<bool> letterbox{true};
    std::atomic<int> backend{static_cast<int>(DecodeBackend::Software)};
    std::atomic<bool> stream_live{false};
    std::atomic<uint64_t> frames_written{0};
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