#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

class V4l2Sink {
public:
    struct Config {
        std::string device = "/dev/video10";
        int width = 1280;
        int height = 720;
        int fps = 30;
    };

    explicit V4l2Sink(Config cfg);
    ~V4l2Sink();

    V4l2Sink(const V4l2Sink&) = delete;
    V4l2Sink& operator=(const V4l2Sink&) = delete;

    bool open();
    void close();
    bool is_open() const noexcept { return fd_ >= 0; }

    // Writes one tightly packed BGR4 (width * height * 4) frame.
    // Reopens automatically once on transient EPIPE/EIO/ENODEV errors.
    bool write_frame(const uint8_t* bgr4_data, size_t size_bytes);

    // Generates a static 1280x720 BGR4 "Reconnecting / Offline" buffer
    // (dark slate background, subtle status bar, and 5x7 bitmap text).
    static std::vector<uint8_t> make_offline_frame(
        int width,
        int height,
        const std::string& title = "WIMP OFFLINE",
        const std::string& subtitle = "RECONNECTING ADB...");

    size_t frame_bytes() const noexcept {
        return static_cast<size_t>(cfg_.width) * static_cast<size_t>(cfg_.height) * 4u;
    }

private:
    bool apply_format_locked();

    Config cfg_;
    int fd_ = -1;
    bool format_applied_ = false;
};