#include "shellstead/retirement.hpp"
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <ranges>
#include <thread>

namespace shellstead {
struct RetirementQueue::Impl {
    struct State {
        mutable std::mutex mutex;
        std::condition_variable changed;
        std::size_t admitted = 0, limit;
        bool stopping = false;
        explicit State(std::size_t value) : limit(value) {}
    };
    struct Permit {
        std::shared_ptr<State> state;
        bool active = false;
        explicit Permit(std::shared_ptr<State> value) : state(std::move(value)) {}
        Permit(const Permit&) = delete;
        Permit& operator=(const Permit&) = delete;
        Permit(Permit&&) = delete;
        Permit& operator=(Permit&&) = delete;
        ~Permit() {
            if (active && state) {
                std::scoped_lock lock(state->mutex);
                --state->admitted;
            }
        }
    };
    struct Task {
        std::uint64_t sequence;
        std::function<void()> cleanup;
        std::shared_ptr<std::promise<void>> completion;
    };
    struct Barrier {
        std::uint64_t sequence = 0;
        Json response;
        std::promise<Json> completion;
        std::vector<std::shared_future<void>> owners;
        [[nodiscard]] bool ready(std::uint64_t completed) const {
            return sequence <= completed && std::ranges::all_of(owners, [](const auto& owner) {
                return owner.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
            });
        }
    };

    std::shared_ptr<State> state;
    std::mutex shutdown_mutex;
    std::deque<Task> pending;
    std::vector<Barrier> barriers;
    std::set<std::uint64_t> finished;
    std::uint64_t submitted = 0, completed = 0;
    std::size_t active = 0;
    std::size_t live_workers = 0;
    bool workers_stopped = false;
    std::vector<std::jthread> workers;

    Impl(std::size_t limit, std::size_t count) : state(std::make_shared<State>(limit)) {
        if (!limit || !count || count > 16) throw std::runtime_error("invalid retirement capacity");
        try {
            for (std::size_t i = 0; i < count; ++i) {
                {
                    std::scoped_lock lock(state->mutex);
                    ++live_workers;
                }
                try {
                    workers.emplace_back([this] { run(); });
                } catch (...) {
                    std::scoped_lock lock(state->mutex);
                    --live_workers;
                    throw;
                }
            }
        } catch (...) {
            shutdown();
            throw;
        }
    }

    void run() {
        std::unique_lock lock(state->mutex);
        for (;;) {
            state->changed.wait(lock, [this] { return state->stopping || !pending.empty(); });
            if (pending.empty()) {
                --live_workers;
                state->changed.notify_all();
                return;
            }
            auto task = std::move(pending.front());
            pending.pop_front();
            ++active;
            lock.unlock();
            // No queue/model mutex around process cancellation, joins or owner
            // release. The admission permit is released only after destruction.
            try { if (task.cleanup) task.cleanup(); } catch (...) {}
            task.cleanup = {};
            try { if (task.completion) task.completion->set_value(); } catch (...) {}
            lock.lock();
            --active;
            finished.insert(task.sequence);
            while (finished.erase(completed + 1)) ++completed;
            std::erase_if(barriers, [this](Barrier& barrier) {
                if (!barrier.ready(completed)) return false;
                barrier.completion.set_value(std::move(barrier.response));
                return true;
            });
            state->changed.notify_all();
        }
    }

