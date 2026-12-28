#include "protocol.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <iostream>
#include <libudev.h>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

constexpr uint16_t kDefaultPort = 5555;
constexpr uint32_t kMaxPayloadBytes = 16u * 1024u * 1024u;

std::atomic<bool> g_running{true};
std::atomic<bool> g_usb_dirty{true};

void handle_signal(int) {
    g_running.store(false, std::memory_order_relaxed);
}

bool send_all(int fd, const uint8_t* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool recv_exact(int fd, uint8_t* data, size_t len) {
    size_t got = 0;
    while (got < len) {
        const ssize_t n = ::recv(fd, data + got, len - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) { // clean EOF / disconnect
            std::cerr << "[net] EOF after " << got << "/" << len << " bytes\n";
            return false;
        }
        got += static_cast<size_t>(n);
    }
    return true;
}

int connect_loopback(const char* ip, uint16_t port) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    timeval tv{};
    tv.tv_sec = 3;
    tv.tv_usec = 0;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, ip, &addr.sin_addr) != 1) {
        ::close(fd);
        return -1;
    }

    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

bool run_adb_forward(const std::string& serial, uint16_t port) {
    std::vector<std::string> args;
    args.push_back("adb");
    if (!serial.empty()) {
        args.push_back("-s");
        args.push_back(serial);
    }
    args.push_back("forward");
    args.push_back("tcp:" + std::to_string(port));
    args.push_back("localabstract:mycam");

    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (auto& s : args) argv.push_back(s.data());
    argv.push_back(nullptr);

    pid_t pid = ::fork();
    if (pid < 0) return false;
    if (pid == 0) {
        ::execvp("adb", argv.data());
        _exit(127);
    }

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return false;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

void udev_watch_thread() {
    udev* udev_ctx = udev_new();
    if (!udev_ctx) {
        std::cerr << "[udev] udev_new() failed; falling back to timer backoff\n";
        return;
    }

    udev_monitor* mon = udev_monitor_new_from_netlink(udev_ctx, "udev");
    if (!mon) {
        udev_unref(udev_ctx);
        return;
    }

    udev_monitor_filter_add_match_subsystem_devtype(mon, "usb", "usb_device");
    udev_monitor_enable_receiving(mon);
    const int mon_fd = udev_monitor_get_fd(mon);

    while (g_running.load(std::memory_order_relaxed)) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(mon_fd, &rfds);

        timeval tv{};
        tv.tv_sec = 1;
        tv.tv_usec = 0;

        const int rc = ::select(mon_fd + 1, &rfds, nullptr, nullptr, &tv);
        if (rc > 0 && FD_ISSET(mon_fd, &rfds)) {
            udev_device* dev = udev_monitor_receive_device(mon);
            if (dev) {
                const char* action = udev_device_get_action(dev);
                if (action && (std::strcmp(action, "add") == 0 ||
                    std::strcmp(action, "remove") == 0)) {
                    std::cout << "[udev] USB device " << action << "\n";
                g_usb_dirty.store(true, std::memory_order_release);
                    }
                    udev_device_unref(dev);
            }
        }
    }

    udev_monitor_unref(mon);
    udev_unref(udev_ctx);
}

bool perform_handshake(int fd) {
    mycam::PacketHeader hello{};
    hello.msg_type = mycam::MsgType::Hello;
    hello.flags = mycam::FlagNone;
    hello.pts_us = 0;
    hello.payload_len = 0;

    std::array<uint8_t, mycam::kHeaderSize> wire{};
    mycam::encode_header(hello, wire.data());
    if (!send_all(fd, wire.data(), wire.size())) {
        std::cerr << "[proto] send HELLO failed: " << std::strerror(errno) << "\n";
        return false;
    }
    std::array<uint8_t, mycam::kHeaderSize> resp_wire{};
    if (!recv_exact(fd, resp_wire.data(), resp_wire.size())) {
        std::cerr << "[proto] recv ACK failed: " << std::strerror(errno) << "\n";
        return false;
    }

    mycam::PacketHeader resp{};
    if (!mycam::decode_header(resp_wire.data(), resp)) {
        std::cerr << "[proto] invalid magic in handshake response\n";
        return false;
    }

    if (resp.payload_len > kMaxPayloadBytes) {
        std::cerr << "[proto] oversized payload_len=" << resp.payload_len << "\n";
        return false;
    }

    std::vector<uint8_t> payload(resp.payload_len);
    if (resp.payload_len > 0 && !recv_exact(fd, payload.data(), payload.size())) return false;

    if (resp.msg_type != mycam::MsgType::Ack) {
        std::cerr << "[proto] expected ACK, got " << static_cast<unsigned>(resp.msg_type) << "\n";
        return false;
    }

    std::string note(payload.begin(), payload.end());
    std::cout << "[proto] handshake OK (payload=\"" << note << "\")\n";
    return true;
}

} // namespace

int main(int argc, char** argv) {
    std::string serial;
    bool manage_adb_forward = false;
    uint16_t port = kDefaultPort;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--serial" && i + 1 < argc) {
            serial = argv[++i];
        } else if (arg == "--adb-forward") {
            manage_adb_forward = true;
        } else if (arg == "--port" && i + 1 < argc) {
            port = static_cast<uint16_t>(std::stoi(argv[++i]));
        }
    }

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    std::signal(SIGPIPE, SIG_IGN);

    std::thread udev_thread(udev_watch_thread);

    int backoff_ms = 250;
    while (g_running.load(std::memory_order_relaxed)) {
        if (manage_adb_forward && g_usb_dirty.exchange(false, std::memory_order_acq_rel)) {
            if (!run_adb_forward(serial, port))
                std::cerr << "[adb] forward re-arm failed (device offline?)\n";
        }

        const int fd = connect_loopback("127.0.0.1", port);
        if (fd < 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(backoff_ms));
            backoff_ms = std::min(backoff_ms * 2, 3000);
            continue;
        }

        backoff_ms = 250;
        if (!perform_handshake(fd)) {
            std::cerr << "[net] handshake failed, closing socket\n";
            ::close(fd);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        // Frame read loop (placeholder until Phase 2 feeds H.264/HEVC packets)
        while (g_running.load(std::memory_order_relaxed)) {
            std::array<uint8_t, mycam::kHeaderSize> hdr_wire{};
            if (!recv_exact(fd, hdr_wire.data(), hdr_wire.size())) {
                std::cout << "[net] peer disconnected, reconnecting...\n";
                break;
            }

            mycam::PacketHeader hdr{};
            if (!mycam::decode_header(hdr_wire.data(), hdr)) {
                std::cerr << "[proto] bad frame magic, resetting session\n";
                break;
            }
            if (hdr.payload_len > kMaxPayloadBytes) {
                std::cerr << "[proto] frame too large: " << hdr.payload_len << "\n";
                break;
            }

            std::vector<uint8_t> payload(hdr.payload_len);
            if (hdr.payload_len > 0 && !recv_exact(fd, payload.data(), payload.size())) break;

            if (hdr.msg_type == mycam::MsgType::Ping) {
                mycam::PacketHeader pong = hdr;
                pong.msg_type = mycam::MsgType::Pong;
                pong.payload_len = 0;
                std::array<uint8_t, mycam::kHeaderSize> pong_wire{};
                mycam::encode_header(pong, pong_wire.data());
                if (!send_all(fd, pong_wire.data(), pong_wire.size())) break;
            }
        }

        ::close(fd);
        g_usb_dirty.store(true, std::memory_order_release);
    }

    g_running.store(false, std::memory_order_release);
    if (udev_thread.joinable()) udev_thread.join();

    return 0;
}
