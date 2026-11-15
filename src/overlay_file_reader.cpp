#include "shellstead/overlay_file_reader.hpp"
#include "shellstead/overlay_text.hpp"
#include <condition_variable>
#include <deque>
#include <thread>

namespace shellstead {
struct OverlayFileReader::Impl {
    struct Request {
        Completion result;
        std::filesystem::path path;
        std::optional<int> tail;
    };
    mutable std::mutex mutex;
    std::mutex shutdown_mutex;
    std::condition_variable changed;
    BeforeRead before_read;
    const std::size_t limit;
    std::size_t active = 0;
    bool stopping = false;
    std::deque<Request> pending;
    std::vector<Completion> completed;
    std::vector<std::jthread> workers;
    Impl(BeforeRead hook, std::size_t capacity, std::size_t count)
        : before_read(std::move(hook)), limit(capacity) {
        if (!limit || !count || count > 16) throw std::runtime_error("invalid file reader capacity");
        try {
            for (std::size_t i = 0; i < count; ++i) workers.emplace_back([this] { run(); });
        } catch (...) { shutdown(); throw; }
    }
    void run() {
        std::unique_lock lock(mutex);
        for (;;) {
            changed.wait(lock, [this] { return stopping || !pending.empty(); });
            if (pending.empty()) return;
            auto request = std::move(pending.front()); pending.pop_front(); ++active;
            lock.unlock();
            if (!request.result.ticket->load()) {
                try {
                    if (before_read) before_read(request.path);
                    if (!request.result.ticket->load())
                        request.result.content = read_overlay_text(request.path, request.tail);
                } catch (const std::exception& error) { request.result.error = error.what(); }
                catch (...) { request.result.error = "overlay file read failed"; }
            }
            lock.lock(); --active;
            completed.push_back(std::move(request.result));
        }
    }
    void shutdown() noexcept {
        std::scoped_lock shutdown_lock(shutdown_mutex);
        {
            std::scoped_lock lock(mutex); stopping = true;
            for (auto& request : pending) request.result.ticket->store(true);
        }
        changed.notify_all();
        // Never invoked while holding the model mutex. Active filesystem calls
        // must return before their worker can be joined; there is no hard bound.
        for (auto& worker : workers) if (worker.joinable()) worker.join();
    }
};
OverlayFileReader::OverlayFileReader(BeforeRead hook, std::size_t limit, std::size_t workers)
    : impl_(std::make_unique<Impl>(std::move(hook), limit, workers)) {}
OverlayFileReader::~OverlayFileReader() { shutdown(); }
OverlayFileReader::Ticket OverlayFileReader::submit(std::string job, std::uint64_t generation,
    std::filesystem::path path, std::optional<int> tail) {
    std::scoped_lock lock(impl_->mutex);
    if (impl_->stopping || impl_->pending.size() + impl_->active + impl_->completed.size() >= impl_->limit) return {};
    auto ticket = std::make_shared<std::atomic<bool>>(false);
    impl_->pending.push_back({{std::move(job), generation, ticket, {}, {}}, std::move(path), tail});
    impl_->changed.notify_one();
    return ticket;
}
std::vector<OverlayFileReader::Completion> OverlayFileReader::take_completed() {
    std::scoped_lock lock(impl_->mutex);
    std::vector<Completion> result; result.swap(impl_->completed); return result;
}
void OverlayFileReader::shutdown() noexcept { impl_->shutdown(); }
Json OverlayFileReader::status() const {
    std::scoped_lock lock(impl_->mutex);
    return {{"limit", impl_->limit}, {"queued", impl_->pending.size()}, {"active", impl_->active},
        {"completed", impl_->completed.size()},
        {"outstanding", impl_->pending.size() + impl_->active + impl_->completed.size()}, {"stopping", impl_->stopping}};
}
}
