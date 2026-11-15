#include "shellstead/creation_queue.hpp"
#include <condition_variable>
#include <deque>
#include <thread>

namespace shellstead {
struct CreationQueue::Impl {
    struct Task { std::function<Json()> work; std::promise<Json> completion; };
    mutable std::mutex mutex;
    std::mutex shutdown_mutex;
    std::condition_variable_any changed;
    const std::size_t limit;
    bool stopping = false;
    std::size_t active = 0;
    std::deque<Task> pending;
    std::vector<std::jthread> workers;
    Impl(std::size_t capacity, std::size_t count) : limit(capacity) {
        if (!limit || !count || count > 16) throw std::runtime_error("invalid creation capacity");
        try { for (std::size_t i = 0; i < count; ++i) workers.emplace_back([this](std::stop_token stop) { run(stop); }); }
        catch (...) { shutdown(); throw; }
    }
    void run(std::stop_token stop) {
        std::unique_lock lock(mutex);
        for (;;) {
            changed.wait(lock, stop, [this] { return stopping || !pending.empty(); });
            if (pending.empty()) return;
            auto task = std::move(pending.front()); pending.pop_front(); ++active;
            lock.unlock();
            Json result;
            try { result = task.work(); }
            catch (const std::exception& error) { result = failure(error.what()); }
            catch (...) { result = failure("creation failed"); }
            task.work = {}; // release captured owners outside both locks
            task.completion.set_value(std::move(result));
            lock.lock(); --active;
        }
    }
    void shutdown() noexcept {
        std::scoped_lock shutdown_lock(shutdown_mutex);
        { std::scoped_lock lock(mutex); stopping = true; }
        for (auto& worker : workers) worker.request_stop();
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
