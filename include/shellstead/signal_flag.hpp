#pragma once
#include <atomic>
#include <csignal>
#include <tuple>

namespace shellstead {

namespace detail {
inline std::atomic<bool>& termination_flag() noexcept {
    static std::atomic<bool> flag{false};
    static_assert(std::atomic<bool>::is_always_lock_free);
    return flag;
}

inline void handle_termination_signal(int) noexcept {
    termination_flag().store(true, std::memory_order_relaxed);
}
} // namespace detail

inline void install_termination_handlers() noexcept {
    std::ignore = detail::termination_flag().load(std::memory_order_relaxed);
#ifdef _WIN32
    std::signal(SIGINT, detail::handle_termination_signal);
    std::signal(SIGTERM, detail::handle_termination_signal);
#else
    struct sigaction action{};
    action.sa_handler = detail::handle_termination_signal;
    sigemptyset(&action.sa_mask);
    ::sigaction(SIGINT, &action, nullptr);
    ::sigaction(SIGTERM, &action, nullptr);
#endif
}

[[nodiscard]] inline bool termination_requested() noexcept {
    return detail::termination_flag().load(std::memory_order_relaxed);
}

} // namespace shellstead
