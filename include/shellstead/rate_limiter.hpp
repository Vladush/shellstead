#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

namespace shellstead {

struct RateLimiterConfig {
    double peer_burst = 60.0;
    double peer_refill_per_sec = 30.0;
    double heartbeat_burst = 10.0;
    double heartbeat_refill_per_sec = 2.0;
    double failure_burst = 40.0;
    double failure_refill_per_sec = 10.0;
    double external_send_burst = 40.0;
    double external_send_refill_per_sec = 20.0;
    double external_register_burst = 16.0;
    double external_register_refill_per_sec = 4.0;
};

// Two-tier fixed-size rate limiter with isolated failure & heartbeat lanes,
// fixed 64-slot per-peer buckets (deterministic oldest-idle eviction, zero dynamic growth),
// and shared external send/register ceilings.
// Lock order: leaf mutex with respect to TokenRegistry; may be acquired under mux::mutex (never reverse).
class RateLimiter {
public:
    static constexpr std::size_t max_peer_slots = 64UZ;

    explicit RateLimiter(RateLimiterConfig config = {});
    ~RateLimiter() = default;
    RateLimiter(const RateLimiter&) = delete;
    RateLimiter& operator=(const RateLimiter&) = delete;
    RateLimiter(RateLimiter&&) = delete;
    RateLimiter& operator=(RateLimiter&&) = delete;

    [[nodiscard]] bool allow_failure(std::int64_t now_ms);
    [[nodiscard]] bool allow_heartbeat(std::string_view peer_key, std::int64_t now_ms);
    [[nodiscard]] bool allow_peer_op(std::string_view peer_key, bool is_external, std::int64_t now_ms);
    [[nodiscard]] bool allow_peer_ops(std::string_view peer_key, bool is_external, std::size_t count, std::int64_t now_ms);
    [[nodiscard]] bool allow_external_register(std::int64_t now_ms);

    [[nodiscard]] std::size_t active_peer_slots() const noexcept;
    [[nodiscard]] std::uint64_t failure_drops() const noexcept;

private:
    struct TokenBucket {
        double tokens = 0.0;
        std::int64_t last_ms = 0;
        bool initialized = false;

        [[nodiscard]] bool consume(double burst, double refill_per_sec, std::int64_t now_ms) noexcept;
        [[nodiscard]] bool consume_n(double burst, double refill_per_sec, std::size_t count, std::int64_t now_ms) noexcept;
    };

    struct PeerSlotEntry {
        std::string key;
        TokenBucket op_bucket;
        TokenBucket heartbeat_bucket;
        std::int64_t last_seen_ms = 0;
        bool occupied = false;
    };

    [[nodiscard]] PeerSlotEntry& find_or_evict_locked(std::string_view peer_key, std::int64_t now_ms);

    RateLimiterConfig config_;
    mutable std::mutex mutex_;
    TokenBucket failure_bucket_;
    TokenBucket external_send_bucket_;
    TokenBucket external_register_bucket_;
    std::array<PeerSlotEntry, max_peer_slots> slots_{};
    std::uint64_t failure_drops_ = 0;
};

} // namespace shellstead
