#pragma once
#include "shellstead/error_codes.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#ifdef __linux__
#include <mutex>
#endif
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

namespace shellstead {

enum class PeerOrigin : std::uint8_t {
    daemon,
    pane,
    external,
    legacy_env,
};

enum class TokenState : std::uint8_t {
    live,
    stale,
    invalid,
};

enum class StaleReason : std::uint8_t {
    none,
    exited,
    respawned,
    closed,
    revoked,
    daemon_restarted,
};

enum class StrictAncestryMode : std::uint8_t {
    off,
    writes,
    all,
};

enum class AncestryStatus : std::uint8_t {
    ok,
    detached,
    unavailable,
};

[[nodiscard]] constexpr std::string_view ancestry_status_name(AncestryStatus status) noexcept {
    switch (status) {
    case AncestryStatus::ok: return "ok";
    case AncestryStatus::detached: return "detached";
    case AncestryStatus::unavailable: return "unavailable";
    }
    return "unavailable";
}

[[nodiscard]] constexpr std::string_view peer_origin_name(PeerOrigin origin) noexcept {
    switch (origin) {
    case PeerOrigin::daemon: return "daemon";
    case PeerOrigin::pane: return "pane";
    case PeerOrigin::external: return "external";
    case PeerOrigin::legacy_env: return "legacy_env";
    }
    return "daemon";
}

[[nodiscard]] constexpr std::string_view stale_reason_name(StaleReason reason) noexcept {
    switch (reason) {
    case StaleReason::none: return "";
    case StaleReason::exited: return "exited";
    case StaleReason::respawned: return "respawned";
    case StaleReason::closed: return "closed";
    case StaleReason::revoked: return "revoked";
    case StaleReason::daemon_restarted: return "daemon_restarted";
    }
    return "";
}

struct ResolvedPeer {
    PeerOrigin origin = PeerOrigin::daemon;
    TokenState state = TokenState::live;
    StaleReason stale_reason = StaleReason::none;
    std::string session_id;
    std::string pane_id;
    PaneSlot slot{};
    PaneGeneration own_generation{};
    PaneGeneration current_generation{};
    int pane_pid = -1;
    int peer_pid = -1;
    AncestryStatus ancestry_status = AncestryStatus::unavailable;
    bool ancestry_verified = false;
};

using Sha256Digest = std::array<std::uint8_t, 32>;

// Pure C++23 FIPS 180-4 SHA-256 and RFC 2104 HMAC-SHA256.
[[nodiscard]] Sha256Digest sha256(std::span<const std::byte> data) noexcept;
[[nodiscard]] Sha256Digest hmac_sha256(std::span<const std::byte> key, std::span<const std::byte> data) noexcept;
[[nodiscard]] bool constant_time_equal(const Sha256Digest& a, const Sha256Digest& b) noexcept;

// Exclusive 0600 pane token file helpers (O_CREAT|O_EXCL on POSIX, owner-ACL on Windows).
void write_exclusive_private_file(std::string_view path, std::string_view contents, bool fsync_parent_if_disk = true);
[[nodiscard]] std::string read_private_token_file(std::string_view path);
[[nodiscard]] bool is_tmpfs_directory(std::string_view dir) noexcept;
void remove_token_file_best_effort(std::string_view path) noexcept;
void sweep_orphan_pane_token_dirs(std::string_view panes_root, std::string_view current_run_id) noexcept;

// Per-pane HMAC-SHA256 token registry with 128-entry retired ring and zero grace window.
// Lock hierarchy:
//   - Hot RPC path: shared_lock(TokenRegistry) -> copy ResolvedPeer -> UNLOCK -> mux::mutex.
//   - Spawn/respawn/exit: mux::mutex -> unique_lock(TokenRegistry) (never reverse).
class TokenRegistry {
public:
    static constexpr std::string_view token_prefix = "stp1_";
    static constexpr std::string_view external_token_prefix = "ste1_";
    static constexpr std::size_t retired_ring_capacity = 128UZ;

