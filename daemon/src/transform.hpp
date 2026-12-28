#pragma once

#include <cstdint>
#include <vector>

extern "C" {
#include <libavutil/frame.h>
#include <libswscale/swscale.h>
}

enum class RotationDeg : int {
    Rot0 = 0,
    Rot90 = 90,
    Rot180 = 180,
    Rot270 = 270,
};

struct TransformConfig {
    int out_width = 1280;
    int out_height = 720;
    RotationDeg rotation = RotationDeg::Rot0;
    bool mirror_horizontal = false; // Selfie/webcam mirror on final output
    bool letterbox = true;          // true: fit inside (letterbox/pillarbox); false: crop-fill
};

class FrameTransform {
public:
    FrameTransform();
    ~FrameTransform();

    FrameTransform(const FrameTransform&) = delete;
    FrameTransform& operator=(const FrameTransform&) = delete;

    // Converts src (e.g. NV12, YUYV422, YUV420P) into a tightly packed
    // cfg.out_width x cfg.out_height BGRA (V4L2 BGR4) buffer in out_bgr4.
    bool apply(const AVFrame* src, const TransformConfig& cfg, std::vector<uint8_t>& out_bgr4);

private:
    bool ensure_scaler(int src_w, int src_h, AVPixelFormat src_fmt, int dst_w, int dst_h);

    SwsContext* sws_ = nullptr;
    int sws_src_w_ = 0;
    int sws_src_h_ = 0;
    AVPixelFormat sws_src_fmt_ = AV_PIX_FMT_NONE;
    int sws_dst_w_ = 0;
    int sws_dst_h_ = 0;

    std::vector<uint8_t> scaled_bgra_;
    std::vector<uint8_t> rotated_bgra_;
};