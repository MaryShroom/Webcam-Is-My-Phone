#include "control_client.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace wimp_gui {

ControlClient::ControlClient(std::string socket_path)
: socket_path_(std::move(socket_path)) {}

std::string ControlClient::default_socket_path() {
    if (const char* xdg = std::getenv("XDG_RUNTIME_DIR"); xdg && *xdg != '\0') {
        return std::string(xdg) + "/wimp.sock";
    }
    return "/tmp/wimp-" + std::to_string(::geteuid()) + ".sock";
}

bool ControlClient::send_command(const std::string& cmd, std::string& reply, std::string* err) {
    int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        if (err) *err = std::strerror(errno);
        return false;
    }

    timeval tv{.tv_sec = 1, .tv_usec = 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (socket_path_.size() >= sizeof(addr.sun_path)) {
        ::close(fd);
        if (err) *err = "socket path too long";
        return false;
    }
    std::memcpy(addr.sun_path, socket_path_.c_str(), socket_path_.size() + 1);

    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        if (err) *err = std::strerror(errno);
        ::close(fd);
        return false;
    }

    std::string line = cmd + "\n";
    size_t sent = 0;
    while (sent < line.size()) {
        ssize_t n = ::send(fd, line.data() + sent, line.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            if (err) *err = std::strerror(errno);
            ::close(fd);
            return false;
        }
        sent += static_cast<size_t>(n);
    }

    reply.clear();
    char buf[512];
    while (true) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        reply.append(buf, static_cast<size_t>(n));
        if (reply.find('\n') != std::string::npos) break;
    }
    ::close(fd);

    while (!reply.empty() && (reply.back() == '\n' || reply.back() == '\r')) {
        reply.pop_back();
    }
    return reply.rfind("OK", 0) == 0;
}

bool ControlClient::get_status(DaemonStatus& out, std::string* err) {
    std::string reply;
    if (!send_command("GET_STATUS", reply, err)) {
        out.ok = false;
        return false;
    }

    out = DaemonStatus{};
    out.ok = true;
    out.raw = reply;

    std::istringstream iss(reply);
    std::string tok;
    iss >> tok; // "OK"

    auto parse_int = [](const std::string& s, int fallback) -> int {
        try {
            size_t idx = 0;
            const int v = std::stoi(s, &idx, 10);
            return (idx == s.size()) ? v : fallback;
        } catch (...) {
            return fallback;
        }
    };

    auto parse_u64 = [](const std::string& s, uint64_t fallback) -> uint64_t {
        try {
            size_t idx = 0;
            const auto v = std::stoull(s, &idx, 10);
            return (idx == s.size()) ? v : fallback;
        } catch (...) {
            return fallback;
        }
    };

    while (iss >> tok) {
        const auto eq = tok.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = tok.substr(0, eq);
        const std::string v = tok.substr(eq + 1);
        if (k == "rotation") out.rotation = parse_int(v, out.rotation);
        else if (k == "mirror") out.mirror = (v == "1");
        else if (k == "letterbox") out.letterbox = (v == "1");
        else if (k == "backend") out.backend = v;
        else if (k == "live") out.live = (v == "1");
        else if (k == "frames") out.frames = parse_u64(v, out.frames);
        else if (k == "cam_facing") out.cam_facing = v;
        else if (k == "back_idx") out.back_idx = parse_int(v, out.back_idx);
        else if (k == "back_cams") out.back_cams = std::max(1, parse_int(v, out.back_cams));
    }
    return true;
}

} // namespace wimp_gui
