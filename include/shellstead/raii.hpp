#pragma once
#include <algorithm>
#include <chrono>
#include <memory>
#include <type_traits>
#include <utility>

namespace shellstead {

template <class Ptr, auto FreeFn>
struct CDeleter {
    using pointer = Ptr;
    void operator()(Ptr p) const noexcept {
        if (p != nullptr) FreeFn(p);
    }
};

template <class Ptr, auto FreeFn>
using UniqueCHandle = std::unique_ptr<std::remove_pointer_t<Ptr>, CDeleter<Ptr, FreeFn>>;

template <class Smart>
class OutPtrProxy {
public:
    using pointer = typename Smart::pointer;

    explicit OutPtrProxy(Smart& target) noexcept : target_(&target) {
        target_->reset();
    }
    ~OutPtrProxy() noexcept {
        if (raw_ != pointer{}) target_->reset(raw_);
    }
    OutPtrProxy(const OutPtrProxy&) = delete;
    OutPtrProxy& operator=(const OutPtrProxy&) = delete;
    OutPtrProxy(OutPtrProxy&&) = delete;
    OutPtrProxy& operator=(OutPtrProxy&&) = delete;

    operator pointer*() noexcept { return &raw_; }

private:
    Smart* target_;
    pointer raw_{};
};

template <class Smart>
[[nodiscard]] OutPtrProxy<Smart> out_ptr(Smart& target) noexcept {
    return OutPtrProxy<Smart>(target);
}

template <class F>
class ScopeExit {
public:
    explicit ScopeExit(F fn) noexcept(std::is_nothrow_move_constructible_v<F>) : fn_(std::move(fn)) {}
    ~ScopeExit() noexcept {
        if (active_) fn_();
    }
    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;
    ScopeExit(ScopeExit&&) = delete;
    ScopeExit& operator=(ScopeExit&&) = delete;
    void release() noexcept { active_ = false; }

private:
    F fn_;
    bool active_ = true;
};

class ScopedMaxDuration {
public:
    using Clock = std::chrono::steady_clock;

    explicit ScopedMaxDuration(double& target_ms,
                               Clock::time_point began = Clock::now()) noexcept
        : target_ms_(target_ms), began_(began) {}

    ~ScopedMaxDuration() noexcept {
        target_ms_ = std::max(
            target_ms_,
            std::chrono::duration<double, std::milli>(Clock::now() - began_).count());
    }

    ScopedMaxDuration(const ScopedMaxDuration&) = delete;
    ScopedMaxDuration& operator=(const ScopedMaxDuration&) = delete;
    ScopedMaxDuration(ScopedMaxDuration&&) = delete;
    ScopedMaxDuration& operator=(ScopedMaxDuration&&) = delete;

private:
    double& target_ms_;
    Clock::time_point began_;
};

} // namespace shellstead
