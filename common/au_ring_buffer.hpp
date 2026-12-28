#pragma once

#include "wimp_ingest.hpp"

#include <deque>
#include <atomic>

class AccessUnitRing {
public:
    explicit AccessUnitRing(size_t capacity = 16) : capacity_(capacity) {}

    void push(AccessUnit au) {
        std::lock_guard<std::mutex> lk(mtx_);
        if (au.is_idr) {
            // Cache latest parameter sets if present in this AU
            // (caller can also merge cached SPS/PPS before push)
        }
        if (queue_.size() >= capacity_) {
            queue_.pop_front();
            dropped_frames_.fetch_add(1, std::memory_order_relaxed);
            // Overrun means decoder is behind -> force IDR snap on next pop
            need_idr_recovery_ = true;
        }
        queue_.push_back(std::move(au));
        cv_.notify_one();
    }

    void mark_stall_or_reconnect() {
        std::lock_guard<std::mutex> lk(mtx_);
        need_idr_recovery_ = true;
        cv_.notify_all();
    }

    void stop() {
        std::lock_guard<std::mutex> lk(mtx_);
        stopped_ = true;
        cv_.notify_all();
    }

    // Returns nullopt on stop; otherwise returns the next AU to feed libavcodec.
    std::optional<AccessUnit> pop_for_decode() {
        std::unique_lock<std::mutex> lk(mtx_);
        cv_.wait(lk, [&] { return stopped_ || !queue_.empty(); });
        if (stopped_ && queue_.empty()) return std::nullopt;

        if (need_idr_recovery_) {
            // Find the latest IDR in the queue
            ssize_t latest_idr = -1;
            for (size_t i = 0; i < queue_.size(); ++i) {
                if (queue_[i].is_idr) latest_idr = static_cast<ssize_t>(i);
            }

            if (latest_idr >= 0) {
                // Drop everything older than the latest IDR
                size_t dropped = static_cast<size_t>(latest_idr);
                queue_.erase(queue_.begin(), queue_.begin() + latest_idr);
                dropped_frames_.fetch_add(dropped, std::memory_order_relaxed);
                need_idr_recovery_ = false;
            } else {
                // No IDR queued yet: drain non-IDR frames so we don't feed garbage
                dropped_frames_.fetch_add(queue_.size(), std::memory_order_relaxed);
                queue_.clear();
                return AccessUnit{}; // Caller treats empty annexb as "still waiting for IDR"
            }
        }

        AccessUnit out = std::move(queue_.front());
        queue_.pop_front();
        return out;
    }

    uint64_t dropped_frames() const {
        return dropped_frames_.load(std::memory_order_relaxed);
    }

private:
    size_t capacity_;
    mutable std::mutex mtx_;
    std::condition_variable cv_;
    std::deque<AccessUnit> queue_;
    bool need_idr_recovery_ = true; // Start on IDR after initial connect
    bool stopped_ = false;
    std::atomic<uint64_t> dropped_frames_{0};
};
