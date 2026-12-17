#include "shellstead/inbox_store.hpp"
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace shellstead {

Json InboxMessage::to_json(bool headers_only) const {
    Json out = {
        {"id", id},
        {"session", session},
        {"paneID", pane_id},
        {"fromSession", from_session},
        {"fromPane", from_pane},
        {"ts", ts},
        {"seq", seq.to_wire()},
    };
    if (!headers_only) {
        out["text"] = body ? *body : std::string{};
    }
    if (!reply_to.empty()) {
        out["replyTo"] = reply_to;
    }
    return out;
}

PaneInbox::PaneInbox(std::size_t capacity, PaneGeneration generation)
    : slots_(std::max<std::size_t>(1UZ, capacity)), generation_(generation) {}

bool PaneInbox::can_enqueue(std::size_t body_bytes, std::size_t max_bytes) const noexcept {
    if (count_ >= slots_.size()) return false;
    if (max_bytes > 0 && bytes_ + body_bytes > max_bytes) return false;
    return true;
}

const InboxMessage& PaneInbox::push(InboxMessage message) {
    if (count_ >= slots_.size()) {
        throw std::runtime_error("pane inbox ring is full");
    }
    message.seq = InboxSeq{next_seq_++};
    message.generation = generation_;
    const std::size_t tail = (head_ + count_) % slots_.size();
    bytes_ += message.body_bytes();
    auto& slot = slots_.at(tail);
    slot.emplace(std::move(message));
    ++count_;
    unread_.store(count_, std::memory_order_release);
    return *slot;
}

void PaneInbox::compact_ring() {
    const std::size_t cap = slots_.size();
    while (count_ > 0 && !slots_.at(head_).has_value()) {
        head_ = (head_ + 1) % cap;
        --count_;
    }
    if (count_ == 0) {
        head_ = 0;
        unread_.store(0, std::memory_order_release);
        return;
    }
    std::size_t write_idx = 0;
    for (std::size_t read_idx = 0; read_idx < count_; ++read_idx) {
        auto& src = slots_.at((head_ + read_idx) % cap);
        if (!src.has_value()) continue;
        if (write_idx != read_idx) {
            slots_.at((head_ + write_idx) % cap).emplace(std::move(*src));
            src.reset();
        }
        ++write_idx;
    }
    count_ = write_idx;
    unread_.store(count_, std::memory_order_release);
}

InboxReadResult PaneInbox::read(const InboxReadOptions& options) {
    InboxReadResult result;
    result.generation = generation_;
    result.last_seq = last_seq();
    const std::size_t cap = slots_.size();
    std::size_t matched = 0;
    bool erased_any = false;
    for (std::size_t i = 0; i < count_ && matched < options.limit; ++i) {
        auto& slot = slots_.at((head_ + i) % cap);
        if (!slot.has_value()) continue;
        const auto& msg = *slot;
        if (options.after_seq.has_value() && msg.seq <= *options.after_seq) continue;
        if (!options.reply_to.empty() && msg.reply_to != options.reply_to) continue;
        if (!options.from_session.empty() && msg.from_session != options.from_session) continue;
        result.messages.push_back(msg.to_json(options.headers_only));
        ++matched;
        if (options.ack) {
            bytes_ -= msg.body_bytes();
            slot.reset();
            erased_any = true;
        }
    }
    if (erased_any) {
        compact_ring();
        result.acknowledged = matched;
    }
    result.remaining = count_;
    return result;
}

InboxAckResult PaneInbox::ack_ids(const std::set<std::string, std::less<>>& ids) {
    InboxAckResult result;
    const std::size_t cap = slots_.size();
    bool erased_any = false;
    for (std::size_t i = 0; i < count_; ++i) {
        auto& slot = slots_.at((head_ + i) % cap);
        if (!slot.has_value()) continue;
        if (ids.contains(slot->id)) {
            result.acked_ids.push_back(slot->id);
            bytes_ -= slot->body_bytes();
            slot.reset();
            ++result.acknowledged;
            erased_any = true;
        }
    }
    if (erased_any) compact_ring();
    result.remaining = count_;
    return result;
}

InboxAckResult PaneInbox::ack_up_to(InboxSeq up_to, PaneGeneration expected_generation) {
    InboxAckResult result;
    if (expected_generation.value == 0 || expected_generation != generation_) {
        result.stale_generation = true;
        result.remaining = count_;
        return result;
    }
    const std::size_t cap = slots_.size();
    bool erased_any = false;
    for (std::size_t i = 0; i < count_; ++i) {
        auto& slot = slots_.at((head_ + i) % cap);
        if (!slot.has_value()) continue;
        if (slot->seq <= up_to) {
            result.acked_ids.push_back(slot->id);
            bytes_ -= slot->body_bytes();
            slot.reset();
            ++result.acknowledged;
            erased_any = true;
        }
    }
    if (erased_any) compact_ring();
    result.remaining = count_;
    return result;
}

InboxEraseStats PaneInbox::clear_for_generation(PaneGeneration new_generation) {
    const InboxEraseStats stats{count_, bytes_};
    for (auto& slot : slots_) slot.reset();
    head_ = 0;
    count_ = 0;
    bytes_ = 0;
    next_seq_ = 1;
    generation_ = new_generation;
    unread_.store(0, std::memory_order_release);
    return stats;
}

PaneInbox& InboxStore::ensure_inbox(std::string_view pane_id, std::size_t capacity,
                                    PaneGeneration generation) {
    if (const auto it = panes_.find(pane_id); it != panes_.end()) {
        return *it->second;
    }
    auto [it, inserted] = panes_.emplace(
        std::string(pane_id), std::make_unique<PaneInbox>(capacity, generation));
    (void)inserted;
    return *it->second;
}

void InboxStore::register_pane(std::string_view pane_id, PaneGeneration generation, std::size_t capacity) {
    if (const auto it = panes_.find(pane_id); it != panes_.end()) {
        if (it->second->generation() == generation) return;
        const auto stats = it->second->clear_for_generation(generation);
        total_messages_ -= stats.unread;
        total_bytes_ -= stats.bytes;
        return;
    }
    panes_.emplace(std::string(pane_id), std::make_unique<PaneInbox>(capacity, generation));
}

InboxEraseStats InboxStore::rotate_generation(std::string_view pane_id, PaneGeneration new_generation,
                                              std::size_t capacity) {
    if (const auto it = panes_.find(pane_id); it != panes_.end()) {
        if (it->second->generation() == new_generation) return {};
        const auto stats = it->second->clear_for_generation(new_generation);
        total_messages_ -= stats.unread;
        total_bytes_ -= stats.bytes;
        return stats;
    }
    panes_.emplace(std::string(pane_id), std::make_unique<PaneInbox>(capacity, new_generation));
    return {};
}

InboxEraseStats InboxStore::erase_pane(std::string_view pane_id) {
    const auto it = panes_.find(pane_id);
    if (it == panes_.end()) return {};
    const InboxEraseStats stats{it->second->unread(), it->second->bytes()};
    total_messages_ -= stats.unread;
    total_bytes_ -= stats.bytes;
    panes_.erase(it);
    return stats;
}

std::pair<EnqueueStatus, Json> InboxStore::enqueue(
    std::string_view pane_id, InboxMessage message, PaneGeneration pane_generation,
    const InboxLimits& limits) {
    const std::size_t msg_bytes = message.body_bytes();
    const auto existing = panes_.find(pane_id);
    if (existing != panes_.end()) {
        if (pane_generation.value != 0 && existing->second->generation() != pane_generation) {
            return {EnqueueStatus::stale_generation, Json{}};
        }
        if (!existing->second->can_enqueue(msg_bytes, limits.pane_bytes_capacity)) {
            return {EnqueueStatus::pane_full, Json{}};
        }
    } else if (limits.pane_capacity == 0 ||
               (limits.pane_bytes_capacity > 0 && msg_bytes > limits.pane_bytes_capacity)) {
        return {EnqueueStatus::pane_full, Json{}};
    }
    if (total_messages_ >= limits.global_capacity ||
        (limits.global_bytes_capacity > 0 && total_bytes_ + msg_bytes > limits.global_bytes_capacity)) {
        return {EnqueueStatus::global_full, Json{}};
    }
    auto& inbox = (existing != panes_.end())
        ? *existing->second
        : ensure_inbox(pane_id, limits.pane_capacity, pane_generation);
    const auto& stored = inbox.push(std::move(message));
    ++total_messages_;
    total_bytes_ += msg_bytes;
    return {EnqueueStatus::ok, stored.to_json(true)};
}

InboxReadResult InboxStore::read(std::string_view pane_id, const InboxReadOptions& options,
                                 PaneGeneration expected_generation) {
    const auto it = panes_.find(pane_id);
    if (it == panes_.end()) {
        InboxReadResult empty;
        empty.generation = expected_generation;
        return empty;
    }
    if (expected_generation.value != 0 && it->second->generation() != expected_generation) {
        InboxReadResult stale;
        stale.generation = it->second->generation();
        stale.remaining = it->second->unread();
        stale.last_seq = it->second->last_seq();
        stale.stale_generation = true;
        return stale;
    }
    const std::size_t before_msgs = it->second->unread();
    const std::size_t before_bytes = it->second->bytes();
    auto result = it->second->read(options);
    total_messages_ -= (before_msgs - it->second->unread());
    total_bytes_ -= (before_bytes - it->second->bytes());
    return result;
}

InboxAckResult InboxStore::ack_ids(std::string_view pane_id,
                                   const std::set<std::string, std::less<>>& ids,
                                   PaneGeneration expected_generation) {
    const auto it = panes_.find(pane_id);
    if (it == panes_.end()) return {};
    if (expected_generation.value != 0 && it->second->generation() != expected_generation) {
        InboxAckResult stale;
        stale.stale_generation = true;
        stale.remaining = it->second->unread();
        return stale;
    }
    const std::size_t before_msgs = it->second->unread();
    const std::size_t before_bytes = it->second->bytes();
    auto result = it->second->ack_ids(ids);
    total_messages_ -= (before_msgs - it->second->unread());
    total_bytes_ -= (before_bytes - it->second->bytes());
    return result;
}

InboxAckResult InboxStore::ack_up_to(std::string_view pane_id, InboxSeq up_to,
                                     PaneGeneration expected_generation,
                                     PaneGeneration live_generation) {
    const auto it = panes_.find(pane_id);
    if (it == panes_.end()) {
        InboxAckResult empty;
        if (expected_generation.value == 0 ||
            (live_generation.value != 0 && expected_generation != live_generation)) {
            empty.stale_generation = true;
        }
        return empty;
    }
    const std::size_t before_msgs = it->second->unread();
    const std::size_t before_bytes = it->second->bytes();
    auto result = it->second->ack_up_to(up_to, expected_generation);
    total_messages_ -= (before_msgs - it->second->unread());
    total_bytes_ -= (before_bytes - it->second->bytes());
    return result;
}

std::size_t InboxStore::unread(std::string_view pane_id) const noexcept {
    const auto it = panes_.find(pane_id);
    return it == panes_.end() ? 0UZ : it->second->unread();
}

std::size_t InboxStore::pane_bytes(std::string_view pane_id) const noexcept {
    const auto it = panes_.find(pane_id);
    return it == panes_.end() ? 0UZ : it->second->bytes();
}

PaneGeneration InboxStore::generation(std::string_view pane_id) const noexcept {
    const auto it = panes_.find(pane_id);
    return it == panes_.end() ? PaneGeneration{0} : it->second->generation();
}

} // namespace shellstead
