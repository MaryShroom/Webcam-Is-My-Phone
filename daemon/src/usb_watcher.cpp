#include "usb_watcher.hpp"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <libudev.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
#include <string_view>

namespace {

std::string shell_quote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    out += "'";
    return out;
}

int run_cmd_capture(const std::string& cmd, std::string& output) {
    output.clear();
    FILE* pipe = ::popen(cmd.c_str(), "r");
    if (!pipe) return -1;

    std::array<char, 256> buf{};
    while (true) {
        const size_t n = std::fread(buf.data(), 1, buf.size(), pipe);
        if (n > 0) output.append(buf.data(), n);
        if (n < buf.size()) break;
    }

    const int status = ::pclose(pipe);
    if (status == -1) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

} // namespace

UsbForwardWatcher::UsbForwardWatcher(std::string serial, uint16_t host_port, std::string abstract_name)
: serial_(std::move(serial)),
host_port_(host_port),
abstract_name_(std::move(abstract_name)) {}

UsbForwardWatcher::~UsbForwardWatcher() {
    stop();
}

void UsbForwardWatcher::start() {
    stop_.store(false);
    udev_thread_ = std::thread(&UsbForwardWatcher::udev_loop, this);
    rearm_thread_ = std::thread(&UsbForwardWatcher::rearm_loop, this);
    request_rearm("initial");
}

void UsbForwardWatcher::stop() {
    if (stop_.exchange(true)) return;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        pending_rearm_ = true;
    }
    cv_.notify_all();

    if (udev_thread_.joinable()) udev_thread_.join();
    if (rearm_thread_.joinable()) rearm_thread_.join();
}

void UsbForwardWatcher::request_rearm(const char* reason) {
    generation_.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> lk(mtx_);
        pending_rearm_ = true;
    }
    std::cerr << "[adb] scheduling re-arm (" << reason << ")\n";
    cv_.notify_one();
}

bool UsbForwardWatcher::query_adb_state(std::string& out_state) const {
    std::string serial_snapshot;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        serial_snapshot = serial_;
    }

    std::string cmd;
    if (serial_snapshot.empty()) cmd = "adb get-state 2>&1";
    else cmd = "adb -s " + shell_quote(serial_snapshot) + " get-state 2>&1";

    const int rc = run_cmd_capture(cmd, out_state);
    while (!out_state.empty() && (out_state.back() == '\n' || out_state.back() == '\r' || out_state.back() == ' ')) {
        out_state.pop_back();
    }
    return rc == 0 && out_state == "device";
}

bool UsbForwardWatcher::apply_forward() const {
    std::string serial_snapshot;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        serial_snapshot = serial_;
    }

    const std::string port_str = std::to_string(host_port_);

    // Best-effort clear so stale tcp:<port> bindings do not linger across serial swaps.
    std::string remove_out;
    const std::string remove_cmd = "adb forward --remove tcp:" + port_str + " 2>&1";
    (void)run_cmd_capture(remove_cmd, remove_out);

    std::string cmd;
    if (serial_snapshot.empty()) {
        cmd = "adb forward tcp:" + port_str +
              " localabstract:" + shell_quote(abstract_name_) + " 2>&1";
    } else {
        cmd = "adb -s " + shell_quote(serial_snapshot) +
              " forward tcp:" + port_str +
              " localabstract:" + shell_quote(abstract_name_) + " 2>&1";
    }
    std::string out;
    const int rc = run_cmd_capture(cmd, out);
    if (rc == 0) {
        std::cerr << "[adb] forward armed tcp:" << port_str
                  << " -> localabstract:" << abstract_name_ << "\n";
        return true;
    }
    std::cerr << "[adb] forward failed (rc=" << rc << "): " << out << "\n";
    return false;
}

void UsbForwardWatcher::rearm_loop() {
    using namespace std::chrono_literals;

    while (!stop_.load(std::memory_order_acquire)) {
        uint64_t target_gen = 0;
        {
            std::unique_lock<std::mutex> lk(mtx_);
            cv_.wait(lk, [&] { return stop_.load() || pending_rearm_; });
            if (stop_.load()) break;
            pending_rearm_ = false;
            target_gen = generation_.load(std::memory_order_acquire);
        }

        // Short settle delay so rapid USB add/remove bounces coalesce.
        {
            std::unique_lock<std::mutex> lk(mtx_);
            if (cv_.wait_for(lk, 400ms, [&] { return stop_.load(std::memory_order_acquire); })) {
                break;
            }
        }

        auto backoff = 500ms;
        constexpr auto max_backoff = 4000ms;

        while (!stop_.load(std::memory_order_acquire)) {
            if (generation_.load(std::memory_order_acquire) != target_gen) {
                // Newer USB event arrived; restart outer loop with fresh debounce.
                break;
            }

            std::string state;
            if (query_adb_state(state)) {
                if (apply_forward()) break;
            } else {
                std::cerr << "[adb] waiting for device (state='"
                << (state.empty() ? "offline/missing" : state) << "')\n";
            }

            std::unique_lock<std::mutex> lk(mtx_);
            cv_.wait_for(lk, backoff, [&] {
                return stop_.load() || generation_.load(std::memory_order_acquire) != target_gen;
            });
            backoff = std::min(backoff * 2, max_backoff);
        }
    }
}

void UsbForwardWatcher::udev_loop() {
    udev* udev_ctx = ::udev_new();
    if (!udev_ctx) {
        std::cerr << "[udev] udev_new() failed; relying on socket backoff only\n";
        return;
    }

    udev_monitor* mon = ::udev_monitor_new_from_netlink(udev_ctx, "udev");
    if (!mon) {
        std::cerr << "[udev] udev_monitor_new_from_netlink() failed\n";
        ::udev_unref(udev_ctx);
        return;
    }

    ::udev_monitor_filter_add_match_subsystem_devtype(mon, "usb", "usb_device");
    ::udev_monitor_enable_receiving(mon);

    const int fd = ::udev_monitor_get_fd(mon);
    while (!stop_.load(std::memory_order_acquire)) {
        pollfd pfd{fd, POLLIN, 0};
        const int prc = ::poll(&pfd, 1, 500);
        if (prc <= 0) continue;

        if (pfd.revents & POLLIN) {
            udev_device* dev = ::udev_monitor_receive_device(mon);
            if (!dev) continue;

            const char* action = ::udev_device_get_action(dev);
            if (action) {
                if (std::string_view(action) == "add") {
                    std::cerr << "[udev] USB device add\n";
                    request_rearm("udev-add");
                } else if (std::string_view(action) == "remove") {
                    std::cerr << "[udev] USB device remove\n";
                    generation_.fetch_add(1, std::memory_order_acq_rel);
                }
            }
            ::udev_device_unref(dev);
        }
    }

    ::udev_monitor_unref(mon);
    ::udev_unref(udev_ctx);
}

void UsbForwardWatcher::set_serial(std::string serial) {
    {
        std::lock_guard<std::mutex> lk(mtx_);
        serial_ = std::move(serial);
    }
    request_rearm("set-serial");
}
