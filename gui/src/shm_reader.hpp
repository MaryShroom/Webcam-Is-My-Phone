#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace wimp_gui {

inline constexpr uint32_t kShmPreviewMagic = 0x504D4957u; // "WIMP"
inline constexpr uint32_t kShmPreviewVersion = 1u;

struct alignas(64) ShmPreviewHeader {
    uint32_t magic = 0;
    uint32_t version = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride_bytes = 0;
    uint32_t frame_bytes = 0;
    uint32_t is_live = 0;
    uint32_t reserved = 0;
    std::atomic<uint64_t> seq{0};
};

class ShmPreviewReader {
public:
    ShmPreviewReader() = default;
    ~ShmPreviewReader();

    ShmPreviewReader(const ShmPreviewReader&) = delete;
    ShmPreviewReader& operator=(const ShmPreviewReader&) = delete;

    bool open(const std::string& name = "/wimp_preview");
    void close();
    bool is_open() const noexcept { return mapping_ != nullptr; }

    uint32_t width() const noexcept { return width_; }
    uint32_t height() const noexcept { return height_; }
    bool is_live() const noexcept { return last_live_; }
    uint64_t last_seq() const noexcept { return last_seq_; }

    // Returns true when a tear-free new frame was copied into out_bgr4.
    bool try_read_frame(std::vector<uint8_t>& out_bgr4);

private:
    int fd_ = -1;
    void* mapping_ = nullptr;
    size_t map_size_ = 0;
    size_t header_bytes_ = 0;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t frame_bytes_ = 0;
    uint64_t last_seq_ = 0;
    bool last_live_ = false;
};

} // namespace wimp_gui
