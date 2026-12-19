#pragma once
#include <array>
#include <charconv>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <istream>
#include <limits>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace shellstead {
#ifndef _WIN32
class UniqueFd {
public:
    UniqueFd() noexcept = default;
    explicit UniqueFd(int fd) noexcept : fd_(fd) {}
    ~UniqueFd() noexcept { reset(); }
    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;
    UniqueFd(UniqueFd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    UniqueFd& operator=(UniqueFd&& other) noexcept {
        if (this != &other) reset(std::exchange(other.fd_, -1));
        return *this;
    }
    [[nodiscard]] int get() const noexcept { return fd_; }
    [[nodiscard]] explicit operator bool() const noexcept { return fd_ >= 0; }
    [[nodiscard]] int release() noexcept { return std::exchange(fd_, -1); }
    void reset(int fd = -1) noexcept {
        if (fd_ == fd) return;
        if (fd_ >= 0) ::close(fd_);
        fd_ = fd;
    }
private:
    int fd_ = -1;
};
#endif
using Json = nlohmann::json;
inline std::filesystem::path fs_path(std::string_view value) {
    return std::filesystem::path(std::u8string(value.begin(), value.end()));
}
inline std::string fs_string(const std::filesystem::path& path) {
    const auto value = path.u8string(); return {value.begin(), value.end()};
}
inline constexpr std::size_t request_limit = 1024UZ * 1024UZ;
inline constexpr std::size_t response_limit = 64UZ * 1024UZ * 1024UZ;
inline constexpr std::size_t max_persisted_string_length = 65536UZ;
inline constexpr int max_json_depth = 64;

[[nodiscard]] inline bool contains_nul(std::string_view text) noexcept {
    return text.find('\0') != std::string_view::npos;
}

[[nodiscard]] inline bool contains_control_chars(std::string_view value) noexcept {
    for (std::size_t i = 0; i < value.size(); ++i) {
        const auto c = static_cast<unsigned char>(value[i]);
        if (c < 0x20U || c == 0x7fU) return true;
        if (c == 0xc2U && i + 1 < value.size()) {
            const auto next = static_cast<unsigned char>(value[i + 1]);
            if (next >= 0x80U && next <= 0x9fU) return true;
        }
    }
    return false;
}

[[nodiscard]] inline Json parse_json_bounded(std::string_view input, int max_depth = max_json_depth) {
    auto callback = [max_depth](int depth, Json::parse_event_t, Json&) -> bool {
        if (depth > max_depth) throw std::runtime_error("JSON nesting depth exceeded");
        return true;
    };
    return Json::parse(input.begin(), input.end(), callback);
}

[[nodiscard]] inline std::string read_bounded_stream(std::istream& in, std::size_t limit) {
    std::string out;
    std::array<char, 8192> chunk{};
    while (in) {
        in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const auto count = static_cast<std::size_t>(in.gcount());
        if (count > limit - out.size()) throw std::runtime_error("input exceeds maximum size");
        out.append(chunk.data(), count);
    }
    if (!in.eof()) throw std::runtime_error("failed reading input stream");
    return out;
}

[[nodiscard]] std::string redact_secrets(std::string_view text);

inline Json success(Json result = Json::object()) { return {{"ok", true}, {"result", std::move(result)}}; }
inline Json failure(std::string error, std::string_view code = {}) {
    Json reply = {{"ok", false}, {"error", redact_secrets(error)}};
    if (!code.empty()) reply["code"] = std::string(code);
    return reply;
}
std::string random_hex(std::size_t bytes);
std::string uuid();
std::string environment_value(const char* key);
std::string default_socket();
// Client-side discovery: prefer an explicit SHELLSTEAD_SOCKET, then an existing
// AF_UNIX endpoint, then the daemon's private <socket>.ready.json TCP metadata.
// The result is never used to bind a server.
[[nodiscard]] std::string default_client_endpoint();
// Token file paired with default_client_endpoint(): SHELLSTEAD_TOKEN_FILE wins,
// otherwise the private shellstead.token beside the default state endpoint.
// Returns an empty string when no deterministic token file exists.
[[nodiscard]] std::string default_token_path();
void private_directory(std::string_view path);
void write_private_file(std::string_view path, std::string_view contents);
[[nodiscard]] bool is_loopback_tcp_endpoint(std::string_view endpoint) noexcept;
[[nodiscard]] std::string read_ready_endpoint(std::string_view ready_file, bool require_loopback_tcp = true);
[[nodiscard]] std::string read_private_file_line(std::string_view path, std::string_view error_message);
[[nodiscard]] std::string read_token(std::string_view path);
[[nodiscard]] int current_process_id();
void secure_zero(std::span<std::byte> bytes) noexcept;

// Wire model: {cmd,target?,args?}, {ok,result?,error?}. Do not flatten args/result.
class EventRingBuffer {
public:
    static constexpr std::size_t capacity = 4096;
    using Observer = std::function<void(const Json&, std::string_view)>;
    explicit EventRingBuffer(std::string run = uuid()) : run_(std::move(run)) {}
    [[nodiscard]] const std::string& run() const noexcept { return run_; }
    void set_observer(Observer observer) {
        std::scoped_lock lock(mutex_);
        observer_ = std::move(observer);
    }
    void publish(std::string kind, std::string_view session, Json payload = Json::object()) {
        Json published;
        Observer observer;
        {
            std::scoped_lock lock(mutex_);
            const auto seq = head_ + 1;
            Json event = {{"seq", seq}, {"ts", std::chrono::duration<double>(
                std::chrono::system_clock::now().time_since_epoch()).count()},
                {"kind", std::move(kind)}, {"payload", std::move(payload)}};
            if (!session.empty()) event["session"] = session;
            if (observer_) {
                published = event;
                observer = observer_;
            }
            ring_.at((seq - 1) % capacity) = std::move(event);
            head_ = seq;
        }
        if (observer) {
            try { observer(published, run_); } catch (...) {}
        }
    }
    [[nodiscard]] Json read(const std::optional<std::pair<std::string, std::uint64_t>>& cursor,
              const std::set<std::string, std::less<>>& kinds = {}, std::size_t limit = 100) const {
        std::scoped_lock lock(mutex_);
        Json batch = {{"run", run_}, {"next", head_}, {"items", Json::array()}};
        auto error = [&](const char* message) {
            Json result = failure(message); result["result"] = {{"events", batch}}; return result;
        };
        if (limit < 1 || limit > 1000) return failure("event limit must be between 1 and 1000");
        if (!cursor) return success({{"events", batch}});
        if (cursor->first != run_) return error("event run changed");
        if (cursor->second > head_) return error("event cursor is ahead of the current sequence");
        if (head_ > capacity && cursor->second < head_ - capacity) return error("event cursor expired");
        for (auto seq = cursor->second; seq < head_;) {
            ++seq;
            const auto& event = ring_.at((seq - 1) % capacity);
            if (!kinds.empty() && !kinds.contains(event.at("kind").get_ref<const std::string&>())) continue;
            batch["items"].push_back(event);
            if (batch["items"].size() == limit) { batch["next"] = seq; break; }
        }
        return success({{"events", std::move(batch)}});
    }
private:
    mutable std::mutex mutex_;
    std::string run_;
    std::uint64_t head_ = 0;
    std::array<Json, capacity> ring_{};
    Observer observer_;
};

template <std::unsigned_integral UInt>
[[nodiscard]] constexpr bool parse_uint(std::string_view text, UInt& value) noexcept {
    if (text.empty()) return false;
    const auto* const begin = std::to_address(text.begin());
    const auto* const end = std::to_address(text.end());
    const auto [ptr, ec] = std::from_chars(begin, end, value);
    return ec == std::errc{} && ptr == end;
}
}
