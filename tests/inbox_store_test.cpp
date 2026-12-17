#include "shellstead/error_codes.hpp"
#include "shellstead/inbox_store.hpp"
#include "shellstead/protocol.hpp"
#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>

using namespace shellstead;

namespace {

InboxMessage make_msg(std::string id, std::string session, std::string pane,
                      std::shared_ptr<const std::string> body, std::string from = "sender",
                      std::string reply_to = {}) {
    InboxMessage m;
    m.id = std::move(id);
    m.session = std::move(session);
    m.pane_id = std::move(pane);
    m.body = std::move(body);
    m.from_session = std::move(from);
    m.from_pane = "left";
    m.reply_to = std::move(reply_to);
    m.ts = 1000;
    return m;
}

void test_strong_types_and_secure_zero() {
    std::unordered_map<PaneHandle, int> handles;
    const PaneHandle h1{PaneSlot::from_wire(7), PaneGeneration::from_wire(3)};
    handles.emplace(h1, 42);
    assert(handles.at(h1) == 42);
    assert(h1.slot.to_wire() == 7);
    assert(h1.generation.to_wire() == 3);

    std::array<std::byte, 32> secret{};
    for (std::size_t i = 0; i < secret.size(); ++i) {
        secret.at(i) = static_cast<std::byte>(0xA5U);
    }
    secure_zero(secret);
    for (const auto b : secret) {
        assert(b == std::byte{0});
    }
}

void test_shared_bodies_and_ring_capacities() {
    InboxStore store;
    const InboxLimits limits{3, 5, 0, 0};
    auto shared_body = std::make_shared<const std::string>("broadcast-payload");

    for (const char* pane : {"p1", "p2", "p3"}) {
        const auto [status, receipt] = store.enqueue(
            pane, make_msg(std::string("id-") + pane, "s1", pane, shared_body),
            PaneGeneration{1}, limits);
        assert(status == EnqueueStatus::ok);
        assert(receipt.at("seq").get<std::uint64_t>() == 1);
        assert(!receipt.contains("text"));
    }
    // 1 local ref + 3 inbox refs = 4, confirming zero body copies across fan-out.
    assert(shared_body.use_count() == 4);
    assert(store.total_messages() == 3);

    // Fill p1 to pane capacity (3).
    assert(store.enqueue("p1", make_msg("m2", "s1", "p1", shared_body), PaneGeneration{1}, limits).first ==
           EnqueueStatus::ok);
    assert(store.enqueue("p1", make_msg("m3", "s1", "p1", shared_body), PaneGeneration{1}, limits).first ==
           EnqueueStatus::ok);
    assert(store.unread("p1") == 3);
    assert(store.total_messages() == 5);
    // Pane capacity takes precedence over global capacity for a full pane.
    assert(store.enqueue("p1", make_msg("m-pane", "s1", "p1", shared_body), PaneGeneration{1}, limits).first ==
           EnqueueStatus::pane_full);
    // Global capacity (5) rejects new messages on non-full panes.
    assert(store.enqueue("p2", make_msg("m4", "s1", "p2", shared_body), PaneGeneration{1}, limits).first ==
           EnqueueStatus::global_full);

    // Stale generation enqueue is rejected without mutating inbox.
    assert(store.enqueue("p2", make_msg("m-stale", "s1", "p2", shared_body), PaneGeneration{9},
                         InboxLimits{3, 100, 0, 0})
               .first == EnqueueStatus::stale_generation);
    assert(store.unread("p2") == 1);

    // Raise global cap so pane cap triggers.
    const InboxLimits pane_only{3, 100, 0, 0};
    assert(store.enqueue("p1", make_msg("m5", "s1", "p1", shared_body), PaneGeneration{1}, pane_only).first ==
           EnqueueStatus::pane_full);
}

void test_seq_after_headers_and_generation_ack() {
    InboxStore store;
    const InboxLimits limits{8, 32, 0, 0};
    const PaneGeneration gen1{1};
    store.register_pane("pane-a", gen1);

    for (int i = 1; i <= 4; ++i) {
        auto body = std::make_shared<const std::string>("msg-" + std::to_string(i));
        const auto [st, wire] = store.enqueue(
            "pane-a", make_msg("id-" + std::to_string(i), "s1", "pane-a", body), gen1, limits);
        assert(st == EnqueueStatus::ok);
        assert(wire.at("seq").get<std::uint64_t>() == static_cast<std::uint64_t>(i));
    }

    // Same-generation register/rotate must be a no-op and preserve messages/seq.
    store.register_pane("pane-a", gen1, 8);
    assert(store.unread("pane-a") == 4);
    assert(store.rotate_generation("pane-a", gen1, 8).unread == 0);
    assert(store.unread("pane-a") == 4);

    // Sparse ack (middle id) + prefix ack preserve ring FIFO order cleanly.
    const auto sparse = store.ack_ids("pane-a", {"id-2"}, gen1);
    assert(!sparse.stale_generation);
    assert(sparse.acknowledged == 1);
    assert(store.unread("pane-a") == 3);

    // Read headers only after seq 1 returns seq 3 and 4.
    InboxReadOptions opts;
    opts.after_seq = InboxSeq{1};
    opts.headers_only = true;
    const auto hdrs = store.read("pane-a", opts, gen1);
    assert(!hdrs.stale_generation);
    assert(hdrs.messages.size() == 2);
    assert(!hdrs.messages.at(0).contains("text"));
    assert(hdrs.messages.at(0).at("seq").get<std::uint64_t>() == 3);
    assert(hdrs.messages.at(1).at("seq").get<std::uint64_t>() == 4);
    assert(hdrs.generation == gen1);

    // Stale generation read / ack_ids / ack_up_to are rejected without mutating inbox.
    const auto stale_read = store.read("pane-a", opts, PaneGeneration{99});
    assert(stale_read.stale_generation);
    const auto stale_ids = store.ack_ids("pane-a", {"id-1"}, PaneGeneration{99});
    assert(stale_ids.stale_generation);
    const auto stale = store.ack_up_to("pane-a", InboxSeq{3}, PaneGeneration{99});
    assert(stale.stale_generation);
    assert(stale.acknowledged == 0);
    assert(store.unread("pane-a") == 3);

    // Matching generation upTo=3 removes seq 1 and 3 cleanly (seq 2 already acked).
    const auto ok_ack = store.ack_up_to("pane-a", InboxSeq{3}, gen1);
    assert(!ok_ack.stale_generation);
    assert(ok_ack.acknowledged == 2);
    assert(ok_ack.remaining == 1);
    assert(store.unread("pane-a") == 1);

    // Rotating generation clears remaining messages and resets seq to 1.
    const auto stats = store.rotate_generation("pane-a", PaneGeneration{2}, 8);
    assert(stats.unread == 1);
    assert(stats.bytes > 0);
    assert(store.unread("pane-a") == 0);
    assert(store.total_messages() == 0);

    auto body = std::make_shared<const std::string>("gen2-first");
    const auto [st2, wire2] = store.enqueue(
        "pane-a", make_msg("id-g2", "s1", "pane-a", body), PaneGeneration{2}, limits);
    assert(st2 == EnqueueStatus::ok);
    assert(wire2.at("seq").get<std::uint64_t>() == 1);

    // Old gen1 upTo cursor cannot ack gen2 messages.
    const auto cross_gen = store.ack_up_to("pane-a", InboxSeq{1}, gen1);
    assert(cross_gen.stale_generation);
    assert(store.unread("pane-a") == 1);
}

void test_concurrent_atomic_unread_tsan() {
    std::mutex mu;
    PaneInbox inbox(256, PaneGeneration{1});
    std::atomic<bool> done{false};

    // Reader calls unread() lock-free concurrently with writer mutations to exercise
    // the acquire/release atomic contract under ThreadSanitizer.
    std::thread reader([&] {
        while (!done.load(std::memory_order_acquire)) {
            const auto u = inbox.unread();
            assert(u <= 256);
        }
    });

    for (int i = 0; i < 400; ++i) {
        std::scoped_lock lock(mu);
        auto body = std::make_shared<const std::string>("payload");
        const auto& stored = inbox.push(make_msg("t-" + std::to_string(i), "s", "tsan-pane", body));
        if (i % 4 == 3) {
            const auto acked = inbox.ack_up_to(stored.seq, PaneGeneration{1});
            assert(!acked.stale_generation);
            assert(acked.acknowledged == 4);
        }
    }
    done.store(true, std::memory_order_release);
    reader.join();
    assert(inbox.unread() == 0);
}

} // namespace

int main() {
    test_strong_types_and_secure_zero();
    test_shared_bodies_and_ring_capacities();
    test_seq_after_headers_and_generation_ack();
    test_concurrent_atomic_unread_tsan();
    std::cout << "PASS: inbox_store_test\n";
    return 0;
}
