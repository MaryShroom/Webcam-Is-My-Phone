#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <span>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/frame.h>
}

enum class DecodeBackend {
    Cuda,
    Vaapi,
    Software,
};

struct DecodedFrame {
    AVFrame* frame = nullptr; // Owned by decoder pool/slot or RAII wrapper
    DecodeBackend backend = DecodeBackend::Software;
    uint64_t pts_us = 0;
    bool is_hw = false;
};

class H264Decoder {
public:
    H264Decoder();
    ~H264Decoder();

    H264Decoder(const H264Decoder&) = delete;
    H264Decoder& operator=(const H264Decoder&) = delete;

    // Tries CUDA -> VA-API -> Software unless backend is forced.
    bool init(std::optional<DecodeBackend> preferred = std::nullopt);

    // Call after AccessUnitRing drops to a new IDR on stall/reconnect.
    void flush();

    // Feeds an Annex-B access unit; returns true if a frame was produced into out_frame.
    bool decode_au(std::span<const uint8_t> annexb, uint64_t pts_us,
                   AVFrame* out_frame, bool& out_is_hw);

    DecodeBackend backend() const noexcept { return backend_; }
    const char* backend_name() const noexcept;

private:
    bool try_init_hw(AVHWDeviceType type, DecodeBackend backend);
    bool init_sw();

    const AVCodec* codec_ = nullptr;
    AVCodecContext* ctx_ = nullptr;
    AVBufferRef* hw_device_ctx_ = nullptr;
    AVPacket* pkt_ = nullptr;
    AVFrame* sw_frame_ = nullptr;
    DecodeBackend backend_ = DecodeBackend::Software;
};
