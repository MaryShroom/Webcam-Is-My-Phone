#include "protocol.hpp"
#include "usb_watcher.hpp"
#include "control_server.hpp"
#include "decoder.hpp"
#include "pacer.hpp"
#include "shm_preview.hpp"
#include "transform.hpp"
#include "v4l2_sink.hpp"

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
#include <condition_variable>
#include <mutex>
#include <queue>
#include <poll.h>

namespace {

struct AccessUnit {
    mycam::MsgType type = mycam::MsgType::PFrame;
    uint64_t pts_us = 0;
    std::vector<uint8_t> data;
};

struct AccessUnitQueue {
    std::mutex mtx;
    std::condition_variable cv;
    std::queue<AccessUnit> q;
    bool flush_pending = false;
    bool closed = false;

    void push(AccessUnit au) {
        {
            std::lock_guard<std::mutex> lk(mtx);
            if (closed) return;
            // Drop stale backlog if the decoder falls behind; keep IDR/SPS_PPS priority.
            if (q.size() > 16 && au.type != mycam::MsgType::Idr && au.type != mycam::MsgType::SpsPps) {
                return;
            }
            q.push(std::move(au));
        }
        cv.notify_one();
    }

    void request_flush_and_drop_stale() {
        {
            std::lock_guard<std::mutex> lk(mtx);
            std::queue<AccessUnit> empty;
            q.swap(empty);
            flush_pending = true;
        }
        cv.notify_one();
    }

    bool pop(AccessUnit& out, bool& out_flush) {
        std::unique_lock<std::mutex> lk(mtx);
        cv.wait(lk, [&] { return closed || flush_pending || !q.empty(); });
        out_flush = flush_pending;
        flush_pending = false;
        if (q.empty()) {
            return !closed;
        }
        out = std::move(q.front());
        q.pop();
        return true;
    }

    void close() {
        {
            std::lock_guard<std::mutex> lk(mtx);
            closed = true;
        }
        cv.notify_all();
    }
};

RotationDeg to_rotation_deg(int deg) {
    switch (deg) {
        case 90:  return RotationDeg::Rot90;
        case 180: return RotationDeg::Rot180;
        case 270: return RotationDeg::Rot270;
        default:  return RotationDeg::Rot0;
    }
}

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
    << "  --width <px>      Output width  (default: 1280)\n"
    << "  --height <px>     Output height (default: 720)\n"
    << "  --fps <n>         Output FPS    (default: 30)\n"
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

bool send_ctrl_packet(int fd, std::mutex& send_mtx, std::string_view payload) {
    mycam::PacketHeader hdr{};
    hdr.msg_type = mycam::MsgType::Ctrl;
    hdr.flags = mycam::FlagNone;
    hdr.pts_us = 0;
    hdr.payload_len = static_cast<uint32_t>(payload.size());

    std::array<uint8_t, mycam::kHeaderSize> wire{};
    mycam::encode_header(hdr, wire.data());

    std::lock_guard<std::mutex> lk(send_mtx);
    if (!send_all(fd, wire.data(), wire.size())) return false;
    if (!payload.empty() &&
        !send_all(fd, reinterpret_cast<const uint8_t*>(payload.data()), payload.size())) {
        return false;
        }
        return true;
}

} // namespace

