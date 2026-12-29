#include "control_server.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string_view>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace wimp {
namespace {

std::string trim_crlf(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
    return s;
}

bool write_all(int fd, std::string_view data) {
    size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n > 0) {
            sent += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
    return true;
}

const char* backend_to_str(int code) {
    switch (static_cast<DecodeBackend>(code)) {
        case DecodeBackend::Cuda:     return "cuda";
        case DecodeBackend::Vaapi:    return "vaapi";
        case DecodeBackend::Software: return "software";
    }
    return "software";
}

} // namespace

std::string ControlServer::default_socket_path() {
    if (const char* xdg = std::getenv("XDG_RUNTIME_DIR"); xdg && *xdg != '\0') {
        return std::string(xdg) + "/wimp.sock";
    }
    return "/tmp/wimp-" + std::to_string(::geteuid()) + ".sock";
}

ControlServer::~ControlServer() {
    stop();
}

bool ControlServer::start(const std::string& socket_path, ControlState& state) {
    stop();

    if (socket_path.empty()) {
        return false;
    }

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (socket_path.size() >= sizeof(addr.sun_path)) {
        std::cerr << "[wimp-ctrl] socket path too long: " << socket_path << "\n";
        return false;
    }

    int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        std::cerr << "[wimp-ctrl] socket() failed: " << std::strerror(errno) << "\n";
        return false;
    }

    // Remove stale socket file if left behind by a previous crash.
    ::unlink(socket_path.c_str());

    std::memcpy(addr.sun_path, socket_path.c_str(), socket_path.size() + 1);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "[wimp-ctrl] bind(" << socket_path << ") failed: " << std::strerror(errno) << "\n";
        ::close(fd);
        return false;
    }

    // Restrict socket to owner (and group if needed).
    ::chmod(socket_path.c_str(), 0660);

    if (::listen(fd, 8) < 0) {
        std::cerr << "[wimp-ctrl] listen() failed: " << std::strerror(errno) << "\n";
        ::close(fd);
        ::unlink(socket_path.c_str());
        return false;
    }

    socket_path_ = socket_path;
    state_ = &state;
    listen_fd_ = fd;
    running_.store(true, std::memory_order_release);
    thread_ = std::thread(&ControlServer::accept_loop, this);
    return true;
}

void ControlServer::stop() {
    running_.store(false, std::memory_order_release);

    if (listen_fd_ >= 0) {
        ::shutdown(listen_fd_, SHUT_RDWR);
        ::close(listen_fd_);
        listen_fd_ = -1;
    }

    if (thread_.joinable()) {
        thread_.join();
    }

    if (!socket_path_.empty()) {
        ::unlink(socket_path_.c_str());
        socket_path_.clear();
    }

    state_ = nullptr;
}

void ControlServer::accept_loop() {
    while (running_.load(std::memory_order_acquire)) {
        pollfd pfd{};
        pfd.fd = listen_fd_;
        pfd.events = POLLIN;

        const int rc = ::poll(&pfd, 1, 200);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0 || (pfd.revents & POLLIN) == 0) {
            continue;
        }

        int client_fd = ::accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
        if (client_fd < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            if (!running_.load(std::memory_order_acquire)) break;
            continue;
        }

        handle_client(client_fd);
        ::close(client_fd);
    }
}

void ControlServer::handle_client(int client_fd) {
    std::string buffer;
    char chunk[512];

    while (running_.load(std::memory_order_acquire)) {
        const ssize_t n = ::recv(client_fd, chunk, sizeof(chunk), 0);
        if (n <= 0) {
            break;
        }
        buffer.append(chunk, static_cast<size_t>(n));

        size_t pos = 0;
        while ((pos = buffer.find('\n')) != std::string::npos) {
            std::string line = trim_crlf(buffer.substr(0, pos));
            buffer.erase(0, pos + 1);
            if (line.empty()) continue;

            const std::string reply = execute_command(line) + "\n";
            if (!write_all(client_fd, reply)) {
                return;
            }
        }
    }
}

