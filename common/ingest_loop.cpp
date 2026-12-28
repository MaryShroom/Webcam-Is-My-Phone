#include "annexb_parse.hpp"
#include "au_ring_buffer.hpp"
#include <sys/socket.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <cstring>
#include <chrono>

namespace {
bool read_exact(int fd, void* dst, size_t n, std::atomic<bool>& running) {
    auto* p = static_cast<uint8_t*>(dst);
    size_t got = 0;
    while (got < n && running.load(std::memory_order_relaxed)) {
        ssize_t r = ::recv(fd, p + got, n - got, 0);
        if (r == 0) return false; // EOF / ADB disconnect
        if (r < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return false; // Stall timeout
            return false;
        }
        got += static_cast<size_t>(r);
    }
    return got == n;
}

std::vector<uint8_t> prepend_cached_params(
    const std::vector<uint8_t>& sps,
    const std::vector<uint8_t>& pps,
    const std::vector<uint8_t>& au_bytes,
    bool has_sps,
    bool has_pps)
{
    if ((has_sps && has_pps) || sps.empty() || pps.empty()) return au_bytes;
    std::vector<uint8_t> merged;
    merged.reserve(sps.size() + pps.size() + au_bytes.size());
    merged.insert(merged.end(), sps.begin(), sps.end());
    merged.insert(merged.end(), pps.begin(), pps.end());
    merged.insert(merged.end(), au_bytes.begin(), au_bytes.end());
    return merged;
}
} // namespace

void run_socket_ingest(
    int sock_fd,
    AccessUnitRing& ring,
    std::atomic<bool>& running,
    auto on_ctrl_packet)
{
    // Set SO_RCVTIMEO (e.g. 250ms) so stalls trigger recovery cleanly
    timeval tv{.tv_sec = 0, .tv_usec = 250000};
    ::setsockopt(sock_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    std::vector<uint8_t> latest_sps;
    std::vector<uint8_t> latest_pps;
    uint64_t seq = 0;
    auto last_frame_tp = std::chrono::steady_clock::now();

    while (running.load(std::memory_order_relaxed)) {
        uint8_t hdr[13]; // 1 type + 8 pts_us + 4 len_be
        if (!read_exact(sock_fd, hdr, sizeof(hdr), running)) {
            auto now = std::chrono::steady_clock::now();
            if (now - last_frame_tp > std::chrono::milliseconds(500)) {
                ring.mark_stall_or_reconnect();
            }
            if (errno != EAGAIN && errno != EWOULDBLOCK) break;
            continue;
        }

        uint8_t msg_type = hdr[0];
        uint64_t pts_us = 0;
        std::memcpy(&pts_us, hdr + 1, sizeof(pts_us)); // Match endianness with sender
        uint32_t net_len = 0;
        std::memcpy(&net_len, hdr + 9, sizeof(net_len));
        uint32_t len = ntohl(net_len);

        if (len == 0 || len > (16u << 20)) break; // Sanity cap (16 MiB)
        std::vector<uint8_t> payload(len);
        if (!read_exact(sock_fd, payload.data(), len, running)) break;

        if (msg_type == static_cast<uint8_t>(FrameType::CTRL)) {
            on_ctrl_packet(std::move(payload));
            continue;
        }

        last_frame_tp = std::chrono::steady_clock::now();
        auto nals = scan_annexb_nals(payload);

        bool has_sps = false, has_pps = false, is_idr = false;
        for (const auto& nal : nals) {
            std::span<const uint8_t> nal_with_sc(
                payload.data() + (nal.offset - (payload[nal.offset - 4] == 1 ? 3 : 4)),
                                                 nal.size);
            if (nal.nal_type == 7) {
                has_sps = true;
                latest_sps.assign(nal_with_sc.begin(), nal_with_sc.end());
            } else if (nal.nal_type == 8) {
                has_pps = true;
                latest_pps.assign(nal_with_sc.begin(), nal_with_sc.end());
            } else if (nal.nal_type == 5) {
                is_idr = true;
            }
        }

        AccessUnit au;
        au.seq = ++seq;
        au.pts_us = pts_us;
        au.is_idr = is_idr;
        au.has_sps_pps = (has_sps && has_pps);
        au.annexb = is_idr
        ? prepend_cached_params(latest_sps, latest_pps, payload, has_sps, has_pps)
        : std::move(payload);

        ring.push(std::move(au));
    }

    ring.mark_stall_or_reconnect();
}
