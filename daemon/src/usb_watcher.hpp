#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

struct udev;
struct udev_monitor;

class UsbForwardWatcher {
public:
    UsbForwardWatcher(std::string serial, uint16_t host_port, std::string abstract_name = "mycam");
    ~UsbForwardWatcher();

    UsbForwardWatcher(const UsbForwardWatcher&) = delete;
    UsbForwardWatcher& operator=(const UsbForwardWatcher&) = delete;

    void start();
    void stop();

    // Can also be called by the socket loop when EOF/connect fails repeatedly.
    void request_rearm(const char* reason);

    void set_serial(std::string serial);

private:
    void udev_loop();
    void rearm_loop();
    bool query_adb_state(std::string& out_state) const;
    bool apply_forward() const;

    std::string serial_;
    uint16_t host_port_;
    std::string abstract_name_;

    std::atomic<bool> stop_{false};
    std::atomic<uint64_t> generation_{0};

    mutable std::mutex mtx_;
    std::condition_variable cv_;
    bool pending_rearm_{false};

    std::thread udev_thread_;
    std::thread rearm_thread_;
};
