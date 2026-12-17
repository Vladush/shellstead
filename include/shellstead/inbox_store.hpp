#pragma once
#include "shellstead/error_codes.hpp"
#include "shellstead/protocol.hpp"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace shellstead {

struct InboxMessage {
    std::string id;
    std::string session;
    std::string pane_id;
    std::shared_ptr<const std::string> body;
    std::string from_session;
    std::string from_pane;
    std::string reply_to;
    std::int64_t ts = 0;
    InboxSeq seq{};
    PaneGeneration generation{};

    [[nodiscard]] std::size_t body_bytes() const noexcept {
        return body ? body->size() : 0UZ;
    }

    [[nodiscard]] Json to_json(bool headers_only = false) const;
};

enum class EnqueueStatus : std::uint8_t {
    ok,
    pane_full,
    global_full,
    stale_generation,
};

struct InboxReadOptions {
    std::size_t limit = 100;
    bool ack = false;
    bool headers_only = false;
    std::string_view reply_to;
    std::string_view from_session;
    std::optional<InboxSeq> after_seq;
};

struct InboxReadResult {
    Json messages = Json::array();
    std::size_t acknowledged = 0;
    std::size_t remaining = 0;
    InboxSeq last_seq{};
    PaneGeneration generation{};
    bool stale_generation = false;
};

struct InboxAckResult {
    Json acked_ids = Json::array();
    std::size_t acknowledged = 0;
    std::size_t remaining = 0;
    bool stale_generation = false;
};

struct InboxEraseStats {
    std::size_t unread = 0;
    std::size_t bytes = 0;
};

struct InboxLimits {
    std::size_t pane_capacity = 256;
    std::size_t global_capacity = 2048;
    std::size_t pane_bytes_capacity = 0;   // 0 = unbounded
    std::size_t global_bytes_capacity = 0; // 0 = unbounded
};

// Fixed-capacity per-pane ring inbox.
// Concurrency contract: mutations occur under the caller's mutex; unread() uses
// atomic acquire/release so read-only snapshot probes stay race-free under TSan.
class PaneInbox {
public:
    explicit PaneInbox(std::size_t capacity, PaneGeneration generation = PaneGeneration{1});

    [[nodiscard]] std::size_t capacity() const noexcept { return slots_.size(); }
    [[nodiscard]] std::size_t unread() const noexcept {
        return unread_.load(std::memory_order_acquire);
    }
    [[nodiscard]] std::size_t bytes() const noexcept { return bytes_; }
    [[nodiscard]] PaneGeneration generation() const noexcept { return generation_; }
    [[nodiscard]] InboxSeq last_seq() const noexcept { return InboxSeq{next_seq_ > 0 ? next_seq_ - 1 : 0}; }

    [[nodiscard]] bool can_enqueue(std::size_t body_bytes, std::size_t max_bytes) const noexcept;
    [[nodiscard]] const InboxMessage& push(InboxMessage message);
    [[nodiscard]] InboxReadResult read(const InboxReadOptions& options);
    [[nodiscard]] InboxAckResult ack_ids(const std::set<std::string, std::less<>>& ids);
    [[nodiscard]] InboxAckResult ack_up_to(InboxSeq up_to, PaneGeneration expected_generation);
    [[nodiscard]] InboxEraseStats clear_for_generation(PaneGeneration new_generation);

private:
    void compact_ring();

    std::vector<std::optional<InboxMessage>> slots_;
    std::size_t head_ = 0;
    std::size_t count_ = 0;
    std::size_t bytes_ = 0;
    std::uint64_t next_seq_ = 1;
    PaneGeneration generation_{1};
    std::atomic<std::size_t> unread_{0};
};

class InboxStore {
public:
    InboxStore() = default;

    void register_pane(std::string_view pane_id, PaneGeneration generation, std::size_t capacity = 256UZ);
    [[nodiscard]] InboxEraseStats rotate_generation(std::string_view pane_id, PaneGeneration new_generation,
                                                    std::size_t capacity = 256UZ);
    [[nodiscard]] InboxEraseStats erase_pane(std::string_view pane_id);

    // Enqueues a message and returns a header-only receipt (without copying body text).
    [[nodiscard]] std::pair<EnqueueStatus, Json> enqueue(
        std::string_view pane_id, InboxMessage message, PaneGeneration pane_generation,
        const InboxLimits& limits);

    [[nodiscard]] InboxReadResult read(std::string_view pane_id, const InboxReadOptions& options,
                                       PaneGeneration expected_generation = PaneGeneration{0});

    [[nodiscard]] InboxAckResult ack_ids(std::string_view pane_id,
                                         const std::set<std::string, std::less<>>& ids,
                                         PaneGeneration expected_generation = PaneGeneration{0});

    [[nodiscard]] InboxAckResult ack_up_to(std::string_view pane_id, InboxSeq up_to,
                                           PaneGeneration expected_generation,
                                           PaneGeneration live_generation = PaneGeneration{0});

    [[nodiscard]] std::size_t unread(std::string_view pane_id) const noexcept;
    [[nodiscard]] std::size_t pane_bytes(std::string_view pane_id) const noexcept;
    [[nodiscard]] PaneGeneration generation(std::string_view pane_id) const noexcept;
    [[nodiscard]] std::size_t total_messages() const noexcept { return total_messages_; }
    [[nodiscard]] std::size_t total_bytes() const noexcept { return total_bytes_; }

private:
    using Map = std::unordered_map<std::string, std::unique_ptr<PaneInbox>,
                                   TransparentStringHash, std::equal_to<>>;

    [[nodiscard]] PaneInbox& ensure_inbox(std::string_view pane_id, std::size_t capacity,
                                          PaneGeneration generation);

    Map panes_;
    std::size_t total_messages_ = 0;
    std::size_t total_bytes_ = 0;
};

} // namespace shellstead
