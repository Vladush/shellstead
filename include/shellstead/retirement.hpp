#pragma once
#include "shellstead/protocol.hpp"
#include <functional>
#include <future>
#include <memory>

namespace shellstead {
// Admission covers both live objects and queued cleanup. Every admitted owner
// may enqueue exactly one retirement; teardown never needs a second admission.
// Owners must be released before this service is destroyed. Cleanup functions
// must not throw and must not call back into the model.
class RetirementQueue {
public:
    explicit RetirementQueue(std::size_t limit = 512, std::size_t workers = 4);
    ~RetirementQueue();
    RetirementQueue(const RetirementQueue&) = delete;
    RetirementQueue& operator=(const RetirementQueue&) = delete;
    RetirementQueue(RetirementQueue&&) = delete;
    RetirementQueue& operator=(RetirementQueue&&) = delete;
    [[nodiscard]] std::shared_ptr<void> reserve();
    void retire(std::function<void()> cleanup, std::shared_ptr<std::promise<void>> completion);
    [[nodiscard]] std::uint64_t checkpoint() const;
    // A successful close reply is delivered only after all retirements up to
    // this sequence finish, including out-of-order worker completion.
    [[nodiscard]] std::shared_future<Json> after(std::uint64_t sequence, Json response);
    // Fences detached owners even when operation leases delay their final release
    // and no cleanup has been enqueued yet. Futures must belong to this queue.
    [[nodiscard]] std::shared_future<Json> after(std::vector<std::shared_future<void>> owners, Json response);
    void drain();
    void shutdown() noexcept;
    [[nodiscard]] Json status() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
