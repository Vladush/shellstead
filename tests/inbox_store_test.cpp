#include "shellstead/error_codes.hpp"
#include "shellstead/inbox_store.hpp"
#include "shellstead/protocol.hpp"
#include "test_support.hpp"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>

using namespace shellstead;
using shellstead::test::require;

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
    require(handles.at(h1) == 42, "PaneHandle map lookup");
    require(h1.slot.to_wire() == 7, "PaneSlot wire value");
    require(h1.generation.to_wire() == 3, "PaneGeneration wire value");

    std::array<std::byte, 32> secret{};
    for (std::size_t i = 0; i < secret.size(); ++i) {
        secret.at(i) = static_cast<std::byte>(0xA5U);
    }
    secure_zero(secret);
    for (const auto b : secret) {
        require(b == std::byte{0}, "secure_zero clears buffer");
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
        require(status == EnqueueStatus::ok, "shared enqueue ok");
        require(receipt.at("seq").get<std::uint64_t>() == 1, "first seq == 1");
        require(!receipt.contains("text"), "receipt omits body text");
    }
    // 1 local ref + 3 inbox refs = 4, confirming zero body copies across fan-out.
    require(shared_body.use_count() == 4, "shared body fan-out avoids copies");
    require(store.total_messages() == 3, "total messages == 3");

    // Fill p1 to pane capacity (3).
    require(store.enqueue("p1", make_msg("m2", "s1", "p1", shared_body), PaneGeneration{1}, limits).first ==
                EnqueueStatus::ok,
            "enqueue m2 ok");
    require(store.enqueue("p1", make_msg("m3", "s1", "p1", shared_body), PaneGeneration{1}, limits).first ==
                EnqueueStatus::ok,
            "enqueue m3 ok");
    require(store.unread("p1") == 3, "p1 unread == 3");
    require(store.total_messages() == 5, "total messages == 5");
    // Pane capacity takes precedence over global capacity for a full pane.
    require(store.enqueue("p1", make_msg("m-pane", "s1", "p1", shared_body), PaneGeneration{1}, limits).first ==
                EnqueueStatus::pane_full,
            "pane_full precedence");
    // Global capacity (5) rejects new messages on non-full panes.
    require(store.enqueue("p2", make_msg("m4", "s1", "p2", shared_body), PaneGeneration{1}, limits).first ==
                EnqueueStatus::global_full,
            "global_full rejection");

    // Stale generation enqueue is rejected without mutating inbox.
    require(store.enqueue("p2", make_msg("m-stale", "s1", "p2", shared_body), PaneGeneration{9},
                          InboxLimits{3, 100, 0, 0})
                    .first == EnqueueStatus::stale_generation,
            "stale generation enqueue rejected");
    require(store.unread("p2") == 1, "p2 unread unchanged after stale enqueue");

    // Raise global cap so pane cap triggers.
    const InboxLimits pane_only{3, 100, 0, 0};
    require(store.enqueue("p1", make_msg("m5", "s1", "p1", shared_body), PaneGeneration{1}, pane_only).first ==
                EnqueueStatus::pane_full,
            "pane_full with raised global cap");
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
        require(st == EnqueueStatus::ok, "seq enqueue ok");
        require(wire.at("seq").get<std::uint64_t>() == static_cast<std::uint64_t>(i), "seq increments monotonically");
    }

    // Same-generation register/rotate must be a no-op and preserve messages/seq.
    store.register_pane("pane-a", gen1, 8);
    require(store.unread("pane-a") == 4, "same-gen register preserves unread");
    require(store.rotate_generation("pane-a", gen1, 8).unread == 0, "same-gen rotate is no-op");
    require(store.unread("pane-a") == 4, "same-gen rotate preserves unread");

    // Sparse ack (middle id) + prefix ack preserve ring FIFO order cleanly.
    const auto sparse = store.ack_ids("pane-a", {"id-2"}, gen1);
    require(!sparse.stale_generation, "sparse ack generation valid");
    require(sparse.acknowledged == 1, "sparse ack count == 1");
    require(store.unread("pane-a") == 3, "unread after sparse ack");

    // Read headers only after seq 1 returns seq 3 and 4.
    InboxReadOptions opts;
    opts.after_seq = InboxSeq{1};
    opts.headers_only = true;
    const auto hdrs = store.read("pane-a", opts, gen1);
    require(!hdrs.stale_generation, "header read generation valid");
    require(hdrs.messages.size() == 2, "header read returns 2 messages");
    require(!hdrs.messages.at(0).contains("text"), "headersOnly omits text");
    require(hdrs.messages.at(0).at("seq").get<std::uint64_t>() == 3, "first header seq == 3");
    require(hdrs.messages.at(1).at("seq").get<std::uint64_t>() == 4, "second header seq == 4");
    require(hdrs.generation == gen1, "header generation matches");

    // Stale generation read / ack_ids / ack_up_to are rejected without mutating inbox.
    const auto stale_read = store.read("pane-a", opts, PaneGeneration{99});
    require(stale_read.stale_generation, "stale read rejected");
    const auto stale_ids = store.ack_ids("pane-a", {"id-1"}, PaneGeneration{99});
    require(stale_ids.stale_generation, "stale ack_ids rejected");
    const auto stale = store.ack_up_to("pane-a", InboxSeq{3}, PaneGeneration{99});
    require(stale.stale_generation, "stale ack_up_to rejected");
    require(stale.acknowledged == 0, "stale ack_up_to count == 0");
    require(store.unread("pane-a") == 3, "unread unchanged after stale ack");

    // Matching generation upTo=3 removes seq 1 and 3 cleanly (seq 2 already acked).
    const auto ok_ack = store.ack_up_to("pane-a", InboxSeq{3}, gen1);
    require(!ok_ack.stale_generation, "ack_up_to gen valid");
    require(ok_ack.acknowledged == 2, "ack_up_to count == 2");
    require(ok_ack.remaining == 1, "ack_up_to remaining == 1");
    require(store.unread("pane-a") == 1, "unread == 1 after ack_up_to");

    // Rotating generation clears remaining messages and resets seq to 1.
    const auto stats = store.rotate_generation("pane-a", PaneGeneration{2}, 8);
    require(stats.unread == 1, "rotate discards 1 unread");
    require(stats.bytes > 0, "rotate reports discarded bytes");
    require(store.unread("pane-a") == 0, "unread == 0 after rotate");
    require(store.total_messages() == 0, "total_messages == 0 after rotate");

    auto body = std::make_shared<const std::string>("gen2-first");
    const auto [st2, wire2] = store.enqueue(
        "pane-a", make_msg("id-g2", "s1", "pane-a", body), PaneGeneration{2}, limits);
    require(st2 == EnqueueStatus::ok, "gen2 enqueue ok");
    require(wire2.at("seq").get<std::uint64_t>() == 1, "gen2 seq resets to 1");

    // Old gen1 upTo cursor cannot ack gen2 messages.
    const auto cross_gen = store.ack_up_to("pane-a", InboxSeq{1}, gen1);
    require(cross_gen.stale_generation, "cross-gen ack rejected");
    require(store.unread("pane-a") == 1, "gen2 message retained");
}

