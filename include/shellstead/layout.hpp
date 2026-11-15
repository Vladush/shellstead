#pragma once
#include "shellstead/protocol.hpp"

namespace shellstead {
inline constexpr std::size_t layout_file_limit = 16UZ * 1024UZ * 1024UZ;

// Validate the complete v1 document before creating any processes. Optional
// fields retain the restore defaults; unknown v1 fields are ignored. A missing
// cwd uses MuxOptions::cwd, which the caller must validate before restoration.
// Filesystem checks are preflight only: process creation must still handle a
// directory disappearing after validation.
void validate_layout(const Json& layout);

// Read a bounded regular file and return only a fully validated document.
// Throws std::runtime_error with a field/file diagnostic; never writes files.
Json read_layout(const std::filesystem::path& path);
}
