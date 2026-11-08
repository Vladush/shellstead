#pragma once
#include <nlohmann/json.hpp>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace shellstead {
using Json = nlohmann::json;
inline std::filesystem::path fs_path(std::string_view value) {
    return std::filesystem::path(std::u8string(value.begin(), value.end()));
}
inline std::string fs_string(const std::filesystem::path& path) {
    const auto value = path.u8string(); return {value.begin(), value.end()};
}
inline constexpr std::size_t request_limit = 1024 * 1024;
inline constexpr std::size_t response_limit = 64 * 1024 * 1024;
inline Json success(Json result = Json::object()) { return {{"ok", true}, {"result", std::move(result)}}; }
inline Json failure(std::string error) { return {{"ok", false}, {"error", std::move(error)}}; }
std::string random_hex(std::size_t bytes);
std::string uuid();
std::string environment_value(const char* key);
std::string default_socket();
void private_directory(const std::string& path);
void write_private_file(const std::string& path, const std::string& contents);
std::string read_token(const std::string& path);

// Wire model: {cmd,target?,args?}, {ok,result?,error?}. Do not flatten args/result.
// Pinned to umputun/agterm 71a9483fd6b4cec0039241f995e1cf659f7849a7.
class EventRingBuffer {
public:
    static constexpr std::size_t capacity = 4096;
    explicit EventRingBuffer(std::string run = uuid()) : run_(std::move(run)) {}
    void publish(std::string kind, const std::string& session, Json payload = Json::object()) {
        std::lock_guard lock(mutex_);
        const auto seq = ++head_;
        Json event = {{"seq", seq}, {"ts", std::chrono::duration<double>(
            std::chrono::system_clock::now().time_since_epoch()).count()},
            {"kind", std::move(kind)}, {"payload", std::move(payload)}};
        if (!session.empty()) event["session"] = session;
        ring_[(seq - 1) % capacity] = std::move(event);
    }
    Json read(const std::optional<std::pair<std::string, std::uint64_t>>& cursor,
              const std::set<std::string>& kinds = {}, std::size_t limit = 100) const {
        std::lock_guard lock(mutex_);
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
            const auto& event = ring_[(seq - 1) % capacity];
            if (!kinds.empty() && !kinds.contains(event.at("kind").get<std::string>())) continue;
            batch["items"].push_back(event);
            if (batch["items"].size() == limit) { batch["next"] = seq; break; }
        }
        return success({{"events", std::move(batch)}});
    }
private:
    mutable std::mutex mutex_;
    std::string run_;
    std::uint64_t head_ = 0;
    std::array<Json, capacity> ring_;
};
}
