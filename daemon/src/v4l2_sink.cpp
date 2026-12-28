#include "v4l2_sink.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <iostream>

#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace {

int xioctl(int fd, unsigned long req, void* arg) {
    int r = 0;
    do {
        r = ::ioctl(fd, req, arg);
    } while (r < 0 && errno == EINTR);
    return r;
}

// Minimal 5x7 glyph table for uppercase ASCII status text (no font/cairo deps).
const std::array<uint8_t, 7>* glyph_5x7(char c) {
    static const std::array<uint8_t, 7> kSpace   = {0x00,0x00,0x00,0x00,0x00,0x00,0x00};
    static const std::array<uint8_t, 7> kA       = {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11};
    static const std::array<uint8_t, 7> kB       = {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E};
    static const std::array<uint8_t, 7> kC       = {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E};
    static const std::array<uint8_t, 7> kD       = {0x1E,0x11,0x11,0x11,0x11,0x11,0x1E};
    static const std::array<uint8_t, 7> kE       = {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F};
    static const std::array<uint8_t, 7> kF       = {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10};
    static const std::array<uint8_t, 7> kG       = {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F};
    static const std::array<uint8_t, 7> kI       = {0x1F,0x04,0x04,0x04,0x04,0x04,0x1F};
    static const std::array<uint8_t, 7> kL       = {0x10,0x10,0x10,0x10,0x10,0x10,0x1F};
    static const std::array<uint8_t, 7> kM       = {0x11,0x1B,0x15,0x15,0x11,0x11,0x11};
    static const std::array<uint8_t, 7> kN       = {0x11,0x19,0x15,0x13,0x11,0x11,0x11};
    static const std::array<uint8_t, 7> kO       = {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E};
    static const std::array<uint8_t, 7> kP       = {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10};
    static const std::array<uint8_t, 7> kR       = {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11};
    static const std::array<uint8_t, 7> kS       = {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E};
    static const std::array<uint8_t, 7> kT       = {0x1F,0x04,0x04,0x04,0x04,0x04,0x04};
    static const std::array<uint8_t, 7> kW       = {0x11,0x11,0x11,0x15,0x15,0x1B,0x11};
    static const std::array<uint8_t, 7> kDot     = {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C};
    static const std::array<uint8_t, 7> kSlash   = {0x01,0x02,0x02,0x04,0x08,0x08,0x10};
    static const std::array<uint8_t, 7> kDash    = {0x00,0x00,0x00,0x1F,0x00,0x00,0x00};

    switch (c) {
        case 'A': return &kA;
        case 'B': return &kB;
        case 'C': return &kC;
        case 'D': return &kD;
        case 'E': return &kE;
        case 'F': return &kF;
        case 'G': return &kG;
        case 'I': return &kI;
        case 'L': return &kL;
        case 'M': return &kM;
        case 'N': return &kN;
        case 'O': return &kO;
        case 'P': return &kP;
        case 'R': return &kR;
        case 'S': return &kS;
        case 'T': return &kT;
        case 'W': return &kW;
        case '.': return &kDot;
        case '/': return &kSlash;
        case '-': return &kDash;
        default:  return &kSpace;
    }
}

void set_px_bgra(std::vector<uint8_t>& buf, int w, int h, int x, int y,
                 uint8_t b, uint8_t g, uint8_t r, uint8_t a = 0xFF) {
    if (x < 0 || y < 0 || x >= w || y >= h) return;
    const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
    buf[idx + 0] = b;
    buf[idx + 1] = g;
    buf[idx + 2] = r;
    buf[idx + 3] = a;
}

void fill_rect_bgra(std::vector<uint8_t>& buf, int w, int h,
                    int x0, int y0, int rw, int rh,
                    uint8_t b, uint8_t g, uint8_t r) {
    const int x1 = std::min(w, x0 + rw);
    const int y1 = std::min(h, y0 + rh);
    for (int y = std::max(0, y0); y < y1; ++y) {
        for (int x = std::max(0, x0); x < x1; ++x) {
            set_px_bgra(buf, w, h, x, y, b, g, r);
        }
    }
}