    TokenRegistry();
    ~TokenRegistry() noexcept;
    TokenRegistry(const TokenRegistry&) = delete;
    TokenRegistry& operator=(const TokenRegistry&) = delete;
    TokenRegistry(TokenRegistry&&) = delete;
    TokenRegistry& operator=(TokenRegistry&&) = delete;

    // Generates a fresh pane token, stores only its HMAC-SHA256 digest, and returns
    // the plaintext secret for writing to the 0600 pane token file.
    [[nodiscard]] std::string issue(std::string_view session_id, std::string_view pane_id,
                                    PaneSlot slot, PaneGeneration generation, int pane_pid = -1);

    // Records the child shell PID for an active pane after spawn completes.
    void set_pane_pid(std::string_view pane_id, int pane_pid);

    // Issues an authenticated external peer token ("ste1_<64hex>") bound to ext:<uuid>.
    [[nodiscard]] std::string issue_external(std::string_view peer_id);

    // Immediately revokes a pane's or external peer's active token (zero grace window)
    // and records its digest in the 128-entry retired ring.
    void revoke_pane(std::string_view pane_id, StaleReason reason);

    // Resolves a wire paneToken under shared_lock. Returns a value copy.
    [[nodiscard]] ResolvedPeer resolve(std::string_view raw_token) const;

    [[nodiscard]] std::size_t active_count() const noexcept;
    [[nodiscard]] std::size_t retired_count() const noexcept;

private:
    struct DigestHash {
        [[nodiscard]] std::size_t operator()(const Sha256Digest& d) const noexcept {
            std::size_t h = 0;
            for (std::size_t i = 0; i < sizeof(std::size_t); ++i) {
                h = (h << 8U) | static_cast<std::size_t>(d.at(i));
            }
            return h;
        }
    };

    struct ActiveEntry {
        PeerOrigin origin = PeerOrigin::pane;
        std::string session_id;
        std::string pane_id;
        PaneSlot slot{};
        PaneGeneration generation{};
        int pane_pid = -1;
    };

    struct RetiredEntry {
        Sha256Digest digest{};
        std::string session_id;
        std::string pane_id;
        PaneSlot slot{};
        PaneGeneration own_generation{};
        StaleReason reason = StaleReason::none;
        std::int64_t retired_at_ms = 0;
        bool occupied = false;
    };

    void push_retired_locked(const Sha256Digest& digest, const ActiveEntry& entry, StaleReason reason);

    mutable std::shared_mutex mutex_;
    std::array<std::byte, 32> key_{};
    std::unordered_map<Sha256Digest, ActiveEntry, DigestHash> active_;
    std::unordered_map<std::string, Sha256Digest, TransparentStringHash, std::equal_to<>> by_pane_;
    std::array<RetiredEntry, retired_ring_capacity> retired_{};
    std::size_t retired_head_ = 0;
    std::size_t retired_size_ = 0;
};

// Bounded (pid, proc_starttime) cache for advisory OS peer-PID ancestry checks.
// Leaf mutex: never nested with TokenRegistry or mux::mutex.
class AncestryCache {
public:
    static constexpr std::size_t capacity = 256UZ;

    AncestryCache() = default;
    ~AncestryCache() = default;
    AncestryCache(const AncestryCache&) = delete;
    AncestryCache& operator=(const AncestryCache&) = delete;
    AncestryCache(AncestryCache&&) = delete;
    AncestryCache& operator=(AncestryCache&&) = delete;

    // Tri-state ancestry check: ok (descendant), detached (verified non-descendant), unavailable (no proc info).
    [[nodiscard]] AncestryStatus check_descendant(int peer_pid, int ancestor_pid);
    [[nodiscard]] bool is_descendant_of(int peer_pid, int ancestor_pid) {
        return check_descendant(peer_pid, ancestor_pid) == AncestryStatus::ok;
    }

#ifdef __linux__
private:
    struct Entry {
        int pid = -1;
        std::uint64_t starttime = 0;
        int ancestor_pid = -1;
        bool result = false;
        bool occupied = false;
    };

    std::mutex mutex_;
    std::array<Entry, capacity> entries_{};
    std::size_t next_slot_ = 0;
#endif
};

} // namespace shellstead
