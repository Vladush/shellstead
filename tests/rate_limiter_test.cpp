#include "shellstead/rate_limiter.hpp"
#include "test_support.hpp"
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <string>

using namespace shellstead;
using shellstead::test::require;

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
    require(rl.allow_failure(t0), "failure 1 allowed");
    require(rl.allow_failure(t0), "failure 2 allowed");
    require(rl.allow_failure(t0), "failure 3 allowed");
    require(!rl.allow_failure(t0), "failure 4 dropped");
    require(rl.failure_drops() == 1, "failure_drops == 1");

    // Valid peer ops and heartbeats are unaffected by exhausted failure lane.
    require(rl.allow_peer_op("pane-1", false, t0), "peer op 1 allowed");
    require(rl.allow_peer_op("pane-1", false, t0), "peer op 2 allowed");
    require(!rl.allow_peer_op("pane-1", false, t0), "peer op 3 throttled");

    // Reserved heartbeat lane stays available even when normal peer op bucket is empty.
    require(rl.allow_heartbeat("pane-1", t0), "heartbeat 1 allowed");
    require(rl.allow_heartbeat("pane-1", t0), "heartbeat 2 allowed");
    require(!rl.allow_heartbeat("pane-1", t0), "heartbeat 3 throttled");

    // Refill after 1s restores 1 token cleanly.
    require(rl.allow_heartbeat("pane-1", t0 + 1000), "heartbeat refilled");
    require(rl.allow_peer_op("pane-1", false, t0 + 1000), "peer op refilled");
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
        require(rl.allow_peer_op("peer-" + std::to_string(i), false, 2000 + i), "peer slot op allowed");
    }
    require(rl.active_peer_slots() == RateLimiter::max_peer_slots, "slot table capped at max_peer_slots");

    // Shared external send ceiling caps aggregate external traffic across distinct external peers.
    const std::int64_t t1 = 5000;
    for (int i = 0; i < 5; ++i) {
        require(rl.allow_peer_op("ext:" + std::to_string(i), true, t1), "external op within burst");
    }
    require(!rl.allow_peer_op("ext:99", true, t1), "external ceiling exceeded");
    // Non-external PTY pane traffic still succeeds despite exhausted external ceiling.
    require(rl.allow_peer_op("pty-pane", false, t1), "pty pane unaffected by external ceiling");

    // External registration ceiling.
    require(rl.allow_external_register(t1), "external register 1");
    require(rl.allow_external_register(t1), "external register 2");
    require(!rl.allow_external_register(t1), "external register 3 throttled");
    require(rl.allow_external_register(t1 + 2000), "external register refilled");
}

} // namespace

int main() {
    try {
        test_lane_isolation();
        test_fixed_64_slot_reuse_and_external_ceiling();
    } catch (const std::exception& error) {
        std::cerr << "rate limiter test: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "PASS: rate_limiter_test\n";
    return 0;
}
