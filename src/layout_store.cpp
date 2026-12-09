#include "shellstead/layout_store.hpp"
#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <thread>

namespace shellstead {
namespace {
using Clock = std::chrono::steady_clock;
std::shared_future<Json> ready(Json result) {
    std::promise<Json> promise;
    promise.set_value(std::move(result));
    return promise.get_future().share();
}
void assign_error_noexcept(std::string& dst, std::string_view prefix, const char* msg) noexcept {
    try {
        dst = std::string(prefix) + (msg && *msg ? msg : "unknown error");
    } catch (...) {
        try { dst = "failed"; } catch (...) {}
    }
}
}

struct LayoutStore::Impl {
    enum class Kind : std::uint8_t { save, clear };
    struct Completion {
        std::promise<Json> promise;
        std::shared_future<Json> future = promise.get_future().share();
        bool settled = false;
        void settle(Json result) {
            if (!settled) { promise.set_value(std::move(result)); settled = true; }
        }
    };
    struct Operation {
        Kind kind;
        Json layout;
        std::uint64_t generation;
        std::size_t attempts = 0;
        Clock::time_point due = Clock::now();
        std::shared_ptr<Completion> completion = std::make_shared<Completion>();
    };

    std::string path;
    Options options;
    mutable std::mutex mutex;
    std::mutex shutdown_mutex;
    std::condition_variable changed;
    // At most one clear barrier and one latest save, plus the active operation.
    std::deque<std::shared_ptr<Operation>> pending;
    std::shared_ptr<Operation> active;
    bool stopping = false, stopped = false, drain = false, dirty = false;
    std::uint64_t generation = 0, saved_generation = 0, completed_generation = 0;
    std::string last_error;
    std::jthread worker;

    Impl(std::string value, Options config) : path(std::move(value)), options(std::move(config)) {
        if (!options.writer) {
            options.writer = write_private_file;
            if (!path.empty()) {
                std::error_code ec;
                const auto abs = std::filesystem::absolute(fs_path(path), ec);
                if (!ec) path = fs_string(abs.lexically_normal());
            }
        }
        if (!options.remover) options.remover = [](const std::string& file) {
            std::error_code ec;
            std::filesystem::remove(fs_path(file), ec);
            if (ec) throw std::runtime_error("cannot remove layout file: " + ec.message());
        };
        options.retry_initial = std::max(options.retry_initial, std::chrono::milliseconds(1));
        options.retry_max = std::max(options.retry_max, options.retry_initial);
        worker = std::jthread([this] { run(); });
    }

    Json outcome(const Operation& operation, const std::string& error = {}) const {
        Json details = {{"generation", operation.generation}, {"path", path},
            {"operation", operation.kind == Kind::save ? "save" : "clear"}};
        if (error.empty()) return success(std::move(details));
        auto result = failure(error); result["result"] = std::move(details); return result;
    }

    std::chrono::milliseconds backoff(std::size_t attempts) const {
        auto delay = options.retry_initial;
        for (std::size_t i = 1; i < attempts && delay < options.retry_max; ++i) {
            // Avoid duration overflow even when a test supplies a very large cap.
            delay = delay > options.retry_max / 2 ? options.retry_max : delay * 2;
        }
        return delay;
    }

    void cancel_pending(const std::string& reason) {
        for (auto& operation : pending) operation->completion->settle(outcome(*operation, reason));
        pending.clear();
    }

    std::shared_future<Json> submit(Json layout) {
        std::scoped_lock lock(mutex);
        if (path.empty()) return ready(failure("layout persistence is not configured"));
        if (stopping) return ready(failure("layout persistence is stopped"));
        ++generation; dirty = true;
        std::shared_ptr<Operation> operation;
        if (!pending.empty() && pending.back()->kind == Kind::save && !pending.back()->completion->settled) {
            operation = pending.back();
            operation->layout = std::move(layout); operation->generation = generation;
            operation->attempts = 0; operation->due = Clock::now();
        } else {
            // A failed save's old future must remain failed for its caller.
            if (!pending.empty() && pending.back()->kind == Kind::save) pending.pop_back();
            operation = std::make_shared<Operation>(Operation{Kind::save, std::move(layout), generation});
            pending.push_back(operation);
        }
        // A prior clear remains ordered first, without making this new save wait
        // through the remainder of an old retry delay.
        pending.front()->due = Clock::now();
        changed.notify_one();
        return operation->completion->future;
    }

    std::shared_future<Json> clear() {
        std::scoped_lock lock(mutex);
        if (path.empty()) return ready(failure("layout persistence is not configured"));
        if (stopping) return ready(failure("layout persistence is stopped"));
        cancel_pending("layout operation superseded by clear");
        ++generation; dirty = true;
        auto operation = std::make_shared<Operation>(Operation{Kind::clear, Json{}, generation});
        pending.push_back(operation); changed.notify_one();
        return operation->completion->future;
    }

