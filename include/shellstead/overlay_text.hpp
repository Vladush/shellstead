#pragma once
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>

namespace shellstead {
inline constexpr std::size_t overlay_text_limit = 1024UZ * 1024UZ;

// Read a regular file's final 1 MiB, inspecting at most three preceding bytes
// to recognize a code point cut by truncation. Reads stop at the captured file
// size; a concurrent shrink returns the available suffix. Each malformed byte
// becomes U+FFFD, including incomplete trailing sequences during file following.
// Normalized output keeps at most the newest 1 MiB on a code-point boundary.
// Optional tail (1..1,000,000) retains that many LF-delimited lines; a final LF
// terminates the last line rather than adding another empty line. Each call
// opens the current file, so the next refresh sees rotations and replacements.
// Throws std::runtime_error on invalid options, unsupported files or I/O errors.
std::string read_overlay_text(const std::filesystem::path& path, std::optional<int> tail = std::nullopt,
                              bool follow_symlinks = true);
// Raw, complete bounded input for configuration parsing. Rejects oversized and
// non-regular files rather than truncating or normalizing their bytes.
std::string read_regular_text(const std::filesystem::path& path, std::size_t max_bytes,
                              bool follow_symlinks = true);
}
