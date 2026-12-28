// daemon/src/decoder.cpp
#include "decoder.hpp"

#include <cstring>
#include <iostream>

extern "C" {
#include <libavutil/error.h>
#include <libavutil/pixdesc.h>
}

namespace {

std::string av_err_str(int err) {
    char buf[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(err, buf, sizeof(buf));
    return std::string(buf);
}

bool is_hw_pix_fmt(AVPixelFormat fmt) {
    return fmt == AV_PIX_FMT_CUDA || fmt == AV_PIX_FMT_VAAPI;
}

} // namespace

H264Decoder::H264Decoder() {
    pkt_ = av_packet_alloc();
    sw_frame_ = av_frame_alloc();
}

H264Decoder::~H264Decoder() {
    if (pkt_) {
        av_packet_free(&pkt_);
    }
    if (sw_frame_) {
        av_frame_free(&sw_frame_);
    }
    if (ctx_) {
        avcodec_free_context(&ctx_);
    }
    if (hw_device_ctx_) {
        av_buffer_unref(&hw_device_ctx_);
    }
}

bool H264Decoder::try_init_hw(AVHWDeviceType type, DecodeBackend backend) {
    // Clean up any previous attempt before probing this backend.
    if (ctx_) {
        avcodec_free_context(&ctx_);
    }
    if (hw_device_ctx_) {
        av_buffer_unref(&hw_device_ctx_);
    }

    const char* device = nullptr;
    if (type == AV_HWDEVICE_TYPE_VAAPI) {
        device = "/dev/dri/renderD128";
    }

    int err = av_hwdevice_ctx_create(&hw_device_ctx_, type, device, nullptr, 0);
    if (err < 0) {
        std::cerr << "[wimp-decoder] hwdevice create failed ("
                  << av_hwdevice_get_type_name(type) << "): " << av_err_str(err) << "\n";
        return false;
    }

    codec_ = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec_) {
        std::cerr << "[wimp-decoder] H264 decoder not found\n";
        return false;
    }

    ctx_ = avcodec_alloc_context3(codec_);
    if (!ctx_) {
        return false;
    }

    ctx_->hw_device_ctx = av_buffer_ref(hw_device_ctx_);
    if (!ctx_->hw_device_ctx) {
        avcodec_free_context(&ctx_);
        return false;
    }

    // Low-latency settings for live camera streams.
    ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;
    ctx_->thread_count = 1;

    err = avcodec_open2(ctx_, codec_, nullptr);
    if (err < 0) {
        std::cerr << "[wimp-decoder] avcodec_open2 failed ("
                  << av_hwdevice_get_type_name(type) << "): " << av_err_str(err) << "\n";
        avcodec_free_context(&ctx_);
        av_buffer_unref(&hw_device_ctx_);
        return false;
    }

    backend_ = backend;
    std::cerr << "[wimp-decoder] initialized backend: " << backend_name() << "\n";
    return true;
}

bool H264Decoder::init_sw() {
    if (ctx_) {
        avcodec_free_context(&ctx_);
    }
    if (hw_device_ctx_) {
        av_buffer_unref(&hw_device_ctx_);
    }

    codec_ = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec_) {
        std::cerr << "[wimp-decoder] software H264 decoder not found\n";
        return false;
    }

    ctx_ = avcodec_alloc_context3(codec_);
    if (!ctx_) {
        return false;
    }

    ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;
    ctx_->thread_count = 2;

    int err = avcodec_open2(ctx_, codec_, nullptr);
    if (err < 0) {
        std::cerr << "[wimp-decoder] software avcodec_open2 failed: " << av_err_str(err) << "\n";
        avcodec_free_context(&ctx_);
        return false;
    }

    backend_ = DecodeBackend::Software;
    std::cerr << "[wimp-decoder] initialized backend: " << backend_name() << "\n";
    return true;
}

bool H264Decoder::init(std::optional<DecodeBackend> preferred) {
    if (!pkt_ || !sw_frame_) {
        return false;
    }

    if (preferred.has_value()) {
        switch (*preferred) {
            case DecodeBackend::Cuda:
                return try_init_hw(AV_HWDEVICE_TYPE_CUDA, DecodeBackend::Cuda);
            case DecodeBackend::Vaapi:
                return try_init_hw(AV_HWDEVICE_TYPE_VAAPI, DecodeBackend::Vaapi);
            case DecodeBackend::Software:
                return init_sw();
        }
    }

    if (try_init_hw(AV_HWDEVICE_TYPE_CUDA, DecodeBackend::Cuda)) {
        return true;
    }
    if (try_init_hw(AV_HWDEVICE_TYPE_VAAPI, DecodeBackend::Vaapi)) {
        return true;
    }
    return init_sw();
}

void H264Decoder::flush() {
    if (pkt_) {
        av_packet_unref(pkt_);
    }
    if (sw_frame_) {
        av_frame_unref(sw_frame_);
    }
    if (ctx_) {
        avcodec_flush_buffers(ctx_);
    }
}

bool H264Decoder::decode_au(std::span<const uint8_t> annexb, uint64_t pts_us,
                              AVFrame* out_frame, bool& out_is_hw) {
    out_is_hw = false;
    if (!ctx_ || !pkt_ || !sw_frame_ || !out_frame || annexb.empty()) {
        return false;
    }

    av_packet_unref(pkt_);
    int err = av_new_packet(pkt_, static_cast<int>(annexb.size()));
    if (err < 0) {
        return false;
    }

    std::memcpy(pkt_->data, annexb.data(), annexb.size());
    pkt_->pts = static_cast<int64_t>(pts_us);
    pkt_->dts = pkt_->pts;

    err = avcodec_send_packet(ctx_, pkt_);
    av_packet_unref(pkt_);
    if (err < 0) {
        if (err != AVERROR(EAGAIN) && err != AVERROR_EOF) {
            std::cerr << "[wimp-decoder] send_packet error: " << av_err_str(err) << "\n";
        }
        return false;
    }

    av_frame_unref(sw_frame_);
    err = avcodec_receive_frame(ctx_, sw_frame_);
    if (err == AVERROR(EAGAIN) || err == AVERROR_EOF) {
        return false;
    }
    if (err < 0) {
        std::cerr << "[wimp-decoder] receive_frame error: " << av_err_str(err) << "\n";
        return false;
    }

    av_frame_unref(out_frame);

    if (is_hw_pix_fmt(static_cast<AVPixelFormat>(sw_frame_->format))) {
        AVFrame* cpu_frame = av_frame_alloc();
        if (!cpu_frame) {
            return false;
        }

        err = av_hwframe_transfer_data(cpu_frame, sw_frame_, 0);
        if (err < 0) {
            std::cerr << "[wimp-decoder] hwframe_transfer_data failed: " << av_err_str(err) << "\n";
            av_frame_free(&cpu_frame);
            return false;
        }

        err = av_frame_copy_props(cpu_frame, sw_frame_);
        if (err < 0) {
            av_frame_free(&cpu_frame);
            return false;
        }

        av_frame_move_ref(out_frame, cpu_frame);
        av_frame_free(&cpu_frame);
        out_is_hw = true;
    } else {
        err = av_frame_ref(out_frame, sw_frame_);
        if (err < 0) {
            return false;
        }
        out_is_hw = false;
    }

    out_frame->pts = sw_frame_->pts;
    return true;
}

const char* H264Decoder::backend_name() const noexcept {
    switch (backend_) {
        case DecodeBackend::Cuda:
            return "cuda";
        case DecodeBackend::Vaapi:
            return "vaapi";
        case DecodeBackend::Software:
            return "software";
    }
    return "software";
}