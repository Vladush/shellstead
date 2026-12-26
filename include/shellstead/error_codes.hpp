#pragma once
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace shellstead {

namespace error_code {
inline constexpr std::string_view pane_exited = "pane_exited";
inline constexpr std::string_view pane_closed = "pane_closed";
inline constexpr std::string_view pane_unavailable = "pane_unavailable";
inline constexpr std::string_view pane_busy = "pane_busy";
inline constexpr std::string_view unknown_pane = "unknown_pane";
inline constexpr std::string_view session_not_found = "session_not_found";
inline constexpr std::string_view ambiguous_session = "ambiguous_session";
inline constexpr std::string_view stale_generation = "stale_generation";
inline constexpr std::string_view stale_run = "stale_run";
inline constexpr std::string_view stale_pane_token = "stale_pane_token";
inline constexpr std::string_view ancestry_mismatch = "ancestry_mismatch";
inline constexpr std::string_view identity_mismatch = "identity_mismatch";
inline constexpr std::string_view agent_pinned = "agent_pinned";
inline constexpr std::string_view not_agent = "not_agent";
inline constexpr std::string_view inbox_full = "inbox_full";
inline constexpr std::string_view peer_limit_reached = "peer_limit_reached";
inline constexpr std::string_view unread_messages = "unread_messages";
inline constexpr std::string_view rate_limited = "rate_limited";
inline constexpr std::string_view busy = "busy";
inline constexpr std::string_view external_unregistered = "external_unregistered";
inline constexpr std::string_view external_to_external = "external_to_external";
inline constexpr std::string_view name_locked = "name_locked";
} // namespace error_code

struct PaneSlot {
    std::uint64_t value = 0;

    [[nodiscard]] constexpr auto operator<=>(const PaneSlot&) const noexcept = default;
    [[nodiscard]] constexpr std::uint64_t to_wire() const noexcept { return value; }
    [[nodiscard]] static constexpr PaneSlot from_wire(std::uint64_t raw) noexcept { return PaneSlot{raw}; }
};

struct PaneGeneration {
    std::uint64_t value = 0;

    [[nodiscard]] constexpr auto operator<=>(const PaneGeneration&) const noexcept = default;
    [[nodiscard]] constexpr std::uint64_t to_wire() const noexcept { return value; }
    [[nodiscard]] static constexpr PaneGeneration from_wire(std::uint64_t raw) noexcept { return PaneGeneration{raw}; }
};

struct InboxSeq {
    std::uint64_t value = 0;

    [[nodiscard]] constexpr auto operator<=>(const InboxSeq&) const noexcept = default;
    [[nodiscard]] constexpr std::uint64_t to_wire() const noexcept { return value; }
    [[nodiscard]] static constexpr InboxSeq from_wire(std::uint64_t raw) noexcept { return InboxSeq{raw}; }
};

struct MetaRevision {
    std::uint64_t value = 0;

    [[nodiscard]] constexpr auto operator<=>(const MetaRevision&) const noexcept = default;
    [[nodiscard]] constexpr std::uint64_t to_wire() const noexcept { return value; }
    [[nodiscard]] static constexpr MetaRevision from_wire(std::uint64_t raw) noexcept { return MetaRevision{raw}; }
};

struct PaneHandle {
    PaneSlot slot{};
    PaneGeneration generation{};

    [[nodiscard]] constexpr bool operator==(const PaneHandle&) const noexcept = default;
};

struct TransparentStringHash {
    using is_transparent = void;

    [[nodiscard]] std::size_t operator()(std::string_view value) const noexcept {
        return std::hash<std::string_view>{}(value);
    }
    [[nodiscard]] std::size_t operator()(const std::string& value) const noexcept {
        return std::hash<std::string_view>{}(value);
    }
};

} // namespace shellstead

template <>
struct std::hash<shellstead::PaneSlot> {
    [[nodiscard]] std::size_t operator()(shellstead::PaneSlot slot) const noexcept {
        return std::hash<std::uint64_t>{}(slot.value);
    }
};

template <>
struct std::hash<shellstead::PaneGeneration> {
    [[nodiscard]] std::size_t operator()(shellstead::PaneGeneration gen) const noexcept {
        return std::hash<std::uint64_t>{}(gen.value);
    }
};

template <>
struct std::hash<shellstead::InboxSeq> {
    [[nodiscard]] std::size_t operator()(shellstead::InboxSeq seq) const noexcept {
        return std::hash<std::uint64_t>{}(seq.value);
    }
};

template <>
struct std::hash<shellstead::MetaRevision> {
    [[nodiscard]] std::size_t operator()(shellstead::MetaRevision rev) const noexcept {
        return std::hash<std::uint64_t>{}(rev.value);
    }
};

template <>
struct std::hash<shellstead::PaneHandle> {
    [[nodiscard]] std::size_t operator()(shellstead::PaneHandle handle) const noexcept {
        const auto h1 = std::hash<std::uint64_t>{}(handle.slot.value);
        const auto h2 = std::hash<std::uint64_t>{}(handle.generation.value);
        return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6U) + (h1 >> 2U));
    }
};
