#include "shellstead/rate_limiter.hpp"
#include <algorithm>
#include <limits>

namespace shellstead {

bool RateLimiter::TokenBucket::consume(double burst, double refill_per_sec, std::int64_t now_ms) noexcept {
    if (!initialized) {
        tokens = burst;
        last_ms = now_ms;
        initialized = true;
    } else if (now_ms > last_ms) {
        const double elapsed_sec = static_cast<double>(now_ms - last_ms) / 1000.0;
        tokens = std::min(burst, tokens + elapsed_sec * refill_per_sec);
        last_ms = now_ms;
    }
    if (tokens < 1.0) return false;
    tokens -= 1.0;
    return true;
}

RateLimiter::RateLimiter(RateLimiterConfig config) : config_(config) {}

RateLimiter::PeerSlotEntry& RateLimiter::find_or_evict_locked(std::string_view peer_key, std::int64_t now_ms) {
    std::size_t free_idx = max_peer_slots;
    std::size_t oldest_idx = 0;
    std::int64_t oldest_seen = std::numeric_limits<std::int64_t>::max();
    for (std::size_t i = 0; i < max_peer_slots; ++i) {
        auto& entry = slots_.at(i);
        if (entry.occupied) {
            if (entry.key == peer_key) {
                entry.last_seen_ms = now_ms;
                return entry;
            }
            if (entry.last_seen_ms < oldest_seen) {
                oldest_seen = entry.last_seen_ms;
                oldest_idx = i;
            }
        } else if (free_idx == max_peer_slots) {
            free_idx = i;
        }
    }
    const std::size_t target = (free_idx < max_peer_slots) ? free_idx : oldest_idx;
    auto& slot = slots_.at(target);
    slot = PeerSlotEntry{};
    slot.key = std::string(peer_key);
    slot.last_seen_ms = now_ms;
    slot.occupied = true;
    return slot;
}

bool RateLimiter::allow_failure(std::int64_t now_ms) {
    std::scoped_lock lock(mutex_);
    const bool ok = failure_bucket_.consume(config_.failure_burst, config_.failure_refill_per_sec, now_ms);
    if (!ok) ++failure_drops_;
    return ok;
}

bool RateLimiter::allow_heartbeat(std::string_view peer_key, std::int64_t now_ms) {
    std::scoped_lock lock(mutex_);
    auto& slot = find_or_evict_locked(peer_key, now_ms);
    return slot.heartbeat_bucket.consume(config_.heartbeat_burst, config_.heartbeat_refill_per_sec, now_ms);
}

bool RateLimiter::allow_peer_op(std::string_view peer_key, bool is_external, std::int64_t now_ms) {
    std::scoped_lock lock(mutex_);
    auto& slot = find_or_evict_locked(peer_key, now_ms);
    if (!slot.op_bucket.consume(config_.peer_burst, config_.peer_refill_per_sec, now_ms)) {
        return false;
    }
    if (is_external) {
        return external_send_bucket_.consume(config_.external_send_burst, config_.external_send_refill_per_sec, now_ms);
    }
    return true;
}

bool RateLimiter::allow_external_register(std::int64_t now_ms) {
    std::scoped_lock lock(mutex_);
    return external_register_bucket_.consume(
        config_.external_register_burst, config_.external_register_refill_per_sec, now_ms);
}

std::size_t RateLimiter::active_peer_slots() const noexcept {
    std::scoped_lock lock(mutex_);
    std::size_t count = 0;
    for (const auto& entry : slots_) {
        if (entry.occupied) ++count;
    }
    return count;
}

std::uint64_t RateLimiter::failure_drops() const noexcept {
    std::scoped_lock lock(mutex_);
    return failure_drops_;
}

} // namespace shellstead
