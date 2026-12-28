#include "shm_preview.hpp"

#include <cerrno>
#include <cstring>
#include <iostream>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace wimp {
namespace {

std::string normalize_shm_name(const std::string& name) {
    if (name.empty()) {
        return "/wimp_preview";
    }
    return name.front() == '/' ? name : ("/" + name);
}

constexpr size_t aligned_header_size() {
    return (sizeof(ShmPreviewHeader) + 63u) & ~size_t{63u};
}

} // namespace

ShmPreviewWriter::~ShmPreviewWriter() {
    close();
}

bool ShmPreviewWriter::open(const std::string& name, uint32_t width, uint32_t height) {
    close();

    if (width == 0 || height == 0) {
        return false;
    }

    shm_name_ = normalize_shm_name(name);
    width_ = width;
    height_ = height;
    frame_bytes_ = width * height * 4u;
    map_size_ = aligned_header_size() + static_cast<size_t>(frame_bytes_);

    fd_ = ::shm_open(shm_name_.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0660);
    if (fd_ < 0) {
        std::cerr << "[wimp-shm] shm_open failed (" << shm_name_
                  << "): " << std::strerror(errno) << "\n";
        return false;
    }

    if (::ftruncate(fd_, static_cast<off_t>(map_size_)) != 0) {
        std::cerr << "[wimp-shm] ftruncate failed: " << std::strerror(errno) << "\n";
        close();
        return false;
    }

    void* ptr = ::mmap(nullptr, map_size_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (ptr == MAP_FAILED) {
        std::cerr << "[wimp-shm] mmap failed: " << std::strerror(errno) << "\n";
        close();
        return false;
    }

    mapping_ = ptr;
    auto* hdr = static_cast<ShmPreviewHeader*>(mapping_);
    hdr->magic = kShmPreviewMagic;
    hdr->version = kShmPreviewVersion;
    hdr->width = width_;
    hdr->height = height_;
    hdr->stride_bytes = width_ * 4u;
    hdr->frame_bytes = frame_bytes_;
    hdr->is_live = 0;
    hdr->reserved = 0;
    hdr->seq.store(0, std::memory_order_release);

    return true;
}

void ShmPreviewWriter::close() {
    if (mapping_ != nullptr && map_size_ > 0) {
        ::munmap(mapping_, map_size_);
        mapping_ = nullptr;
        map_size_ = 0;
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    width_ = 0;
    height_ = 0;
    frame_bytes_ = 0;
}

void ShmPreviewWriter::unlink() {
    if (!shm_name_.empty()) {
        ::shm_unlink(shm_name_.c_str());
    }
}

bool ShmPreviewWriter::publish(const uint8_t* bgr4_data, size_t size_bytes, bool is_live) {
    if (!is_open() || bgr4_data == nullptr || size_bytes != frame_bytes_) {
        return false;
    }

    auto* hdr = static_cast<ShmPreviewHeader*>(mapping_);
    uint8_t* pixels = static_cast<uint8_t*>(mapping_) + aligned_header_size();

    const uint64_t cur = hdr->seq.load(std::memory_order_relaxed);
    const uint64_t odd = (cur % 2u == 0u) ? (cur + 1u) : (cur + 2u);

    hdr->seq.store(odd, std::memory_order_release);
    std::memcpy(pixels, bgr4_data, size_bytes);
    hdr->is_live = is_live ? 1u : 0u;
    hdr->seq.store(odd + 1u, std::memory_order_release);

    return true;
}

} // namespace wimp