#include "protocol.hpp"
#include "usb_watcher.hpp"

#include <algorithm>
#include <array>
#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

constexpr uint16_t kDefaultPort = 5555;
constexpr uint32_t kMaxPayloadBytes = 16u * 1024u * 1024u;

std::atomic<bool> g_running{true};

void handle_signal(int) {
    g_running.store(false, std::memory_order_relaxed);
}

void print_usage(const char* argv0) {
    std::cerr << "Usage: " << argv0 << " [options]\n"
    << "  --serial <id>     ADB device serial\n"
    << "  --adb-forward     Manage adb forward via libudev watcher\n"
    << "  --port <port>     Loopback TCP port (default: 5555)\n"
    << "  --dump-h264       Write Annex-B payloads (SPS_PPS/IDR/P_FRAME) to stdout\n"
    << "  --help            Show this help\n";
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
    tv.tv_sec = 10;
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
    std::cerr << "[proto] handshake OK (payload=\"" << note << "\")\n";
    return true;
}

} // namespace

int main(int argc, char** argv) {
    std::string serial;
    bool manage_adb_forward = false;
    bool dump_h264 = false;
    uint16_t port = kDefaultPort;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--serial" && i + 1 < argc) {
            serial = argv[++i];
        } else if (arg == "--adb-forward") {
            manage_adb_forward = true;
        } else if (arg == "--dump-h264") {
            dump_h264 = true;
        } else if (arg == "--port" && i + 1 < argc) {
            port = static_cast<uint16_t>(std::stoi(argv[++i]));
        } else if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        }
    }

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    std::signal(SIGPIPE, SIG_IGN);

    UsbForwardWatcher watcher(serial, port, "mycam");
    if (manage_adb_forward) watcher.start();

    constexpr int kRearmAfterConnectFails = 4;
    int connect_failures = 0;
    int backoff_ms = 250;

    while (g_running.load(std::memory_order_relaxed)) {
        const int fd = connect_loopback("127.0.0.1", port);
        if (fd < 0) {
            ++connect_failures;
            if (manage_adb_forward && connect_failures >= kRearmAfterConnectFails) {
                watcher.request_rearm("net-retry");
                connect_failures = 0;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(backoff_ms));
            backoff_ms = std::min(backoff_ms * 2, 3000);
            continue;
        }

        connect_failures = 0;
        backoff_ms = 250;

        if (!perform_handshake(fd)) {
            std::cerr << "[net] handshake failed, closing socket\n";
            ::close(fd);
            if (manage_adb_forward) watcher.request_rearm("handshake-failed");
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        while (g_running.load(std::memory_order_relaxed)) {
            std::array<uint8_t, mycam::kHeaderSize> hdr_wire{};
            if (!recv_exact(fd, hdr_wire.data(), hdr_wire.size())) {
                std::cerr << "[net] peer disconnected, reconnecting...\n";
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

            switch (hdr.msg_type) {
                case mycam::MsgType::SpsPps:
                case mycam::MsgType::Idr:
                case mycam::MsgType::PFrame:
                    if (dump_h264 && !payload.empty()) {
                        std::fwrite(payload.data(), 1, payload.size(), stdout);
                        std::fflush(stdout);
                    }
                    break;
                case mycam::MsgType::Ping: {
                    mycam::PacketHeader pong = hdr;
                    pong.msg_type = mycam::MsgType::Pong;
                    pong.payload_len = 0;
                    std::array<uint8_t, mycam::kHeaderSize> pong_wire{};
                    mycam::encode_header(pong, pong_wire.data());
                    if (!send_all(fd, pong_wire.data(), pong_wire.size())) {
                        g_running.store(false, std::memory_order_relaxed);
                    }
                    break;
                }
                default:
                    break;
            }
        }

        ::close(fd);
        if (manage_adb_forward) watcher.request_rearm("peer-eof");
    }

    watcher.stop();
    return 0;
}
