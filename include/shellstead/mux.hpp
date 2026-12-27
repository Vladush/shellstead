#pragma once
#include "shellstead/ipc.hpp"
#include "shellstead/token_registry.hpp"
#include <chrono>
#include <filesystem>
#include <functional>
#include <vector>

namespace shellstead {
struct MuxOptions {
    std::string socket, child_endpoint, token_file, cwd, layout_file;
    std::vector<std::string> shell;
    bool restore_mode_explicit = false;
    std::string restore_mode = "layout"; // layout or commands after daemon restart; live while daemon runs
    bool compat_legacy_env = false;
    StrictAncestryMode strict_ancestry = StrictAncestryMode::off;
    // Optional embedding/test seams; never exposed through the control protocol.
    // Runtime creation can invoke before_spawn concurrently on two workers.
    std::function<void()> before_spawn;
    std::function<void(const std::filesystem::path&)> before_overlay_read;
    std::function<void(const std::filesystem::path&, const std::string&)> before_file_operation;
    std::function<void(const std::string& pane, const std::string& operation)> before_pane_operation;
};
class MuxState {
public:
    explicit MuxState(MuxOptions);
    ~MuxState();
    MuxState(const MuxState&) = delete;
    MuxState& operator=(const MuxState&) = delete;
    MuxState(MuxState&&) = delete;
    MuxState& operator=(MuxState&&) = delete;
    void start();
    [[nodiscard]] Json shutdown(); // explicit final persistence attempt; destruction never saves
    [[nodiscard]] ControlReply dispatch(const Json&);
    [[nodiscard]] ControlReply dispatch(const Json&, const PeerCredentials&);
    void tick();
    void wait_for_tick(std::chrono::milliseconds max_wait);
    [[nodiscard]] bool should_stop() const;
    [[nodiscard]] std::string run_id() const;
private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};
}
