#include "shellstead/retirement.hpp"
#include "test_support.hpp"
#include <cstdlib>
#include <iostream>
#include <tuple>

namespace {
using namespace shellstead;
using namespace std::chrono_literals;
using shellstead::test::require;
}
int main() {
    try {
        RetirementQueue queue(3, 2);
        // Declared after the queue so assertion failure unblocks workers before
        // queue destruction joins them.
        std::promise<void> promise;
        bool released = false;
        auto unblock = [&] { if (!released) { released = true; promise.set_value(); } };
        const shellstead::test::ScopeExit release(unblock);
        auto gate = promise.get_future().share();
        std::promise<void> entered;
        auto first = queue.reserve(), second = queue.reserve();
        auto one = std::make_shared<std::promise<void>>(); auto done_one = one->get_future();
        auto two = std::make_shared<std::promise<void>>(); auto done_two = two->get_future();
        queue.retire([permit = std::move(first), gate, &entered] { entered.set_value(); gate.wait(); }, one);
        require(entered.get_future().wait_for(2s) == std::future_status::ready, "slow retirement started");
        queue.retire([permit = std::move(second)] {}, two);
        auto barrier = queue.after(queue.checkpoint(), success({{"closed", true}}));
        require(done_two.wait_for(2s) == std::future_status::ready, "second worker must finish independently");
        require(done_one.wait_for(0ms) != std::future_status::ready, "first retirement is still blocked");
        require(barrier.wait_for(0ms) != std::future_status::ready, "close reply cannot skip earlier cleanup");
        bool rejected = false;
        try { std::ignore = queue.reserve(); } catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "out-of-order completion metadata must count against admission");
        require(queue.status().at("outstanding") == 2, "completed suffix stays accounted for");
        unblock();
        require(barrier.wait_for(2s) == std::future_status::ready && barrier.get().at("result").at("closed"), "barrier resolves after every cleanup");
        queue.drain();
        require(queue.status().at("admitted") == 0, "cleanup releases admission");
        auto a = queue.reserve(), b = queue.reserve(), c = queue.reserve();
        rejected = false;
        try { std::ignore = queue.reserve(); } catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "live owners also count against admission");
        a.reset(); b.reset(); c.reset();
        queue.shutdown(); queue.shutdown();
        rejected = false;
        try { std::ignore = queue.reserve(); } catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "shutdown stops admission");

        // M13: retire() after shutdown executes cleanup inline and drain() does not hang.
        bool post_shutdown_cleaned = false;
        auto late = std::make_shared<std::promise<void>>();
        auto late_done = late->get_future();
        queue.retire([&] { post_shutdown_cleaned = true; }, late);
        require(post_shutdown_cleaned, "post-shutdown retire() must run cleanup inline");
        require(late_done.wait_for(0ms) == std::future_status::ready, "post-shutdown retire() must settle promise");
        queue.drain();
        std::cout << "Retirement: bounded admission, independent cleanup, ordered close barrier and shutdown passed\n";
    } catch (const std::exception& error) {
        std::cerr << "Retirement test: " << error.what() << '\n'; return EXIT_FAILURE;
    }
}
