#pragma once
#include "shellstead/protocol.hpp"
#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>

namespace shellstead {
// File workers own copied requests only; completions are applied by the model.
// Capacity includes queued, active and unread completions. Cancellation prevents
// queued reads and publication, but cannot interrupt an active filesystem call.
class OverlayFileReader {
public:
    using Ticket = std::shared_ptr<std::atomic<bool>>;
    using BeforeRead = std::function<void(const std::filesystem::path&)>;
    struct Completion {
        std::string job;
        std::uint64_t generation;
        Ticket ticket;
        std::string content, error;
        std::filesystem::path resolved_path;
    };
    explicit OverlayFileReader(BeforeRead before_read = {}, std::size_t limit = 8, std::size_t workers = 2);
    ~OverlayFileReader();
    OverlayFileReader(const OverlayFileReader&) = delete;
    OverlayFileReader& operator=(const OverlayFileReader&) = delete;
    OverlayFileReader(OverlayFileReader&&) = delete;
    OverlayFileReader& operator=(OverlayFileReader&&) = delete;
    // Null means admission is full or shutdown has begun. No queued owner is
    // abandoned: cancelled active requests still occupy capacity until drained.
    [[nodiscard]] Ticket submit(std::string job, std::uint64_t generation,
                                std::filesystem::path path, std::optional<int> tail,
                                bool follow_symlinks = true);
    [[nodiscard]] std::vector<Completion> take_completed();
    void shutdown() noexcept;
    [[nodiscard]] Json status() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
