#include "shellstead/overlay_text.hpp"
#include "shellstead/protocol.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <limits>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>
#ifdef _WIN32
#include "windows_util.hpp"
#include <cwchar>
#else
#include "posix_util.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace shellstead {
namespace {
struct FileTail { std::string bytes; std::size_t retained_offset = 0; };

#ifdef _WIN32
std::wstring strip_win_device_prefix(std::wstring_view raw) {
    if (raw.starts_with(L"\\\\?\\UNC\\")) return L"\\\\" + std::wstring(raw.substr(8));
    if (raw.starts_with(L"\\\\?\\")) return std::wstring(raw.substr(4));
    return std::wstring(raw);
}
#else
UniqueFd open_readonly_no_symlinks(const std::filesystem::path& path) {
    if (path.empty()) return {};
#if defined(__linux__) && defined(SYS_openat2) && __has_include(<linux/openat2.h>)
    for (;;) {
        const int direct = posix::openat2_no_symlinks(
            path.c_str(), static_cast<std::uint64_t>(O_RDONLY | O_NONBLOCK | O_CLOEXEC));
        if (direct >= 0) return UniqueFd(direct);
        if (errno == EINTR) continue;
        if (errno != ENOSYS) return {};
        break;
    }
#endif
    const bool is_abs = path.is_absolute();
    std::vector<std::string> parts;
    for (const auto& comp : path) {
        if (comp.empty() || comp == "/" || comp == ".") continue;
        if (comp == "..") return {};
        parts.push_back(comp.string());
    }
    if (parts.empty()) return {};
    UniqueFd dir(posix::open_readonly(is_abs ? "/" : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!dir) return {};
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
        UniqueFd next(posix::openat_fd(dir.get(), parts[i].c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (!next) return {};
        dir = std::move(next);
    }
    return UniqueFd(posix::openat_fd(dir.get(), parts.back().c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW));
}
#endif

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
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        throw std::runtime_error("overlay source must be a regular file");
    }
    if (!follow_symlinks) {
        if (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            FILE_ATTRIBUTE_TAG_INFO tag_info{};
            if (!GetFileInformationByHandleEx(file.get(), FileAttributeTagInfo, &tag_info, sizeof(tag_info)) ||
                IsReparseTagNameSurrogate(tag_info.ReparseTag)) {
                throw std::runtime_error("overlay source must be a regular file");
            }
            // Non-surrogate reparse point (e.g., OneDrive/cloud/dedup filter); re-open normally and pin file ID.
            win::Handle hydrated(CreateFileW(path.c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL, nullptr));
            BY_HANDLE_FILE_INFORMATION info2{};
            if (!hydrated || GetFileType(hydrated.get()) != FILE_TYPE_DISK ||
                !GetFileInformationByHandle(hydrated.get(), &info2) ||
                (info2.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                info2.dwVolumeSerialNumber != info.dwVolumeSerialNumber ||
                info2.nFileIndexHigh != info.nFileIndexHigh ||
                info2.nFileIndexLow != info.nFileIndexLow) {
                throw std::runtime_error("overlay source must be a regular file");
            }
            file = std::move(hydrated);
        }
        const DWORD needed = GetFinalPathNameByHandleW(file.get(), nullptr, 0, FILE_NAME_NORMALIZED);
        if (needed == 0) throw std::runtime_error("overlay file cannot be opened");
        std::wstring final_buf(needed, L'\0');
        const DWORD copied = GetFinalPathNameByHandleW(file.get(), final_buf.data(), needed, FILE_NAME_NORMALIZED);
        if (copied == 0 || copied >= needed) throw std::runtime_error("overlay file cannot be opened");
        final_buf.resize(copied);
        const std::wstring actual_norm = strip_win_device_prefix(final_buf);
        const std::wstring expected_raw = strip_win_device_prefix(std::filesystem::absolute(path).lexically_normal().wstring());
        std::wstring expected_norm = expected_raw;
        if (const DWORD long_needed = GetLongPathNameW(expected_raw.c_str(), nullptr, 0); long_needed > 0) {
            std::wstring long_buf(long_needed, L'\0');
            const DWORD long_copied = GetLongPathNameW(expected_raw.c_str(), long_buf.data(), long_needed);
            if (long_copied > 0 && long_copied < long_needed) {
                long_buf.resize(long_copied);
                expected_norm = std::move(long_buf);
            }
        }
        if (_wcsicmp(actual_norm.c_str(), expected_norm.c_str()) != 0) {
            throw std::runtime_error("overlay file cannot be opened");
        }
    }
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file.get(), &length) || length.QuadPart < 0) {
        throw std::runtime_error("overlay file size unavailable");
    }
    const auto size = static_cast<std::uintmax_t>(length.QuadPart);
#else
    const UniqueFd file = follow_symlinks
        ? UniqueFd(posix::open_readonly(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC))
        : open_readonly_no_symlinks(path);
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
            const auto chunk_bytes = static_cast<DWORD>(std::min<std::size_t>(remaining.size(), 64UZ * 1024UZ * 1024UZ));
            if (!ReadFile(file.get(), remaining.data(), chunk_bytes, &count, nullptr)) {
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
