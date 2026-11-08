#pragma once
#include "shellstead/ipc.hpp"
#include <vector>

namespace shellstead {
struct MuxOptions {
    std::string socket, child_endpoint, token_file, cwd, layout_file;
    std::vector<std::string> shell;
    std::string restore_mode = "layout"; // layout or commands after daemon restart; live while daemon runs
};
class MuxState {
public:
    explicit MuxState(MuxOptions);
    ~MuxState();
    void start();
    ControlReply dispatch(const Json&);
    void tick();
    bool should_stop() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
