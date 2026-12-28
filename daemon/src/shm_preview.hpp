#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace wimp {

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

class ShmPreviewWriter {
public:
    ShmPreviewWriter() = default;
    ~ShmPreviewWriter();

    ShmPreviewWriter(const ShmPreviewWriter&) = delete;
    ShmPreviewWriter& operator=(const ShmPreviewWriter&) = delete;

    // Creates or resizes /dev/shm/<name> (leading '/' optional; normalized).
    bool open(const std::string& name, uint32_t width, uint32_t height);
    void close();
    void unlink();

    bool is_open() const noexcept { return mapping_ != nullptr; }

    // Publishes one tightly packed BGR4 frame using a seqlock.
    bool publish(const uint8_t* bgr4_data, size_t size_bytes, bool is_live);

private:
    std::string shm_name_;
    int fd_ = -1;
    void* mapping_ = nullptr;
    size_t map_size_ = 0;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t frame_bytes_ = 0;
};

} // namespace wimp