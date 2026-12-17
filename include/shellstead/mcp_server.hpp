#pragma once
#include "shellstead/protocol.hpp"
#include <string>

namespace shellstead {

struct McpOptions {
    std::string socket;
    std::string token_file;
    std::string profile = "full";
    bool compact_replies = false;
    bool allow_raw_rpc = false;
    bool external_peer = false;
};

int run_mcp_server(const McpOptions& options);

} // namespace shellstead