std::string ControlServer::execute_command(const std::string& line) {
    if (!state_) {
        return "ERR not_initialized";
    }

    std::istringstream iss(line);
    std::string cmd;
    iss >> cmd;

    if (cmd == "PING") {
        return "OK PONG";
    }

    if (cmd == "GET_STATUS") {
        std::ostringstream out;
        out << "OK "
            << "rotation=" << state_->rotation_deg.load(std::memory_order_relaxed) << " "
            << "mirror=" << (state_->mirror_horizontal.load(std::memory_order_relaxed) ? 1 : 0) << " "
            << "letterbox=" << (state_->letterbox.load(std::memory_order_relaxed) ? 1 : 0) << " "
            << "cam_facing=" << (state_->camera_facing.load(std::memory_order_relaxed) == 1 ? "front" : "back") << " "
            << "back_idx=" << state_->back_cam_index.load(std::memory_order_relaxed) << " "
            << "back_cams=" << state_->back_cam_count.load(std::memory_order_relaxed) << " "
            << "backend=" << backend_to_str(state_->backend.load(std::memory_order_relaxed)) << " "
            << "live=" << (state_->stream_live.load(std::memory_order_relaxed) ? 1 : 0) << " "
            << "frames=" << state_->frames_written.load(std::memory_order_relaxed);
        return out.str();
    }

    if (cmd == "TOGGLE_CAMERA") {
        const int prev = state_->camera_facing.load(std::memory_order_acquire);
        const int next = (prev == 1) ? 0 : 1;
        state_->camera_facing.store(next, std::memory_order_release);
        state_->pending_cam_action.store(1, std::memory_order_release);
        return std::string("OK cam_action=toggle cam_facing=") + (next == 1 ? "front" : "back");
    }

    if (cmd == "CYCLE_BACK_CAMERA") {
        const int count = std::max(1, state_->back_cam_count.load(std::memory_order_acquire));
        const int next_idx = (state_->back_cam_index.load(std::memory_order_acquire) + 1) % count;
        state_->camera_facing.store(0, std::memory_order_release);
        state_->back_cam_index.store(next_idx, std::memory_order_release);
        state_->pending_cam_action.store(2, std::memory_order_release);
        return "OK cam_action=cycle_back back_idx=" + std::to_string(next_idx);
    }

    if (cmd == "SET_CAMERA") {
        std::string mode;
        if (!(iss >> mode)) return "ERR invalid_camera";
        if (mode == "front") {
            state_->pending_cam_action.store(3, std::memory_order_release);
            state_->camera_facing.store(1, std::memory_order_release);
            return "OK cam_facing=front";
        }
        if (mode == "back") {
            state_->pending_cam_action.store(4, std::memory_order_release);
            state_->camera_facing.store(0, std::memory_order_release);
            return "OK cam_facing=back";
        }
        return "ERR invalid_camera";
    }

    if (cmd == "SET_ROTATION") {
        int deg = 0;
        if (!(iss >> deg) || (deg != 0 && deg != 90 && deg != 180 && deg != 270)) {
            return "ERR invalid_rotation";
        }
        state_->rotation_deg.store(deg, std::memory_order_release);
        return "OK rotation=" + std::to_string(deg);
    }

    if (cmd == "SET_MIRROR") {
        int val = -1;
        if (!(iss >> val) || (val != 0 && val != 1)) {
            return "ERR invalid_mirror";
        }
        state_->mirror_horizontal.store(val == 1, std::memory_order_release);
        return "OK mirror=" + std::to_string(val);
    }

    if (cmd == "SET_LETTERBOX") {
        int val = -1;
        if (!(iss >> val) || (val != 0 && val != 1)) {
            return "ERR invalid_letterbox";
        }
        state_->letterbox.store(val == 1, std::memory_order_release);
        return "OK letterbox=" + std::to_string(val);
    }

    if (cmd == "SET_SERIAL") {
        std::string serial;
        if (!(iss >> serial)) return "ERR invalid_serial";
        {
            std::lock_guard<std::mutex> lk(state_->serial_mtx);
            state_->adb_serial = serial;
        }
        state_->serial_epoch.fetch_add(1, std::memory_order_release);
        state_->rearm_adb_requested.store(true, std::memory_order_release);
        return "OK serial=" + serial;
    }

    if (cmd == "REARM_ADB") {
        state_->rearm_adb_requested.store(true, std::memory_order_release);
        return "OK rearm_queued";
    }

    return "ERR unknown_command";
}

} // namespace wimp
