#pragma once

#include <cstdint>
#include <string>

namespace wimp_gui {

struct DaemonStatus {
    bool ok = false;
    int rotation = 0;
    bool mirror = false;
    bool letterbox = true;
    std::string backend = "unknown";
    bool live = false;
    uint64_t frames = 0;
    std::string raw;
    std::string cam_facing = "back";
    int back_idx = 0;
    int back_cams = 1;
};

class ControlClient {
public:
    explicit ControlClient(std::string socket_path = default_socket_path());

    static std::string default_socket_path();
    const std::string& socket_path() const noexcept { return socket_path_; }

    bool send_command(const std::string& cmd, std::string& reply, std::string* err = nullptr);
    bool get_status(DaemonStatus& out, std::string* err = nullptr);

private:
    std::string socket_path_;
};

} // namespace wimp_gui
