#include "shellstead/pane_operations.hpp"
#include "shellstead/retirement.hpp"
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace {
using namespace shellstead;
using namespace std::chrono_literals;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
struct Gate {
    std::promise<void> promise;
    std::shared_future<void> future = promise.get_future().share();
    bool released = false;
    Gate() = default;
    ~Gate() { release(); }
    Gate(const Gate&) = delete;
    Gate& operator=(const Gate&) = delete;
    Gate(Gate&&) = delete;
    Gate& operator=(Gate&&) = delete;
    void release() { if (!released) { released = true; promise.set_value(); } }
};
template<class F> void eventually(F check, const char* message) {
    const auto end = std::chrono::steady_clock::now() + 3s;
    while (!check()) { require(std::chrono::steady_clock::now() < end, message); std::this_thread::sleep_for(2ms); }
}
void done(const ControlReply& reply, bool ok = true) {
    require(reply.completion.wait_for(3s) == std::future_status::ready, "operation completed");
    require(reply.completion.get().at("ok") == ok, "operation result");
}
void ordering() {
    PaneOperations operations(4, 2);
    Gate gate;
    auto entered = std::make_shared<std::promise<void>>();
    auto order = std::make_shared<std::atomic<int>>(0);
    auto a = operations.submit({"a"}, [entered, order, wait = gate.future] { entered->set_value(); wait.wait(); require((*order)++ == 0, "first admission"); return success(); });
    require(entered->get_future().wait_for(3s) == std::future_status::ready, "first worker started");
    auto ab = operations.submit({"a", "b"}, [order] { require((*order)++ == 1, "multi-pane FIFO"); return success(); });
    auto b = operations.submit({"b"}, [order] { require((*order)++ == 2, "new request cannot pass older multi-pane request"); return success(); });
    auto cancelled = operations.submit({"a"}, []() -> Json { throw std::runtime_error("cancelled task ran"); });
    bool full = false;
    try { operations.submit({"c"}, [] { return success(); }); } catch (const std::runtime_error&) { full = true; }
    require(full, "active and queued tasks are bounded");
    cancelled.cancel(); cancelled.cancel(); done(cancelled, false);
    eventually([&] { return operations.status().at("outstanding") == 3; }, "cancel frees operation admission");
    auto c = operations.submit({"c"}, [] { return success(); }); done(c);
    require(ab.completion.wait_for(0ms) != std::future_status::ready && b.completion.wait_for(0ms) != std::future_status::ready,
            "blocked same-pane tasks do not occupy free workers");
    gate.release(); done(a); done(ab); done(b);
    auto failure = operations.submit({"a"}, []() -> Json { throw std::runtime_error("injected operation failure"); }); done(failure, false);
    auto recovery = operations.submit({"a"}, [] { return success(); }); done(recovery);
    operations.shutdown(); operations.shutdown();
    bool stopped = false;
    try { operations.submit({"a"}, [] { return success(); }); } catch (const std::runtime_error&) { stopped = true; }
    require(stopped, "shutdown rejects operation admission");
}
void detached_fence() {
    RetirementQueue retirement;
    PaneOperations operations;
    Gate gate;
    auto deleted = std::make_shared<std::atomic<int>>(0);
    auto retired = std::make_shared<std::promise<void>>(); auto retired_future = retired->get_future().share();
    auto permit = retirement.reserve();
    auto owned = std::make_shared<int>(1);
    auto owner = std::shared_ptr<int>(owned.get(), [&retirement, deleted, permit, retired, owned](int*) mutable {
        retirement.retire([deleted, permit, owned = std::move(owned)]() mutable { owned.reset(); ++*deleted; }, retired);
    });
    permit.reset();
    auto entered = std::make_shared<std::promise<void>>();
    auto capture = operations.submit({"leased"}, [owner, wait = gate.future, entered] { entered->set_value(); wait.wait(); return success(); });
    require(entered->get_future().wait_for(3s) == std::future_status::ready, "lease active");
    owner.reset();
    auto close = retirement.after(std::vector{retired_future}, success());
    require(retirement.checkpoint() == 0 && close.wait_for(0ms) != std::future_status::ready, "close waits even before retirement is enqueued");
    auto unrelated = retirement.after(std::vector<std::shared_future<void>>{}, success());
    require(unrelated.wait_for(0ms) == std::future_status::ready, "unrelated close is independent");
    gate.release(); done(capture);
    require(close.wait_for(3s) == std::future_status::ready && close.get().at("ok"), "close completes after operation and deletion");
    require(*deleted == 1 && retired_future.wait_for(0ms) == std::future_status::ready, "one final cleanup");
    operations.shutdown(); retirement.shutdown();
}
void shutdown() {
    PaneOperations operations(4, 2);
    Gate gate;
    auto entered = std::make_shared<std::promise<void>>();
    auto active = operations.submit({"a"}, [entered, wait = gate.future] { entered->set_value(); wait.wait(); return success(); }, false);
    require(entered->get_future().wait_for(3s) == std::future_status::ready, "shutdown active task");
    auto queued = operations.submit({"a"}, []() -> Json { throw std::runtime_error("queued shutdown task ran"); }, false);
    require(!active.cancel && !queued.cancel, "mutations survive connection loss");
    auto shutting = std::async(std::launch::async, [&] { operations.shutdown(); });
    struct Release {
        Gate* gate = nullptr;
        explicit Release(Gate& g) : gate(&g) {}
        ~Release() { gate->release(); }
        Release(const Release&) = delete;
        Release& operator=(const Release&) = delete;
        Release(Release&&) = delete;
        Release& operator=(Release&&) = delete;
    } release{gate};
    done(queued, false);
    require(shutting.wait_for(0ms) != std::future_status::ready, "shutdown retains active work");
    gate.release(); done(active); require(shutting.wait_for(3s) == std::future_status::ready, "shutdown joins active work");
}
}
int main() {
    try { ordering(); detached_fence(); shutdown(); std::cout << "PASS: pane operation bounds, FIFO, cancellation, detached close fences and shutdown\n"; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return EXIT_FAILURE; }
}