void draw_text_bgra(std::vector<uint8_t>& buf, int w, int h,
                    int x0, int y0, int scale, const std::string& text,
                    uint8_t b, uint8_t g, uint8_t r) {
    int cursor_x = x0;
    for (char raw : text) {
        char c = (raw >= 'a' && raw <= 'z') ? static_cast<char>(raw - 'a' + 'A') : raw;
        const auto* glyph = glyph_5x7(c);
        for (int row = 0; row < 7; ++row) {
            const uint8_t bits = (*glyph)[row];
            for (int col = 0; col < 5; ++col) {
                if ((bits & (1u << (4 - col))) != 0) {
                    fill_rect_bgra(buf, w, h,
                                   cursor_x + col * scale,
                                   y0 + row * scale,
                                   scale, scale, b, g, r);
                }
            }
        }
        cursor_x += 6 * scale;
    }
}

} // namespace

V4l2Sink::V4l2Sink(Config cfg) : cfg_(std::move(cfg)) {}

V4l2Sink::~V4l2Sink() {
    close();
}

bool V4l2Sink::apply_format_locked() {
    v4l2_format fmt{};
    fmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    fmt.fmt.pix.width = static_cast<__u32>(cfg_.width);
    fmt.fmt.pix.height = static_cast<__u32>(cfg_.height);
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_XBGR32; // 32-bit BGRX (4 bytes/px)
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    fmt.fmt.pix.bytesperline = static_cast<__u32>(cfg_.width * 4);
    fmt.fmt.pix.sizeimage = static_cast<__u32>(frame_bytes());

    if (xioctl(fd_, VIDIOC_S_FMT, &fmt) < 0) {
        std::cerr << "[wimp-v4l2] VIDIOC_S_FMT failed on " << cfg_.device
                  << ": " << std::strerror(errno) << "\n";
        return false;
    }

    v4l2_streamparm parm{};
    parm.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    parm.parm.output.timeperframe.numerator = 1;
    parm.parm.output.timeperframe.denominator = static_cast<__u32>(cfg_.fps);
    (void)xioctl(fd_, VIDIOC_S_PARM, &parm);

    format_applied_ = true;
    return true;
}

bool V4l2Sink::open() {
    close();
    fd_ = ::open(cfg_.device.c_str(), O_RDWR | O_CLOEXEC);
    if (fd_ < 0) {
        std::cerr << "[wimp-v4l2] open failed (" << cfg_.device
                  << "): " << std::strerror(errno) << "\n";
        return false;
    }
    if (!apply_format_locked()) {
        close();
        return false;
    }
    return true;
}

void V4l2Sink::close() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    format_applied_ = false;
}

bool V4l2Sink::write_frame(const uint8_t* bgr4_data, size_t size_bytes) {
    if (!bgr4_data || size_bytes != frame_bytes()) {
        return false;
    }
    if (fd_ < 0 && !open()) {
        return false;
    }

    for (int attempt = 0; attempt < 2; ++attempt) {
        size_t sent = 0;
        bool retry_fd = false;

        while (sent < size_bytes) {
            ssize_t n = ::write(fd_, bgr4_data + sent, size_bytes - sent);
            if (n > 0) {
                sent += static_cast<size_t>(n);
                continue;
            }
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n < 0 && (errno == EPIPE || errno == EIO || errno == ENODEV || errno == EBADF)) {
                retry_fd = true;
            } else {
                std::cerr << "[wimp-v4l2] write failed: " << std::strerror(errno) << "\n";
            }
            break;
        }

        if (sent == size_bytes) {
            return true;
        }
        if (!retry_fd || attempt == 1) {
            return false;
        }

        // Reopen writer fd once on stale/reset loopback handle; keep v4l2loopback loaded.
        if (!open()) {
            return false;
        }
    }
    return false;
}

std::vector<uint8_t> V4l2Sink::make_offline_frame(
    int width, int height, const std::string& title, const std::string& subtitle) {
    std::vector<uint8_t> buf(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 0);

    // Base dark slate (BGRA)
    fill_rect_bgra(buf, width, height, 0, 0, width, height, 0x24, 0x1B, 0x18);
    // Amber status accent bar near top
    fill_rect_bgra(buf, width, height, 0, 0, width, 16, 0x1E, 0x9B, 0xE6);

    const int title_scale = 6;
    const int title_w = static_cast<int>(title.size()) * 6 * title_scale;
    draw_text_bgra(buf, width, height,
                   std::max(24, (width - title_w) / 2),
                   height / 2 - 48,
                   title_scale, title, 0xF2, 0xF5, 0xF8);

    const int sub_scale = 3;
    const int sub_w = static_cast<int>(subtitle.size()) * 6 * sub_scale;
    draw_text_bgra(buf, width, height,
                   std::max(24, (width - sub_w) / 2),
                   height / 2 + 16,
                   sub_scale, subtitle, 0x70, 0xD0, 0xF5);

    return buf;
}