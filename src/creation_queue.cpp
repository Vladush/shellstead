#include "shellstead/creation_queue.hpp"
#include <condition_variable>
#include <deque>
#include <thread>

namespace shellstead {
namespace {
Json safe_failure(const char* msg, const char* fallback) noexcept {
    try { return failure(msg && *msg ? msg : fallback); } catch (...) {}
    try { return failure(fallback); } catch (...) {}
    return Json{};
}
} // namespace
struct CreationQueue::Impl {
    struct Task { std::function<Json()> work; std::promise<Json> completion; };
    mutable std::mutex mutex;
    std::mutex shutdown_mutex;
    std::condition_variable changed;
    const std::size_t limit;
    bool stopping = false;
    std::size_t active = 0;
    std::deque<Task> pending;
    std::vector<std::jthread> workers;
    Impl(std::size_t capacity, std::size_t count) : limit(capacity) {
        if (!limit || !count || count > 16) throw std::runtime_error("invalid creation capacity");
        try { for (std::size_t i = 0; i < count; ++i) workers.emplace_back([this] { run(); }); }
        catch (...) { shutdown(); throw; }
    }
    void run() {
        std::unique_lock lock(mutex);
        for (;;) {
            changed.wait(lock, [this] { return stopping || !pending.empty(); });
            if (pending.empty()) return;
            auto task = std::move(pending.front()); pending.pop_front(); ++active;
            lock.unlock();
            Json result;
            try { result = task.work(); }
            catch (const std::exception& error) { result = safe_failure(error.what(), "creation failed"); }
            catch (...) { result = safe_failure(nullptr, "creation failed"); }
            task.work = {}; // release captured owners outside both locks
            lock.lock();
            --active;
            lock.unlock();
            task.completion.set_value(std::move(result));
            lock.lock();
        }
    }
    void shutdown() noexcept {
        std::scoped_lock shutdown_lock(shutdown_mutex);
        { std::scoped_lock lock(mutex); stopping = true; }
        changed.notify_all();
        for (auto& worker : workers) if (worker.joinable()) worker.join();
    }
};
CreationQueue::CreationQueue(std::size_t limit, std::size_t workers) : impl_(std::make_unique<Impl>(limit, workers)) {}
CreationQueue::~CreationQueue() { shutdown(); }
std::shared_future<Json> CreationQueue::submit(std::function<Json()> work) {
    Impl::Task task{std::move(work), {}};
    auto future = task.completion.get_future().share();
    {
        std::scoped_lock lock(impl_->mutex);
        if (impl_->stopping) throw std::runtime_error("creation queue is stopping");
        if (impl_->pending.size() + impl_->active >= impl_->limit) throw std::runtime_error("creation capacity reached");
        impl_->pending.push_back(std::move(task));
    }
    impl_->changed.notify_one(); return future;
}
void CreationQueue::shutdown() noexcept { impl_->shutdown(); }
Json CreationQueue::status() const {
    std::scoped_lock lock(impl_->mutex);
    return {{"limit", impl_->limit}, {"queued", impl_->pending.size()}, {"active", impl_->active},
        {"outstanding", impl_->pending.size() + impl_->active}, {"stopping", impl_->stopping}};
}
}
