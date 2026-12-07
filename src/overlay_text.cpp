#include "shellstead/overlay_text.hpp"
#include "shellstead/protocol.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string_view>
#ifdef _WIN32
#include "windows_util.hpp"
#else
#include "posix_util.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace shellstead {
namespace {
struct FileTail { std::string bytes; std::size_t retained_offset = 0; };

// Size and contents come from the same open file, avoiding a path-stat race
// during rotation. O_NONBLOCK also prevents an accidentally selected FIFO from
// hanging before the descriptor can be checked on POSIX.
FileTail read_tail(const std::filesystem::path& path, std::size_t limit = overlay_text_limit,
                   bool suffix = true, bool follow_symlinks = true) {
    if (contains_nul(fs_string(path))) throw std::runtime_error("overlay path must not contain NUL bytes");
#ifdef _WIN32
    const DWORD flags = FILE_ATTRIBUTE_NORMAL | (follow_symlinks ? 0UL : FILE_FLAG_OPEN_REPARSE_POINT);
    win::Handle file(CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        flags, nullptr));
    if (!file) throw std::runtime_error("overlay file cannot be opened");
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(file.get()) != FILE_TYPE_DISK || !GetFileInformationByHandle(file.get(), &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (!follow_symlinks && (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))) {
        throw std::runtime_error("overlay source must be a regular file");
    }
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file.get(), &length) || length.QuadPart < 0) {
        throw std::runtime_error("overlay file size unavailable");
    }
    const auto size = static_cast<std::uintmax_t>(length.QuadPart);
#else
    const int flags = O_RDONLY | O_NONBLOCK | O_CLOEXEC | (follow_symlinks ? 0 : O_NOFOLLOW);
    const UniqueFd file(posix::open_readonly(path.c_str(), flags));
    if (!file) throw std::runtime_error("overlay file cannot be opened");
    struct stat info{};
    if (::fstat(file.get(), &info)) throw std::runtime_error("overlay file size unavailable");
    if (!S_ISREG(info.st_mode)) throw std::runtime_error("overlay source must be a regular file");
    if (info.st_size < 0) throw std::runtime_error("overlay file size unavailable");
    const auto size = static_cast<std::uintmax_t>(info.st_size);
#endif
    if (!suffix && size > limit) throw std::runtime_error("configuration file exceeds size limit");
    const auto retained_start = size > limit ? size - limit : 0;
    const auto read_start = retained_start > 3 ? retained_start - 3 : 0;
    const auto to_read = static_cast<std::size_t>(size - read_start);
    FileTail result{{}, static_cast<std::size_t>(retained_start - read_start)};
#ifdef _WIN32
    LARGE_INTEGER offset{};
    offset.QuadPart = static_cast<LONGLONG>(read_start);
    if (!SetFilePointerEx(file.get(), offset, nullptr, FILE_BEGIN)) {
        throw std::runtime_error("overlay file seek failed");
    }
#endif
    bool read_failed = false;
    result.bytes.resize_and_overwrite(to_read, [&](char* ptr, std::size_t cap) noexcept {
        std::size_t used = 0;
        while (used < cap) {
            const auto remaining = std::span(ptr, cap).subspan(used);
#ifdef _WIN32
            DWORD count = 0;
            if (!ReadFile(file.get(), remaining.data(), static_cast<DWORD>(remaining.size()), &count, nullptr)) {
                read_failed = true;
                return 0UZ;
            }
#else
            const auto count = ::pread(file.get(), remaining.data(), remaining.size(), static_cast<off_t>(read_start + used));
            if (count < 0 && errno == EINTR) continue;
            if (count < 0) {
                read_failed = true;
                return 0UZ;
            }
#endif
            if (!count) break; // The file may have shrunk since size capture.
            used += static_cast<std::size_t>(count);
        }
        return used;
    });
    if (read_failed) throw std::runtime_error("overlay file read failed");
    result.retained_offset = std::min(result.retained_offset, result.bytes.size());
    return result;
}

constexpr bool continuation(unsigned char byte) noexcept { return byte >= 0x80U && byte <= 0xbfU; }

// Return zero for an invalid or incomplete sequence. Reject overlong encodings,
// surrogates, and values beyond U+10FFFF so JSON serialization remains strict.
std::size_t sequence_length(std::string_view bytes, std::size_t position) noexcept {
    const auto first = static_cast<unsigned char>(bytes[position]);
    if (first < 0x80U) return 1;
    std::size_t length = 0;
    if (first >= 0xc2U && first <= 0xdfU) length = 2;
    else if (first >= 0xe0U && first <= 0xefU) length = 3;
    else if (first >= 0xf0U && first <= 0xf4U) length = 4;
    else return 0;
    if (length > bytes.size() - position) return 0;
    if (!std::ranges::all_of(bytes.substr(position + 1, length - 1),
                             [](unsigned char b) { return continuation(b); })) {
        return 0;
    }
    const auto second = static_cast<unsigned char>(bytes[position + 1]);
    if ((first == 0xe0U && second < 0xa0U) || (first == 0xedU && second >= 0xa0U) ||
        (first == 0xf0U && second < 0x90U) || (first == 0xf4U && second >= 0x90U)) {
        return 0;
    }
    return length;
}

std::string normalize(FileTail raw) {
    std::size_t start = raw.retained_offset;
    // A valid sequence can begin at most three bytes before the tail boundary.
    // Invalid continuation bytes at the boundary are replaced, never discarded.
    for (std::size_t i = 0; i < raw.retained_offset; ++i) {
        const auto length = sequence_length(raw.bytes, i);
        if (length && i + length > start) {
            start = i + length;
            break;
        }
    }
    std::string result;
    result.reserve(raw.bytes.size() - start);
    for (auto i = start; i < raw.bytes.size();) {
        const auto length = sequence_length(raw.bytes, i);
        if (length) {
            result.append(raw.bytes, i, length);
            i += length;
        } else {
            result += "\xef\xbf\xbd";
            ++i;
        }
    }
    if (result.size() > overlay_text_limit) {
        const auto search_begin = result.begin() + static_cast<std::ptrdiff_t>(result.size() - overlay_text_limit);
        const auto non_cont = std::ranges::find_if_not(search_begin, result.end(), [](unsigned char b) {
            return continuation(b);
        });
        result.erase(result.begin(), non_cont);
    }
    return result;
}
} // namespace

std::string read_regular_text(const std::filesystem::path& path, std::size_t max_bytes, bool follow_symlinks) {
    return read_tail(path, max_bytes, false, follow_symlinks).bytes;
}

std::string read_overlay_text(const std::filesystem::path& path, std::optional<int> tail, bool follow_symlinks) {
    if (tail && (*tail < 1 || *tail > 1000000)) {
        throw std::runtime_error("overlay tail must be between 1 and 1000000 lines");
    }
    auto content = normalize(read_tail(path, overlay_text_limit, true, follow_symlinks));
    if (tail) {
        auto position = content.size();
        if (position && content.back() == '\n') --position;
        std::size_t start = 0;
        for (int count = 0; count < *tail; ++count) {
            if (!position) { start = 0; break; }
            const auto previous = content.rfind('\n', position - 1);
            if (previous == std::string::npos) { start = 0; break; }
            start = previous + 1;
            position = previous;
        }
        if (start) content.erase(0, start);
    }
    return content;
}
} // namespace shellstead
