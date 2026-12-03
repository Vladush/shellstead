#pragma once
#include "shellstead/ipc.hpp"
#include <functional>

namespace shellstead {
// Bounded off-model execution. Keys are immutable pane IDs; tasks sharing a key
// run in admission order, without occupying a worker while waiting for that key.
// A task captures strong pane owners as its operation leases. Workers release
// captures before resolving the response, and never call back into the model.
class PaneOperations {
public:
    explicit PaneOperations(std::size_t limit = 64, std::size_t workers = 4);
    ~PaneOperations();
    PaneOperations(const PaneOperations&) = delete;
    PaneOperations& operator=(const PaneOperations&) = delete;
    PaneOperations(PaneOperations&&) = delete;
    PaneOperations& operator=(PaneOperations&&) = delete;
    // Throws before admission if full/stopping. Disconnect may skip queued reads;
    // accepted mutations continue even if the requesting connection disappears.
    [[nodiscard]] ControlReply submit(std::vector<std::string> keys, std::function<Json()> work,
                                      bool cancel_on_disconnect = true);
    void shutdown() noexcept; // cancel queued tasks, finish active tasks, join
    [[nodiscard]] Json status() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
