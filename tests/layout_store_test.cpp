#include "shellstead/layout_store.hpp"
#include "test_support.hpp"
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using shellstead::Json;
using shellstead::LayoutStore;

namespace {
using shellstead::test::require;
using shellstead::test::ScopeExit;
Json result(const std::shared_future<Json>& future) {
    require(future.wait_for(2s) == std::future_status::ready, "layout completion timed out");
    return future.get();
}
bool ok(const Json& value) { return value.at("ok").get<bool>(); }

struct Backend {
    std::mutex mutex;
    std::condition_variable changed;
    bool blocked = false, fail_writes = false, fail_removes = false;
    int writes = 0, removes = 0, fail_first_writes = 0;
    std::optional<Json> contents;
    std::vector<std::string> operations;

    LayoutStore::Options options(std::chrono::milliseconds delay = 10s) {
        LayoutStore::Options config;
        config.retry_initial = delay; config.retry_max = delay;
        config.writer = [this](const std::string&, const std::string& data) {
            std::unique_lock lock(mutex);
            ++writes; changed.notify_all();
            changed.wait(lock, [this] { return !blocked; });
            if (fail_writes || writes <= fail_first_writes) throw std::runtime_error("injected write failure");
            contents = Json::parse(data);
            operations.push_back("save:" + std::to_string(contents->at("value").get<int>()));
            changed.notify_all();
        };
        config.remover = [this](const std::string&) {
            std::scoped_lock lock(mutex);
            ++removes;
            if (fail_removes) throw std::runtime_error("injected remove failure");
            contents.reset(); operations.push_back("clear"); changed.notify_all();
        };
        return config;
    }
    void await_writes(int count) {
        std::unique_lock lock(mutex);
        require(changed.wait_for(lock, 2s, [&] { return writes >= count; }), "writer never started");
    }
    void release() {
        std::scoped_lock lock(mutex); blocked = false; changed.notify_all();
    }
};

void coalesces_latest_snapshot() {
    Backend backend; backend.blocked = true;
    LayoutStore store("fixture", backend.options());
    auto first = store.submit({{"value", 1}}); backend.await_writes(1);
    auto second = store.submit({{"value", 2}});
    auto third = store.submit({{"value", 3}});
    require(store.status().at("pendingCount") == 1, "pending saves must be bounded/coalesced");
    require(store.status().at("persistedGeneration") == 0, "active write cannot acknowledge persistence early");
    backend.release();
    require(ok(result(first)), "first save must succeed");
    require(result(second) == result(third), "coalesced captures must acknowledge the same newest generation");
    require(result(third).at("result").at("generation") == 3, "coalesced generation must be latest");
    store.shutdown();
    require(backend.operations == std::vector<std::string>({"save:1", "save:3"}), "stale queued snapshots must not be written");
    require(!store.status().at("dirty").get<bool>(), "latest successful save must clear dirty state");
}

void clear_fences_inflight_and_later_save() {
    Backend backend; backend.blocked = true;
    LayoutStore store("fixture", backend.options());
    auto first = store.submit({{"value", 1}}); backend.await_writes(1);
    auto superseded = store.submit({{"value", 2}});
    auto cleared = store.clear();
    require(!ok(result(superseded)), "clear must cancel older queued save completions");
    auto later = store.submit({{"value", 3}});
    require(store.status().at("pendingCount") == 2, "clear barrier plus latest save bounds the queue");
    backend.release();
    require(ok(result(first)) && ok(result(cleared)) && ok(result(later)), "ordered operations must complete");
    store.shutdown();
    require(backend.operations == std::vector<std::string>({"save:1", "clear", "save:3"}), "clear must separate old and new saves");
    require(backend.contents->at("value") == 3, "a later mutation may recreate the layout");

    Backend clear_backend; clear_backend.blocked = true;
    LayoutStore clear_store("fixture", clear_backend.options());
    auto active = clear_store.submit({{"value", 1}}); clear_backend.await_writes(1);
    auto barrier = clear_store.clear(); clear_backend.release();
    require(ok(result(active)) && ok(result(barrier)), "clear following a blocked write must complete");
    clear_store.shutdown();
    require(!clear_backend.contents, "an older write must not recreate a cleared layout");
}

void failure_is_observable_and_latest_state_recovers() {
    Backend backend; backend.fail_writes = true;
    LayoutStore store("fixture", backend.options());
    auto failed = store.submit({{"value", 1}});
    require(!ok(result(failed)), "write failure must reach explicit capture caller");
    require(store.status().at("dirty").get<bool>(), "failure must retain dirty intent");
    require(!store.status().at("error").get<std::string>().empty(), "failure must remain diagnosable");
    {
        std::scoped_lock lock(backend.mutex); backend.fail_writes = false;
    }
    auto latest = store.submit({{"value", 2}});
    require(ok(result(latest)), "repaired storage must save new state without waiting old backoff");
    require(!ok(result(failed)), "retry must not rewrite an already reported failure");
    store.shutdown();
    require(backend.contents->at("value") == 2, "recovery must persist the newest state");
    require(store.status().at("error") == "", "successful recovery clears error diagnostic");
}

void failed_latest_operation_retries_automatically() {
    Backend backend; backend.fail_first_writes = 2;
    LayoutStore store("fixture", backend.options(5ms));
    auto first = store.submit({{"value", 7}});
    require(!ok(result(first)), "first failure must be immediate");
    backend.await_writes(3);
    require(ok(result(store.flush())), "latest dirty snapshot must recover without another submission");
    store.shutdown();
    require(backend.contents->at("value") == 7, "automatic retry must retain immutable snapshot");
}

void failed_delete_retries_and_flush_reports_result() {
    Backend backend;
    LayoutStore store("fixture", backend.options());
    require(ok(result(store.submit({{"value", 1}}))), "setup save must succeed");
    {
        std::scoped_lock lock(backend.mutex); backend.fail_removes = true;
    }
    auto failed = store.clear();
    require(!ok(result(failed)), "delete failure must reach caller");
    {
        std::scoped_lock lock(backend.mutex); backend.fail_removes = false;
    }
    require(ok(result(store.flush())), "flush must accelerate and report a fresh retry attempt");
    store.shutdown();
    require(!backend.contents && backend.removes == 2, "failed deletion must be retryable");
}

void clear_supersedes_failed_save_retry() {
    Backend backend; backend.blocked = true; backend.fail_writes = true;
    LayoutStore store("fixture", backend.options());
    auto failed = store.submit({{"value", 1}}); backend.await_writes(1);
    auto cleared = store.clear(); backend.release();
    require(!ok(result(failed)) && ok(result(cleared)), "clear must still run after an in-flight write fails");
    store.shutdown();
    require(backend.writes == 1 && backend.removes == 1, "superseded failed write must never retry after clear");
    require(!store.status().at("pending").get<bool>(), "successful clear must discharge obsolete dirty state");
}

void destruction_cancels_queued_completion() {
    Backend backend; backend.blocked = true;
    auto store = std::make_unique<LayoutStore>("fixture", backend.options());
    auto first = store->submit({{"value", 1}}); backend.await_writes(1);
    auto pending = store->submit({{"value", 2}});
    std::jthread destroyer([&] { store.reset(); });
    ScopeExit release_on_exit([&] { backend.release(); });
    require(!ok(result(pending)), "destruction must resolve canceled capture futures");
    backend.release(); release_on_exit.release(); destroyer.join();
    require(ok(result(first)), "destructor may join a write already in progress");
    require(backend.writes == 1, "destructor must not begin a queued write");
}

void shutdown_is_bounded_and_destructor_never_retries() {
    Backend backend; backend.fail_writes = true;
    {
        LayoutStore store("fixture", backend.options());
        require(!ok(result(store.submit({{"value", 1}}))), "setup save must fail");
        const auto start = std::chrono::steady_clock::now();
        store.shutdown();
        require(std::chrono::steady_clock::now() - start < 1s, "shutdown must interrupt retry delay");
        require(backend.writes == 2, "shutdown must attempt queued retry once, then stop");
        require(store.status().at("stopped").get<bool>() && store.status().at("dirty").get<bool>(), "failed shutdown retains durability diagnostic");
        require(!ok(result(store.submit({{"value", 2}}))), "shutdown must reject new submissions");
        store.shutdown();
    }
    require(backend.writes == 2, "repeated shutdown and destructor must not retry");

    Backend destructor_backend; destructor_backend.fail_writes = true;
    {
        LayoutStore store("fixture", destructor_backend.options());
        require(!ok(result(store.submit({{"value", 1}}))), "setup destructor save must fail");
    }
    require(destructor_backend.writes == 1, "destructor must cancel retries instead of persisting");
}

void serialization_failure_does_not_escape_worker() {
    Backend backend;
    LayoutStore store("fixture", backend.options());
    auto invalid = store.submit({{"value", std::string(1, '\xff')}});
    require(!ok(result(invalid)), "invalid UTF-8 serialization must be reported");
    // Permanent serialization error must not keep retrying indefinitely.
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    const auto status = store.status();
    require(status.at("retryAttempt") == 0 && status.at("pendingCount") == 0 && backend.writes == 0,
            "serialization error must not keep retrying or touch backend");
    const auto flushed_err = result(store.flush());
    require(!ok(flushed_err) && flushed_err.at("error").get<std::string>().contains("serialization"),
            "flush after permanent serialization error must report failure");
    require(ok(result(store.submit({{"value", 9}}))), "worker must remain usable after serialization failure");
    require(ok(result(store.flush())), "flush must succeed after valid snapshot persists");
    store.shutdown();
    require(backend.writes == 1, "invalid JSON must never reach atomic writer");
}
}

int main() {
    try {
        coalesces_latest_snapshot();
        clear_fences_inflight_and_later_save();
        failure_is_observable_and_latest_state_recovers();
        failed_latest_operation_retries_automatically();
        failed_delete_retries_and_flush_reports_result();
        clear_supersedes_failed_save_retry();
        destruction_cancels_queued_completion();
        shutdown_is_bounded_and_destructor_never_retries();
        serialization_failure_does_not_escape_worker();
        std::cout << "layout store: coalescing, clear fencing, errors, recovery, retry, shutdown passed\n";
    } catch (const std::exception& error) {
        std::cerr << "Layout store test: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