void test_concurrent_atomic_unread_tsan() {
    std::mutex mu;
    PaneInbox inbox(256, PaneGeneration{1});
    std::atomic<bool> done{false};
    std::atomic<bool> reader_failed{false};

    // Reader calls unread() lock-free concurrently with writer mutations to exercise
    // the acquire/release atomic contract under ThreadSanitizer.
    std::thread reader([&] {
        while (!done.load(std::memory_order_acquire)) {
            const auto u = inbox.unread();
            if (u > 256) {
                reader_failed.store(true, std::memory_order_relaxed);
                break;
            }
        }
    });

    for (int i = 0; i < 400; ++i) {
        std::scoped_lock lock(mu);
        auto body = std::make_shared<const std::string>("payload");
        const auto& stored = inbox.push(make_msg("t-" + std::to_string(i), "s", "tsan-pane", body));
        if (i % 4 == 3) {
            const auto acked = inbox.ack_up_to(stored.seq, PaneGeneration{1});
            require(!acked.stale_generation, "concurrent ack gen valid");
            require(acked.acknowledged == 4, "concurrent ack count == 4");
        }
    }
    done.store(true, std::memory_order_release);
    reader.join();
    require(!reader_failed.load(std::memory_order_relaxed), "reader observed unread count above capacity");
    require(inbox.unread() == 0, "final unread == 0");
}

} // namespace

int main() {
    try {
        test_strong_types_and_secure_zero();
        test_shared_bodies_and_ring_capacities();
        test_seq_after_headers_and_generation_ack();
        test_concurrent_atomic_unread_tsan();
    } catch (const std::exception& error) {
        std::cerr << "inbox store test: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "PASS: inbox_store_test\n";
    return 0;
}
