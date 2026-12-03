#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>

namespace shellstead::test {

inline void require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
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

class TemporaryDirectory {
public:
    explicit TemporaryDirectory(std::string_view prefix = "shellstead-test-")
        : path(make_path(prefix)) {
        require(std::filesystem::create_directory(path), "create fixture directory");
        std::filesystem::permissions(path, std::filesystem::perms::owner_all);
    }
    ~TemporaryDirectory() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
    TemporaryDirectory(TemporaryDirectory&&) = delete;
    TemporaryDirectory& operator=(TemporaryDirectory&&) = delete;

    std::filesystem::path path;

private:
    [[nodiscard]] static std::filesystem::path make_path(std::string_view prefix) {
        static std::atomic<std::uint64_t> counter{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto seq = counter.fetch_add(1, std::memory_order_relaxed);
        return std::filesystem::temp_directory_path() /
               (std::string(prefix) + std::to_string(stamp) + '-' + std::to_string(seq));
    }
};

template <class Predicate>
inline void eventually(Predicate check, std::string_view message,
                       std::chrono::milliseconds timeout = std::chrono::seconds(5),
                       std::chrono::milliseconds step = std::chrono::milliseconds(5)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!check()) {
        require(std::chrono::steady_clock::now() < deadline, message);
        std::this_thread::sleep_for(step);
    }
}

class ScopedEnvVar {
public:
    ScopedEnvVar(std::string name, std::optional<std::string> value = std::nullopt)
        : name_(std::move(name)), previous_(read_env(name_)) {
        if (value.has_value()) {
            set(value->c_str());
        } else {
            clear();
        }
    }
    ~ScopedEnvVar() {
        if (previous_.has_value()) {
            set_unchecked(previous_->c_str());
        } else {
            clear_unchecked();
        }
    }
    ScopedEnvVar(const ScopedEnvVar&) = delete;
    ScopedEnvVar& operator=(const ScopedEnvVar&) = delete;
    ScopedEnvVar(ScopedEnvVar&&) = delete;
    ScopedEnvVar& operator=(ScopedEnvVar&&) = delete;

    void set(const char* value) const {
        if (!set_unchecked(value)) throw std::runtime_error("set environment variable: " + name_);
    }
    void clear() const {
        if (!clear_unchecked()) throw std::runtime_error("unset environment variable: " + name_);
    }

private:
    [[nodiscard]] static std::optional<std::string> read_env(const std::string& name) {
#ifdef _WIN32
        char* raw = nullptr;
        std::size_t size = 0;
        if (_dupenv_s(&raw, &size, name.c_str()) != 0 || raw == nullptr) return std::nullopt;
        std::string result(raw);
        std::free(raw);
        return result;
#else
        if (const char* raw = std::getenv(name.c_str())) return std::string(raw);
        return std::nullopt;
#endif
    }
    bool set_unchecked(const char* value) const noexcept {
#ifdef _WIN32
        return _putenv_s(name_.c_str(), value ? value : "") == 0;
#else
        return ::setenv(name_.c_str(), value ? value : "", 1) == 0;
#endif
    }
    bool clear_unchecked() const noexcept {
#ifdef _WIN32
        return _putenv_s(name_.c_str(), "") == 0;
#else
        return ::unsetenv(name_.c_str()) == 0;
#endif
    }

    std::string name_;
    std::optional<std::string> previous_;
};

} // namespace shellstead::test