    void shutdown() noexcept {
        std::scoped_lock shutdown_lock(shutdown_mutex);
        {
            std::scoped_lock lock(state->mutex);
            state->stopping = true;
        }
        state->changed.notify_all();
        for (auto& worker : workers) {
            if (worker.joinable()) worker.join();
        }
        std::vector<Barrier> leftover;
        {
            std::scoped_lock lock(state->mutex);
            workers_stopped = true;
            leftover.swap(barriers);
        }
        for (auto& barrier : leftover) {
            try { barrier.completion.set_value(failure("process lifecycle stopped")); } catch (...) {}
        }
        state->changed.notify_all();
    }
};

RetirementQueue::RetirementQueue(std::size_t limit, std::size_t workers)
    : impl_(std::make_unique<Impl>(limit, workers)) {}
RetirementQueue::~RetirementQueue() { shutdown(); }

std::shared_ptr<void> RetirementQueue::reserve() {
    auto permit = std::make_shared<Impl::Permit>(impl_->state);
    std::scoped_lock lock(impl_->state->mutex);
    if (impl_->state->stopping) throw std::runtime_error("process lifecycle is stopping");
    // Keep out-of-order completions bounded even if one early teardown stalls:
    // otherwise churn could grow the completion set/barriers without limit.
    if (impl_->state->admitted + (impl_->submitted - impl_->completed) >= impl_->state->limit) {
        throw std::runtime_error("process lifecycle capacity reached; wait for pending cleanup");
    }
    ++impl_->state->admitted;
    permit->active = true;
    return permit;
}

void RetirementQueue::retire(std::function<void()> cleanup, std::shared_ptr<std::promise<void>> completion) {
    std::unique_lock lock(impl_->state->mutex);
    if (!impl_->state->stopping && impl_->live_workers > 0) {
        impl_->pending.push_back({++impl_->submitted, std::move(cleanup), std::move(completion)});
        impl_->state->changed.notify_all();
        return;
    }
    const auto sequence = ++impl_->submitted;
    ++impl_->active;
    lock.unlock();
    try { if (cleanup) cleanup(); } catch (...) {}
    cleanup = {};
    try { if (completion) completion->set_value(); } catch (...) {}
    lock.lock();
    --impl_->active;
    impl_->finished.insert(sequence);
    while (impl_->finished.erase(impl_->completed + 1)) ++impl_->completed;
    std::erase_if(impl_->barriers, [this](Impl::Barrier& barrier) {
        if (!barrier.ready(impl_->completed)) return false;
        try { barrier.completion.set_value(std::move(barrier.response)); } catch (...) {}
        return true;
    });
    impl_->state->changed.notify_all();
}

std::uint64_t RetirementQueue::checkpoint() const {
    std::scoped_lock lock(impl_->state->mutex);
    return impl_->submitted;
}

std::shared_future<Json> RetirementQueue::after(std::uint64_t sequence, Json response) {
    std::scoped_lock lock(impl_->state->mutex);
    Impl::Barrier barrier{sequence, std::move(response), {}, {}};
    auto future = barrier.completion.get_future().share();
    if (sequence <= impl_->completed) barrier.completion.set_value(std::move(barrier.response));
    else if (impl_->barriers.size() >= impl_->state->limit) {
        barrier.completion.set_value(failure("process lifecycle completion capacity reached"));
    } else {
        impl_->barriers.push_back(std::move(barrier));
    }
    return future;
}

std::shared_future<Json> RetirementQueue::after(std::vector<std::shared_future<void>> owners, Json response) {
    std::scoped_lock lock(impl_->state->mutex);
    Impl::Barrier barrier{0, std::move(response), {}, std::move(owners)};
    auto future = barrier.completion.get_future().share();
    if (barrier.ready(impl_->completed)) barrier.completion.set_value(std::move(barrier.response));
    else if (impl_->barriers.size() >= impl_->state->limit) {
        barrier.completion.set_value(failure("process lifecycle completion capacity reached"));
    } else {
        impl_->barriers.push_back(std::move(barrier));
    }
    return future;
}

void RetirementQueue::drain() {
    std::unique_lock lock(impl_->state->mutex);
    const auto target = impl_->submitted;
    impl_->state->changed.wait(lock, [&] {
        return impl_->completed >= target ||
            (impl_->live_workers == 0 && impl_->active == 0 && impl_->pending.empty());
    });
}

void RetirementQueue::shutdown() noexcept { impl_->shutdown(); }

Json RetirementQueue::status() const {
    std::scoped_lock lock(impl_->state->mutex);
    return {{"limit", impl_->state->limit}, {"admitted", impl_->state->admitted},
        {"queued", impl_->pending.size()}, {"active", impl_->active},
        {"outstanding", impl_->submitted - impl_->completed},
        {"submitted", impl_->submitted}, {"completed", impl_->completed}};
}
} // namespace shellstead