int main(int argc, char** argv) {
    std::string serial;
    bool manage_adb_forward = false;
    bool dump_h264 = false;
    uint16_t port = kDefaultPort;
    int out_w = 1280;
    int out_h = 720;
    int out_fps = 30;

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
        } else if (arg == "--width" && i + 1 < argc) {
            out_w = std::stoi(argv[++i]);
        } else if (arg == "--height" && i + 1 < argc) {
            out_h = std::stoi(argv[++i]);
        } else if (arg == "--fps" && i + 1 < argc) {
            out_fps = std::stoi(argv[++i]);
        } else if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        }
    }

    if (out_w < 160 || out_h < 120 || out_fps < 1 || out_fps > 60) {
        std::cerr << "[wimp] invalid --width/--height/--fps\n";
        return 1;
    }

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    std::signal(SIGPIPE, SIG_IGN);

    UsbForwardWatcher watcher(serial, port, "mycam");
    if (manage_adb_forward) watcher.start();

    wimp::ControlState ctrl_state;
    { std::lock_guard<std::mutex> lk(ctrl_state.serial_mtx); ctrl_state.adb_serial = serial; }

    wimp::ControlServer ctrl_server;
    ctrl_server.start(wimp::ControlServer::default_socket_path(), ctrl_state);

    V4l2Sink sink({.device = "/dev/video10", .width = out_w, .height = out_h, .fps = out_fps});
    sink.open();

    wimp::ShmPreviewWriter preview;
    preview.open("/wimp_preview", out_w, out_h);

    SharedFrameSlot slot;
    AccessUnitQueue au_queue;

    std::thread pacer_thread([&] {
        run_pacer_loop(sink, slot, g_running, &preview, &ctrl_state);
    });

    std::thread decode_thread([&] {
        H264Decoder decoder;
        if (decoder.init()) {
            ctrl_state.backend.store(static_cast<int>(decoder.backend()), std::memory_order_release);
        }

        FrameTransform transform;
        AVFrame* decoded = av_frame_alloc();
        std::vector<uint8_t> bgr4;
        std::vector<uint8_t> cached_sps_pps;

        while (true) {
            AccessUnit au{};
            bool do_flush = false;
            if (!au_queue.pop(au, do_flush)) break;

            if (do_flush) decoder.flush();
            cached_sps_pps.clear();

            if (au.data.empty()) continue;

            if (au.type == mycam::MsgType::SpsPps) cached_sps_pps = au.data;

            // Prepend cached SPS/PPS on IDR if the sender didn't bundle them.
            std::vector<uint8_t> annexed;
            const std::vector<uint8_t>* feed = &au.data;
            if (au.type == mycam::MsgType::Idr && !cached_sps_pps.empty()) {
                annexed.reserve(cached_sps_pps.size() + au.data.size());
                annexed.insert(annexed.end(), cached_sps_pps.begin(), cached_sps_pps.end());
                annexed.insert(annexed.end(), au.data.begin(), au.data.end());
                feed = &annexed;
            }

            bool is_hw = false;
            if (!decoder.decode_au(std::span<const uint8_t>(feed->data(), feed->size()),
                au.pts_us, decoded, is_hw)) continue;

            TransformConfig cfg{
                .out_width = out_w,
                .out_height = out_h,
                .rotation = to_rotation_deg(ctrl_state.rotation_deg.load(std::memory_order_acquire)),
                            .mirror_horizontal = ctrl_state.mirror_horizontal.load(std::memory_order_acquire),
                            .letterbox = ctrl_state.letterbox.load(std::memory_order_acquire),
            };

            if (transform.apply(decoded, cfg, bgr4)) {
                std::lock_guard<std::mutex> lk(slot.mtx);
                slot.latest_bgr4 = bgr4;
                slot.last_live_tp = std::chrono::steady_clock::now();
                slot.has_live = true;
            }
        }

        if (decoded) {
            av_frame_free(&decoded);
        }
    });

    constexpr int kRearmAfterConnectFails = 4;
    int connect_failures = 0;
    int backoff_ms = 250;

    while (g_running.load(std::memory_order_relaxed)) {
        if (ctrl_state.rearm_adb_requested.exchange(false, std::memory_order_acq_rel)) {
            std::string next_serial;
            {
                std::lock_guard<std::mutex> lk(ctrl_state.serial_mtx);
                next_serial = ctrl_state.adb_serial;
            }
            if (!next_serial.empty()) {
                watcher.set_serial(next_serial);
            } else if (manage_adb_forward) {
                watcher.request_rearm("gui-rearm");
            }
        }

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
            au_queue.request_flush_and_drop_stale();
            ::close(fd);
            if (manage_adb_forward) watcher.request_rearm("handshake-failed");
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }
        
        const uint64_t session_serial_epoch = ctrl_state.serial_epoch.load(std::memory_order_acquire);
        bool session_ok = true;
        std::mutex fd_send_mtx;
        bool serial_switched = false;
        while (g_running.load(std::memory_order_relaxed)) {
            if (ctrl_state.serial_epoch.load(std::memory_order_acquire) != session_serial_epoch) {
                std::cerr << "[net] serial changed, dropping active socket\n";
                au_queue.request_flush_and_drop_stale();
                ::shutdown(fd, SHUT_RDWR);
                serial_switched = true;
                break;
            }

            const int action = ctrl_state.pending_cam_action.exchange(0, std::memory_order_acq_rel);
            const char* ctrl_payload = nullptr;
            switch (action) {
                case 1: ctrl_payload = "CAM_SWITCH:toggle"; break;
                case 2: ctrl_payload = "CAM_SWITCH:back_next"; break;
                case 3: ctrl_payload = "CAM_SWITCH:front"; break;
                case 4: ctrl_payload = "CAM_SWITCH:back_0"; break;
                default: break;
            }
            if (ctrl_payload != nullptr) {
                au_queue.request_flush_and_drop_stale();
                if (!send_ctrl_packet(fd, fd_send_mtx, ctrl_payload)) {
                    std::cerr << "[ctrl] failed to send " << ctrl_payload << "\n";
                    break;
                }
            }

            pollfd pfd{.fd = fd, .events = POLLIN, .revents = 0};
            const int prc = ::poll(&pfd, 1, 50);
            if (prc < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (prc == 0) continue; // re-check pending_cam_action and g_running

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
                    if (!payload.empty()) {
                        au_queue.push(AccessUnit{hdr.msg_type, hdr.pts_us, std::move(payload)});
                    }
                    break;
                case mycam::MsgType::Ping: {
                    mycam::PacketHeader pong = hdr;
                    pong.msg_type = mycam::MsgType::Pong;
                    pong.payload_len = 0;
                    std::array<uint8_t, mycam::kHeaderSize> pong_wire{};
                    mycam::encode_header(pong, pong_wire.data());
                    bool ok = false;
                    {
                        std::lock_guard<std::mutex> lk(fd_send_mtx);
                        ok = send_all(fd, pong_wire.data(), pong_wire.size());
                    }
                    if (!ok) {
                        session_ok = false;
                    }
                    break;
                }
                default:
                    break;
            }
            if (!session_ok) break;
        }

        au_queue.request_flush_and_drop_stale();
        ::close(fd);
        if (manage_adb_forward) watcher.request_rearm(serial_switched ? "serial-switch" : "peer-eof");
        if (serial_switched && manage_adb_forward)
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }

    g_running.store(false, std::memory_order_release);
    au_queue.close();
    if (decode_thread.joinable()) decode_thread.join();
    if (pacer_thread.joinable()) pacer_thread.join();
    ctrl_server.stop();
    preview.close();
    preview.unlink();
    sink.close();
    watcher.stop();
    return 0;
}
