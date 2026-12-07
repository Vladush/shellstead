#include "shellstead/overlay_file_reader.hpp"
#include "shellstead/overlay_text.hpp"
#include <condition_variable>
#include <deque>
#include <thread>

namespace shellstead {
namespace {
void assign_error_noexcept(std::string& dst, const char* msg) noexcept {
    try {
        dst = (msg && *msg) ? msg : "overlay error";
    } catch (...) {
        try { dst = "overlay error"; } catch (...) {}
    }
}
} // namespace

struct OverlayFileReader::Impl {
    struct Request {
        Completion result;
        std::filesystem::path path;
        std::optional<int> tail;
        bool follow_symlinks = true;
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
                    if (contains_nul(fs_string(request.path))) {
                        throw std::runtime_error("overlay path must not contain NUL bytes");
                    }
                    if (before_read) before_read(request.path);
                    if (!request.result.ticket->load()) {
                        auto target = request.path;
                        if (request.follow_symlinks) {
                            std::error_code ec;
                            const auto sym = std::filesystem::symlink_status(target, ec);
                            if (ec) throw std::runtime_error("overlay file cannot be opened");
                            if (sym.type() == std::filesystem::file_type::symlink) {
                                auto canonical = std::filesystem::canonical(target, ec);
                                if (ec) throw std::runtime_error("overlay file cannot be opened");
                                target = std::move(canonical);
                                request.result.resolved_path = target;
                            }
                        }
                        request.result.content = read_overlay_text(target, request.tail, false);
                    }
                } catch (const std::exception& error) {
                    assign_error_noexcept(request.result.error, error.what());
                } catch (...) {
                    assign_error_noexcept(request.result.error, "overlay file read failed");
                }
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
    std::filesystem::path path, std::optional<int> tail, bool follow_symlinks) {
    if (contains_nul(fs_string(path))) throw std::runtime_error("overlay path must not contain NUL bytes");
    std::scoped_lock lock(impl_->mutex);
    if (impl_->stopping || impl_->pending.size() + impl_->active + impl_->completed.size() >= impl_->limit) return {};
    auto ticket = std::make_shared<std::atomic<bool>>(false);
    impl_->pending.push_back({{std::move(job), generation, ticket, {}, {}, {}}, std::move(path), tail, follow_symlinks});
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
