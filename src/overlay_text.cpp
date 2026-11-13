#include "shellstead/overlay_text.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string_view>
#ifdef _WIN32
#include "windows_util.hpp"
#else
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
FileTail read_tail(const std::filesystem::path& path, std::size_t limit = overlay_text_limit, bool suffix = true) {
#ifdef _WIN32
    win::Handle file(CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) throw std::runtime_error("overlay file cannot be opened");
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(file.get()) != FILE_TYPE_DISK || !GetFileInformationByHandle(file.get(), &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        throw std::runtime_error("overlay source must be a regular file");
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file.get(), &length) || length.QuadPart < 0)
        throw std::runtime_error("overlay file size unavailable");
    const auto size = static_cast<std::uintmax_t>(length.QuadPart);
#else
    struct File {
        int fd = -1;
        explicit File(int handle) : fd(handle) {}
        ~File() { if (fd >= 0) ::close(fd); }
        File(const File&) = delete;
        File& operator=(const File&) = delete;
        File(File&&) = delete;
        File& operator=(File&&) = delete;
    } file{::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC)}; // NOLINT(cppcoreguidelines-pro-type-vararg)
    if (file.fd < 0) throw std::runtime_error("overlay file cannot be opened");
    struct stat info{};
    if (::fstat(file.fd, &info)) throw std::runtime_error("overlay file size unavailable");
    if (!S_ISREG(info.st_mode)) throw std::runtime_error("overlay source must be a regular file");
    if (info.st_size < 0) throw std::runtime_error("overlay file size unavailable");
    const auto size = static_cast<std::uintmax_t>(info.st_size);
#endif
    if (!suffix && size > limit) throw std::runtime_error("configuration file exceeds size limit");
    const auto retained_start = size > limit ? size - limit : 0;
    const auto read_start = retained_start > 3 ? retained_start - 3 : 0;
    FileTail result{std::string(static_cast<std::size_t>(size - read_start), '\0'),
        static_cast<std::size_t>(retained_start - read_start)};
#ifdef _WIN32
    LARGE_INTEGER offset{}; offset.QuadPart = static_cast<LONGLONG>(read_start);
    if (!SetFilePointerEx(file.get(), offset, nullptr, FILE_BEGIN))
        throw std::runtime_error("overlay file seek failed");
#endif
    std::size_t used = 0;
    while (used < result.bytes.size()) {
        std::span<char> target(result.bytes);
        target = target.subspan(used);
#ifdef _WIN32
        DWORD count = 0;
        if (!ReadFile(file.get(), target.data(), static_cast<DWORD>(target.size()), &count, nullptr))
            throw std::runtime_error("overlay file read failed");
#else
        const auto count = ::pread(file.fd, target.data(), target.size(),
            static_cast<off_t>(read_start + used));
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) throw std::runtime_error("overlay file read failed");
#endif
        if (!count) break; // The file may have shrunk since size capture.
        used += static_cast<std::size_t>(count);
    }
    result.bytes.resize(used);
    result.retained_offset = std::min(result.retained_offset, used);
    return result;
}
bool continuation(unsigned char byte) { return byte >= 0x80 && byte <= 0xbf; }
// Return zero for an invalid or incomplete sequence. Reject overlong encodings,
// surrogates, and values beyond U+10FFFF so JSON serialization remains strict.
std::size_t sequence_length(std::string_view bytes, std::size_t position) {
    const auto first = static_cast<unsigned char>(bytes[position]);
    if (first < 0x80) return 1;
    std::size_t length = 0;
    if (first >= 0xc2 && first <= 0xdf) length = 2;
    else if (first >= 0xe0 && first <= 0xef) length = 3;
    else if (first >= 0xf0 && first <= 0xf4) length = 4;
    else return 0;
    if (length > bytes.size() - position) return 0;
    for (std::size_t i = 1; i < length; ++i)
        if (!continuation(static_cast<unsigned char>(bytes[position + i]))) return 0;
    const auto second = static_cast<unsigned char>(bytes[position + 1]);
    if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second >= 0xa0) ||
        (first == 0xf0 && second < 0x90) || (first == 0xf4 && second >= 0x90)) return 0;
    return length;
}
std::string normalize(FileTail raw) {
    std::size_t start = raw.retained_offset;
    // A valid sequence can begin at most three bytes before the tail boundary.
    // Invalid continuation bytes at the boundary are replaced, never discarded.
    for (std::size_t i = 0; i < raw.retained_offset; ++i) {
        const auto length = sequence_length(raw.bytes, i);
        if (length && i + length > start) { start = i + length; break; }
    }
    std::string result; result.reserve(raw.bytes.size() - start);
    for (auto i = start; i < raw.bytes.size();) {
        const auto length = sequence_length(raw.bytes, i);
        if (length) { result.append(raw.bytes, i, length); i += length; }
        else { result += "\xef\xbf\xbd"; ++i; }
    }
    if (result.size() > overlay_text_limit) {
        auto offset = result.size() - overlay_text_limit;
        while (offset < result.size() && continuation(static_cast<unsigned char>(result[offset]))) ++offset;
        result.erase(0, offset);
    }
    return result;
}
}

std::string read_regular_text(const std::filesystem::path& path, std::size_t max_bytes) {
    return read_tail(path, max_bytes, false).bytes;
}
std::string read_overlay_text(const std::filesystem::path& path, std::optional<int> tail) {
    if (tail && (*tail < 1 || *tail > 1000000)) throw std::runtime_error("overlay tail must be between 1 and 1000000 lines");
    auto content = normalize(read_tail(path));
    if (tail) {
        auto position = content.size();
        if (position && content.back() == '\n') --position;
        std::size_t start = 0;
        for (int count = 0; count < *tail; ++count) {
            if (!position) { start = 0; break; }
            const auto previous = content.rfind('\n', position - 1);
            if (previous == std::string::npos) { start = 0; break; }
            start = previous + 1; position = previous;
        }
        if (start) content.erase(0, start);
    }
    return content;
}
}
