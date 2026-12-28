#include "transform.hpp"

#include <algorithm>
#include <cstring>

namespace {

int normalize_rot(RotationDeg r) {
    switch (r) {
        case RotationDeg::Rot90:  return 90;
        case RotationDeg::Rot180: return 180;
        case RotationDeg::Rot270: return 270;
        default:                    return 0;
    }
}

// Rotates a packed BGRA buffer (w x h, 4 bytes/px) into dst (dst_w x dst_h).
void rotate_bgra(const uint8_t* src, int w, int h,
                 uint8_t* dst, int rot_deg,
                 int& out_w, int& out_h) {
    constexpr int bpp = 4;
    if (rot_deg == 0) {
        std::memcpy(dst, src, static_cast<size_t>(w) * h * bpp);
        out_w = w;
        out_h = h;
        return;
    }

    if (rot_deg == 180) {
        out_w = w;
        out_h = h;
        for (int y = 0; y < h; ++y) {
            const int sy = h - 1 - y;
            for (int x = 0; x < w; ++x) {
                const int sx = w - 1 - x;
                std::memcpy(dst + (static_cast<size_t>(y) * w + x) * bpp,
                            src + (static_cast<size_t>(sy) * w + sx) * bpp,
                            bpp);
            }
        }
        return;
    }

    if (rot_deg == 90) {
        // Clockwise 90: (x, y) -> (h - 1 - y, x) in (h x w)
        out_w = h;
        out_h = w;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const int dx = h - 1 - y;
                const int dy = x;
                std::memcpy(dst + (static_cast<size_t>(dy) * out_w + dx) * bpp,
                            src + (static_cast<size_t>(y) * w + x) * bpp,
                            bpp);
            }
        }
        return;
    }

    // Clockwise 270 (CCW 90): (x, y) -> (y, w - 1 - x) in (h x w)
    out_w = h;
    out_h = w;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int dx = y;
            const int dy = w - 1 - x;
            std::memcpy(dst + (static_cast<size_t>(dy) * out_w + dx) * bpp,
                        src + (static_cast<size_t>(y) * w + x) * bpp,
                        bpp);
        }
    }
}

void mirror_bgra_horizontal(uint8_t* buf, int w, int h) {
    constexpr int bpp = 4;
    const size_t row_bytes = static_cast<size_t>(w) * bpp;
    for (int y = 0; y < h; ++y) {
        uint8_t* row = buf + static_cast<size_t>(y) * row_bytes;
        for (int x = 0; x < w / 2; ++x) {
            uint8_t* left = row + static_cast<size_t>(x) * bpp;
            uint8_t* right = row + static_cast<size_t>(w - 1 - x) * bpp;
            for (int c = 0; c < bpp; ++c) {
                std::swap(left[c], right[c]);
            }
        }
    }
}

} // namespace

FrameTransform::FrameTransform() = default;

FrameTransform::~FrameTransform() {
    if (sws_) {
        sws_freeContext(sws_);
    }
}

bool FrameTransform::ensure_scaler(int src_w, int src_h, AVPixelFormat src_fmt,
                                   int dst_w, int dst_h) {
    if (sws_ && sws_src_w_ == src_w && sws_src_h_ == src_h &&
        sws_src_fmt_ == src_fmt && sws_dst_w_ == dst_w && sws_dst_h_ == dst_h) {
        return true;
    }

    if (sws_) {
        sws_freeContext(sws_);
        sws_ = nullptr;
    }

    sws_ = sws_getContext(src_w, src_h, src_fmt,
                          dst_w, dst_h, AV_PIX_FMT_BGRA,
                          SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!sws_) {
        return false;
    }

    sws_src_w_ = src_w;
    sws_src_h_ = src_h;
    sws_src_fmt_ = src_fmt;
    sws_dst_w_ = dst_w;
    sws_dst_h_ = dst_h;
    return true;
}

bool FrameTransform::apply(const AVFrame* src, const TransformConfig& cfg,
                           std::vector<uint8_t>& out_bgr4) {
    if (!src || src->width <= 0 || src->height <= 0 || cfg.out_width <= 0 || cfg.out_height <= 0) {
        return false;
    }

    const int rot_deg = normalize_rot(cfg.rotation);
    const bool swap_axes = (rot_deg == 90 || rot_deg == 270);

    // Target pre-rotation dimensions so that after rotation we match (out_width x out_height).
    const int pre_w = swap_axes ? cfg.out_height : cfg.out_width;
    const int pre_h = swap_axes ? cfg.out_width  : cfg.out_height;

    const auto src_fmt = static_cast<AVPixelFormat>(src->format);
    if (!ensure_scaler(src->width, src->height, src_fmt, pre_w, pre_h)) {
        return false;
    }

    constexpr int bpp = 4;
    scaled_bgra_.resize(static_cast<size_t>(pre_w) * pre_h * bpp);

    uint8_t* dst_data[4] = { scaled_bgra_.data(), nullptr, nullptr, nullptr };
    int dst_linesize[4] = { pre_w * bpp, 0, 0, 0 };

    // Note: if you want aspect-preserving letterbox/pillarbox before rotation, compute
    // inner rect (fit_w, fit_h) and clear scaled_bgra_ to black (0x00,0x00,0x00,0xFF) first.
    (void)cfg.letterbox;

    sws_scale(sws_, src->data, src->linesize, 0, src->height, dst_data, dst_linesize);

    rotated_bgra_.resize(static_cast<size_t>(cfg.out_width) * cfg.out_height * bpp);
    int rot_w = 0;
    int rot_h = 0;
    rotate_bgra(scaled_bgra_.data(), pre_w, pre_h, rotated_bgra_.data(), rot_deg, rot_w, rot_h);

    if (cfg.mirror_horizontal) {
        mirror_bgra_horizontal(rotated_bgra_.data(), rot_w, rot_h);
    }

    out_bgr4.assign(rotated_bgra_.begin(), rotated_bgra_.end());
    return true;
}