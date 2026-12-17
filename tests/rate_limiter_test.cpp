#include "shellstead/rate_limiter.hpp"
#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>

using namespace shellstead;

namespace {

void test_lane_isolation() {
    RateLimiterConfig cfg;
    cfg.failure_burst = 3.0;
    cfg.failure_refill_per_sec = 1.0;
    cfg.peer_burst = 2.0;
    cfg.peer_refill_per_sec = 1.0;
    cfg.heartbeat_burst = 2.0;
    cfg.heartbeat_refill_per_sec = 1.0;
    RateLimiter rl(cfg);

    const std::int64_t t0 = 1000;
    // Exhaust failure lane completely.
    assert(rl.allow_failure(t0));
    assert(rl.allow_failure(t0));
    assert(rl.allow_failure(t0));
    assert(!rl.allow_failure(t0));
    assert(rl.failure_drops() == 1);

    // Valid peer ops and heartbeats are unaffected by exhausted failure lane.
    assert(rl.allow_peer_op("pane-1", false, t0));
    assert(rl.allow_peer_op("pane-1", false, t0));
    assert(!rl.allow_peer_op("pane-1", false, t0));

    // Reserved heartbeat lane stays available even when normal peer op bucket is empty.
    assert(rl.allow_heartbeat("pane-1", t0));
    assert(rl.allow_heartbeat("pane-1", t0));
    assert(!rl.allow_heartbeat("pane-1", t0));

    // Refill after 1s restores 1 token cleanly.
    assert(rl.allow_heartbeat("pane-1", t0 + 1000));
    assert(rl.allow_peer_op("pane-1", false, t0 + 1000));
}

void test_fixed_64_slot_reuse_and_external_ceiling() {
    RateLimiterConfig cfg;
    cfg.external_send_burst = 5.0;
    cfg.external_send_refill_per_sec = 1.0;
    cfg.external_register_burst = 2.0;
    cfg.external_register_refill_per_sec = 0.5;
    RateLimiter rl(cfg);

    // Populate > 64 distinct peers; table stays capped at 64 slots with oldest-idle eviction.
    for (int i = 0; i < 100; ++i) {
        assert(rl.allow_peer_op("peer-" + std::to_string(i), false, 2000 + i));
    }
    assert(rl.active_peer_slots() == RateLimiter::max_peer_slots);

    // Shared external send ceiling caps aggregate external traffic across distinct external peers.
    const std::int64_t t1 = 5000;
    for (int i = 0; i < 5; ++i) {
        assert(rl.allow_peer_op("ext:" + std::to_string(i), true, t1));
    }
    assert(!rl.allow_peer_op("ext:99", true, t1));
    // Non-external PTY pane traffic still succeeds despite exhausted external ceiling.
    assert(rl.allow_peer_op("pty-pane", false, t1));

    // External registration ceiling.
    assert(rl.allow_external_register(t1));
    assert(rl.allow_external_register(t1));
    assert(!rl.allow_external_register(t1));
    assert(rl.allow_external_register(t1 + 2000));
}

} // namespace

int main() {
    test_lane_isolation();
    test_fixed_64_slot_reuse_and_external_ceiling();
    std::cout << "PASS: rate_limiter_test\n";
    return 0;
}
