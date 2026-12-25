#pragma once
#include "shellstead/protocol.hpp"
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace shellstead {

enum class HookStdinMode : std::uint8_t {
    json,
    none,
};

struct HookRule {
    std::string kind;
    std::uint32_t kind_mask = 0;
    std::vector<std::string> argv;
    int timeout_ms = 5000;
    int debounce_ms = 0;
    HookStdinMode stdin_mode = HookStdinMode::json;
};

struct HookEvent {
    std::string run;
    std::uint64_t seq = 0;
    std::uint64_t count = 1;
    std::string kind;
    std::string session;
    Json payload;
};

struct HookStats {
    std::uint64_t executed = 0;
    std::uint64_t timed_out = 0;
    std::uint64_t failed = 0;
    std::uint64_t coalesced = 0;
    std::uint64_t dropped = 0;
};

// Maps an event kind name (or "*") to its bitmask for O(1) short-circuit checks.
[[nodiscard]] std::uint32_t hook_event_kind_mask(std::string_view kind) noexcept;

// Parses hooks.conf text ("on <kind> [timeout=ms] [stdin=json|none] [debounce=ms] <argv...>").
// Never invokes a shell; performs quote-aware argv tokenization and rejects NUL/control bytes.
[[nodiscard]] std::vector<HookRule> parse_hooks_conf(std::string_view content);

// Cross-platform asynchronous daemon hook runner.
// Lock hierarchy: strict leaf mutex (never acquires mux::mutex or TokenRegistry).
// O(1) atomic bitmask short-circuit before taking any lock when no hook subscribes.
class HookRunner {
public:
    static constexpr std::size_t max_queue_size = 256UZ;

    HookRunner() = default;
    ~HookRunner() noexcept;
    HookRunner(const HookRunner&) = delete;
    HookRunner& operator=(const HookRunner&) = delete;
    HookRunner(HookRunner&&) = delete;
    HookRunner& operator=(HookRunner&&) = delete;

    // Configures environment metadata pinned into child hook processes. The
    // token file is the one of the daemon; without it a hook that calls
    // shellsteadctl has no token when the endpoint is a TCP one.
    void configure_environment(std::string socket_endpoint, std::string state_dir, std::string token_file = {});

    // Loads rules from a hooks.conf file (silently returns false if file does not exist).
    // Rejects symlinks or group/world-writable files on POSIX.
    bool load_file(const std::filesystem::path& path);

    // Replaces active hook rules directly (starts worker thread if rules are non-empty).
    void set_rules(std::vector<HookRule> rules);

    // Enqueues an event if any active rule subscribes to its kind.
    // O(1) atomic fast-path when unsubscribed; bounded-256 queue with wake-kind coalescing.
    void enqueue(const Json& event, std::string_view run_id);

    // Stops the worker, terminates any running hook process group, and joins.
    void shutdown() noexcept;

    [[nodiscard]] HookStats stats() const;
    [[nodiscard]] std::size_t rule_count() const noexcept;
    [[nodiscard]] bool has_hooks() const noexcept {
        return subscribed_mask_.load(std::memory_order_acquire) != 0U;
    }

private:
    struct DebouncedItem {
        std::size_t rule_index = 0;
        HookEvent event;
        std::chrono::steady_clock::time_point due_at;
    };

    void ensure_worker_locked();
    void worker_loop(std::stop_token stop);
    void run_rule(const HookRule& rule, const HookEvent& event, std::stop_token stop);

    mutable std::mutex mutex_;
    std::condition_variable_any cv_;
    std::atomic<std::uint32_t> subscribed_mask_{0U};
    std::atomic<std::size_t> rule_count_{0UZ};
    std::vector<HookRule> rules_;
    std::deque<HookEvent> queue_;
    std::vector<DebouncedItem> debounced_;
    std::string socket_endpoint_;
    std::string state_dir_;
    std::string token_file_;
    HookStats stats_{};
    bool stopping_ = false;
    std::jthread worker_;
};

} // namespace shellstead
