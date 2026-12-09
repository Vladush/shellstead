#include "shellstead/pane_operations.hpp"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <ranges>
#include <thread>

namespace shellstead {
namespace {
Json safe_failure(const char* msg, const char* fallback) noexcept {
    try { return failure(msg && *msg ? msg : fallback); } catch (...) {}
    try { return failure(fallback); } catch (...) {}
    return Json{};
}
} // namespace
struct PaneOperations::Impl {
    struct Wake { std::mutex mutex; std::condition_variable changed; };
    struct Task {
        std::vector<std::string> keys;
        std::function<Json()> work;
        std::shared_ptr<std::atomic<bool>> cancelled;
        std::promise<Json> completion;
    };
    std::mutex shutdown_mutex;
    std::shared_ptr<Wake> wake = std::make_shared<Wake>();
    const std::size_t limit;
    bool stopping = false;
    std::size_t active = 0;
    std::set<std::string> active_keys;
    std::deque<Task> pending;
    std::vector<std::jthread> workers;
    Impl(std::size_t capacity, std::size_t count) : limit(capacity) {
        if (!limit || !count || count > 16) throw std::runtime_error("invalid pane operation capacity");
        try { for (std::size_t i = 0; i < count; ++i) workers.emplace_back([this] { run(); }); }
        catch (...) { shutdown(); throw; }
    }
    auto eligible() {
        auto blocked = active_keys;
        for (auto it = pending.begin(); it != pending.end(); ++it) {
            if (stopping || it->cancelled->load()) return it;
            if (std::ranges::none_of(it->keys, [&](const auto& key) { return blocked.contains(key); })) return it;
            // An older multi-pane operation reserves its position on every key,
            // including those not currently active, so newer mutations cannot pass it.
            blocked.insert(it->keys.begin(), it->keys.end());
        }
        return pending.end();
    }
    void run() {
        std::unique_lock lock(wake->mutex);
        for (;;) {
            wake->changed.wait(lock, [this] { return (stopping && pending.empty()) || eligible() != pending.end(); });
            if (pending.empty()) return;
            auto it = eligible();
            auto task = std::move(*it); pending.erase(it);
            const bool execute = !stopping && !task.cancelled->load();
            if (execute) active_keys.insert(task.keys.begin(), task.keys.end());
            ++active;
            lock.unlock();
            Json result = failure("pane operation cancelled");
            if (execute) {
                try { result = task.work(); }
                catch (const std::exception& error) { result = safe_failure(error.what(), "pane operation failed"); }
                catch (...) { result = safe_failure(nullptr, "pane operation failed"); }
            }
            task.work = {}; // release leases outside the queue/model locks
            lock.lock();
            if (execute) for (const auto& key : task.keys) active_keys.erase(key);
            --active;
            wake->changed.notify_all();
            lock.unlock();
            task.completion.set_value(std::move(result));
            lock.lock();
        }
    }
    void shutdown() noexcept {
        std::scoped_lock shutdown_lock(shutdown_mutex);
        { std::scoped_lock lock(wake->mutex); stopping = true; }
        wake->changed.notify_all();
        for (auto& worker : workers) if (worker.joinable()) worker.join();
    }
};
PaneOperations::PaneOperations(std::size_t limit, std::size_t workers) : impl_(std::make_unique<Impl>(limit, workers)) {}
PaneOperations::~PaneOperations() { shutdown(); }
ControlReply PaneOperations::submit(std::vector<std::string> keys, std::function<Json()> work, bool cancel_on_disconnect) {
    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    Impl::Task task{std::move(keys), std::move(work), cancelled, {}};
    auto future = task.completion.get_future().share();
    {
        std::scoped_lock lock(impl_->wake->mutex);
        if (impl_->stopping) throw std::runtime_error("pane operations are stopping");
        if (impl_->pending.size() + impl_->active >= impl_->limit) throw std::runtime_error("pane operation capacity reached");
        impl_->pending.push_back(std::move(task));
    }
    impl_->wake->changed.notify_all();
    return ControlReply(std::move(future), cancel_on_disconnect
        ? std::function<void()>([cancelled, wake = impl_->wake] { { std::scoped_lock lock(wake->mutex); cancelled->store(true); } wake->changed.notify_all(); })
        : std::function<void()>{});
}
void PaneOperations::shutdown() noexcept { impl_->shutdown(); }
Json PaneOperations::status() const {
    std::scoped_lock lock(impl_->wake->mutex);
    return {{"limit", impl_->limit}, {"queued", impl_->pending.size()}, {"active", impl_->active},
        {"outstanding", impl_->pending.size() + impl_->active}, {"stopping", impl_->stopping}};
}
}