    std::shared_future<Json> flush() {
        std::scoped_lock lock(mutex);
        if (path.empty()) return ready(failure("layout persistence is not configured"));
        if (stopping) return ready(failure("layout persistence is stopped"));
        if (!pending.empty()) {
            auto& operation = pending.back();
            if (operation->completion->settled) operation->completion = std::make_shared<Completion>();
            pending.front()->due = Clock::now(); changed.notify_one();
            return operation->completion->future;
        }
        if (active) {
            if (active->completion->settled) active->completion = std::make_shared<Completion>();
            return active->completion->future;
        }
        if (dirty && !last_error.empty()) {
            auto result = failure(last_error);
            result["result"] = {{"generation", generation}, {"path", path}};
            return ready(std::move(result));
        }
        return ready(success({{"generation", completed_generation}, {"path", path}}));
    }

    Json status() const {
        std::scoped_lock lock(mutex);
        const auto retry = active ? active : (!pending.empty() ? pending.front() : nullptr);
        return {{"configured", !path.empty()}, {"path", path}, {"dirty", dirty},
            {"busy", bool(active)}, {"pending", dirty}, {"pendingCount", pending.size()}, {"stopped", stopped},
            {"generation", generation}, {"persistedGeneration", saved_generation},
            {"completedGeneration", completed_generation}, {"error", last_error},
            {"retryAttempt", retry ? retry->attempts : 0}};
    }

    void run() {
        std::unique_lock lock(mutex);
        for (;;) {
            changed.wait(lock, [this] { return stopping || !pending.empty(); });
            if (stopping && (!drain || pending.empty())) break;
            if (pending.empty()) continue;
            const auto due = pending.front()->due;
            if (!stopping && due > Clock::now()) {
                changed.wait_until(lock, due, [this, due] {
                    return stopping || pending.empty() || pending.front()->due != due || pending.front()->due <= Clock::now();
                });
                continue;
            }
            active = pending.front(); pending.pop_front();
            auto operation = active;
            lock.unlock();
            std::string error;
            bool retryable = true;
            std::string serialized;
            if (operation->kind == Kind::save) {
                try {
                    serialized = operation->layout.dump(2) + "\n";
                } catch (const Json::exception& e) {
                    retryable = false;
                    assign_error_noexcept(error, "layout serialization failed: ", e.what());
                }
            }
            if (error.empty()) {
                try {
                    if (operation->kind == Kind::save) options.writer(path, serialized);
                    else options.remover(path);
                } catch (const std::exception& e) {
                    assign_error_noexcept(error, operation->kind == Kind::save ? "layout save failed: " : "layout clear failed: ", e.what());
                } catch (...) {
                    assign_error_noexcept(error, "", "layout persistence failed: unknown error");
                }
            }
            lock.lock();
            ++operation->attempts;
            operation->completion->settle(outcome(*operation, error));
            if (error.empty()) {
                completed_generation = operation->generation;
                if (operation->kind == Kind::save) saved_generation = operation->generation;
                last_error.clear();
                if (operation->generation == generation) dirty = false;
            } else {
                last_error = std::move(error);
                // Retry only while this is still the latest requested state.
                // Never let an obsolete retry overwrite or delete newer state.
                if (retryable && !stopping && pending.empty()) {
                    operation->due = Clock::now() + backoff(operation->attempts);
                    pending.push_back(operation);
                }
            }
            active.reset();
        }
        stopped = true;
    }

    void stop(bool finish_pending) noexcept {
        std::scoped_lock shutdown_lock(shutdown_mutex);
        {
            std::scoped_lock lock(mutex);
            if (!stopping) {
                stopping = true; drain = finish_pending;
                if (!drain) cancel_pending("layout persistence stopped before completion");
            }
        }
        changed.notify_all();
        if (worker.joinable()) worker.join();
    }
};

LayoutStore::LayoutStore(std::string path) : LayoutStore(std::move(path), Options{}) {}
LayoutStore::LayoutStore(std::string path, Options options) : impl_(std::make_unique<Impl>(std::move(path), std::move(options))) {}
LayoutStore::~LayoutStore() noexcept { impl_->stop(false); }
std::shared_future<Json> LayoutStore::submit(Json layout) { return impl_->submit(std::move(layout)); }
std::shared_future<Json> LayoutStore::clear() { return impl_->clear(); }
std::shared_future<Json> LayoutStore::flush() { return impl_->flush(); }
Json LayoutStore::status() const { return impl_->status(); }
void LayoutStore::shutdown() noexcept { impl_->stop(true); }
}
