#include "shellstead/protocol.hpp"
#include "test_support.hpp"
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>

using shellstead::test::require;

int main() {
    try {
        shellstead::EventRingBuffer ring("test-run");
        auto anchor = ring.read({});
        require(anchor["result"]["events"]["next"] == 0, "initial anchor");
        ring.publish("status", "a"); ring.publish("notify", "b"); ring.publish("status", "c");
        auto cursor = std::make_optional(std::pair(std::string("test-run"), std::uint64_t{0}));
        auto first = ring.read(cursor, {"status"}, 1);
        require(first["result"]["events"]["next"] == 1, "limited cursor must stop at last match");
        require(ring.read(cursor, {"status"}, 1) == first, "reads must be non-destructive");
        auto filtered = ring.read(cursor, {"never"});
        require(filtered["result"]["events"]["next"] == 3, "filtered cursor must scan forward");
        require(ring.read({})["result"]["events"]["items"].empty(), "bootstrap must not replay");
        require(!ring.read(std::pair(std::string("other"), std::uint64_t{0}))["ok"], "run change must fail");
        require(!ring.read(std::pair(std::string("test-run"), std::uint64_t{4}))["ok"], "future cursor must fail");
        {
            std::vector<std::jthread> publishers;
            for (int i = 0; i < 4; ++i) publishers.emplace_back([&] { for (int j = 0; j < 1100; ++j) ring.publish("status", "a"); });
        }
        auto expired = ring.read(cursor);
        require(expired["error"] == "event cursor expired", "overflow must fail loudly");
        require(expired["result"]["events"]["next"] == 4403, "overflow error must include re-anchor");
        auto retained = ring.read(std::pair(std::string("test-run"), std::uint64_t{307}), {}, 1000);
        require(retained["ok"] && retained["result"]["events"]["items"].size() == 1000, "oldest retained boundary");
        auto& items = retained["result"]["events"]["items"];
        for (std::size_t i = 1; i < items.size(); ++i)
            require(items[i]["seq"].get<std::uint64_t>() == items[i - 1]["seq"].get<std::uint64_t>() + 1, "concurrent sequence continuity");
        std::cout << "event ring: anchor, replay, filter, pagination, expiry, restart, future, concurrency passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
