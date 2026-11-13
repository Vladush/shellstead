#pragma once
#include "shellstead/protocol.hpp"
#include <string>

namespace shellstead {

struct McpOptions {
    std::string socket;
    std::string token_file;
};

int run_mcp_server(const McpOptions& options);

} // namespace shellstead

