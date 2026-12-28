#include "shm_reader.hpp"

#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace wimp_gui {
namespace {

    constexpr size_t aligned_header_size() {
        return (sizeof(ShmPreviewHeader) + 63u) & ~size_t{63u};
    }

    std::string normalize_name(const std::string& name) {
        if (name.empty()) return "/wimp_preview";
        return name.front() == '/' ? name : ("/" + name);
    }

} // namespace

ShmPreviewReader::~ShmPreviewReader() {
    close();
}

bool ShmPreviewReader::open(const std::string& name) {
    close();

    const std::string norm = normalize_name(name);
    fd_ = ::shm_open(norm.c_str(), O_RDONLY | O_CLOEXEC, 0);
    if (fd_ < 0) return false;

    struct stat st{};
    if (::fstat(fd_, &st) != 0 || st.st_size < static_cast<off_t>(aligned_header_size() + 4)) {
        close();
        return false;
    }

    map_size_ = static_cast<size_t>(st.st_size);
    void* ptr = ::mmap(nullptr, map_size_, PROT_READ, MAP_SHARED, fd_, 0);
    if (ptr == MAP_FAILED) {
        close();
        return false;
    }

    auto* hdr = static_cast<const ShmPreviewHeader*>(ptr);
    if (hdr->magic != kShmPreviewMagic || hdr->version != kShmPreviewVersion ||
        hdr->width == 0 || hdr->height == 0 || hdr->frame_bytes == 0) {
        ::munmap(ptr, map_size_);
    close();
    return false;
        }

        header_bytes_ = aligned_header_size();
        if (header_bytes_ + hdr->frame_bytes > map_size_) {
            ::munmap(ptr, map_size_);
            close();
            return false;
        }

        mapping_ = ptr;
        width_ = hdr->width;
        height_ = hdr->height;
        frame_bytes_ = hdr->frame_bytes;
        last_seq_ = 0;
        last_live_ = false;
        return true;
}

void ShmPreviewReader::close() {
    if (mapping_ != nullptr && map_size_ > 0) {
        ::munmap(mapping_, map_size_);
        mapping_ = nullptr;
        map_size_ = 0;
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    width_ = height_ = frame_bytes_ = 0;
    last_seq_ = 0;
    last_live_ = false;
}

bool ShmPreviewReader::try_read_frame(std::vector<uint8_t>& out_bgr4) {
    if (!is_open()) return false;

    auto* hdr = static_cast<const ShmPreviewHeader*>(mapping_);
    const auto* pixels = static_cast<const uint8_t*>(mapping_) + header_bytes_;

    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint64_t s1 = hdr->seq.load(std::memory_order_acquire);
        if ((s1 & 1u) != 0u) continue;
        if (s1 == last_seq_) return false;

        out_bgr4.resize(frame_bytes_);
        std::memcpy(out_bgr4.data(), pixels, frame_bytes_);
        const bool live = hdr->is_live != 0u;

        std::atomic_thread_fence(std::memory_order_acquire);
        const uint64_t s2 = hdr->seq.load(std::memory_order_relaxed);
        if (s1 == s2) {
            last_seq_ = s2;
            last_live_ = live;
            return true;
        }
    }
    return false;
}

} // namespace wimp_gui
