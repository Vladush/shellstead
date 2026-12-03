#pragma once
#include <csignal>

namespace shellstead {

namespace detail {
inline volatile std::sig_atomic_t& termination_flag() noexcept {
    static volatile std::sig_atomic_t flag = 0;
    return flag;
}

inline void handle_termination_signal(int) noexcept {
    termination_flag() = 1;
}
} // namespace detail

inline void install_termination_handlers() noexcept {
    std::signal(SIGINT, detail::handle_termination_signal);
    std::signal(SIGTERM, detail::handle_termination_signal);
}

[[nodiscard]] inline bool termination_requested() noexcept {
    return detail::termination_flag() != 0;
}

} // namespace shellstead
