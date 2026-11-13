#pragma once
#include "shellstead/protocol.hpp"
#include <functional>
#include <future>
#include <memory>

namespace shellstead {
// Bounded runtime creation work. The coordinator reserves model capacity before
// admission and supplies execute/commit/rollback as one task. Every accepted task
// runs, including during shutdown, so cancelled reservations always get settled.
// Tasks may briefly acquire the model lock to commit, but never wait for this
// queue or another creation task while holding it.
class CreationQueue {
public:
    explicit CreationQueue(std::size_t limit = 16, std::size_t workers = 2);
    ~CreationQueue();
    CreationQueue(const CreationQueue&) = delete;
    CreationQueue& operator=(const CreationQueue&) = delete;
    CreationQueue(CreationQueue&&) = delete;
    CreationQueue& operator=(CreationQueue&&) = delete;
    [[nodiscard]] std::shared_future<Json> submit(std::function<Json()> work);
    void shutdown() noexcept; // stop admission, drain reservations, join
    [[nodiscard]] Json status() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
