#include "shellstead/protocol.hpp"
#include <array>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <span>
#include <stdexcept>
#ifdef _WIN32
#include "windows_util.hpp"
#include <bcrypt.h>
#include <fstream>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace shellstead {
std::string random_hex(std::size_t count) {
    std::vector<unsigned char> bytes(count);
#ifdef _WIN32
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        throw std::runtime_error("BCryptGenRandom failed");
#else
    UniqueFd fd(::open("/dev/urandom", O_RDONLY | O_CLOEXEC)); // NOLINT(cppcoreguidelines-pro-type-vararg)
    if (!fd) throw std::runtime_error("cannot open OS random source");
    std::size_t offset = 0;
    while (offset < count) {
        const auto target = std::span<unsigned char>(bytes).subspan(offset);
        auto n = ::read(fd.get(), target.data(), target.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::runtime_error("OS random source failed");
        offset += static_cast<std::size_t>(n);
    }
#endif
    constexpr std::string_view hex = "0123456789abcdef";
    std::string result; result.reserve(count * 2);
    for (auto byte : bytes) { result += hex.at(byte >> 4U); result += hex.at(byte & 15U); }
    return result;
}
std::string uuid() {
    auto value = random_hex(16); value.at(12) = '4';
    constexpr std::string_view variants = "89ab";
    value.at(16) = variants.at(std::string_view("0123456789abcdef").find(value.at(16)) & 3U);
    return value.substr(0, 8) + "-" + value.substr(8, 4) + "-" + value.substr(12, 4) + "-" + value.substr(16, 4) + "-" + value.substr(20);
}
static std::string raw_environment_value(const char* key) {
#ifdef _WIN32
    const auto name = win::wide(key);
    for (int attempt = 0; attempt < 4; ++attempt) {
        const DWORD length = GetEnvironmentVariableW(name.c_str(), nullptr, 0);
        if (!length) return {};
        std::wstring value(length, L'\0');
        const DWORD copied = GetEnvironmentVariableW(name.c_str(), value.data(), length);
        if (copied == 0) return {};
        if (copied < length) {
            value.resize(copied);
            return win::utf8(value);
        }
    }
    throw std::runtime_error("environment changed during read");
#else
    const auto* value = std::getenv(key); return value ? value : "";
#endif
}
std::string environment_value(const char* key) {
    return raw_environment_value(key);
}
std::string default_socket() {
    if (auto value = raw_environment_value("SHELLSTEAD_SOCKET"); !value.empty()) return value;
    if (auto value = raw_environment_value("SHELLSTEAD_STATE_DIR"); !value.empty()) return fs_string(fs_path(value) / "shellstead.sock");
#ifdef _WIN32
    auto base = environment_value("LOCALAPPDATA"); if (base.empty()) throw std::runtime_error("LOCALAPPDATA is unset; use --socket");
    return fs_string(fs_path(base) / "shellstead" / "shellstead.sock");
#elif defined(__APPLE__)
    auto base = environment_value("HOME");
    if (!base.empty()) {
        auto candidate = base + "/Library/Application Support/shellstead/shellstead.sock";
        if (candidate.size() < 100) return candidate;
    }
    return "/tmp/shellstead-" + std::to_string(::getuid()) + "/shellstead.sock";
#else
    auto base = environment_value("XDG_RUNTIME_DIR");
    return base.empty() ? "/tmp/shellstead-" + std::to_string(::getuid()) + "/shellstead.sock" : base + "/shellstead.sock";
#endif
}
void private_directory(const std::string& path) {
    if (path.empty()) throw std::runtime_error("endpoint must have an absolute parent directory");
#ifdef _WIN32
    win::PrivateSecurity security;
    auto wide = win::wide(path);
    if (!CreateDirectoryW(wide.c_str(), security.get()) && GetLastError() != ERROR_ALREADY_EXISTS)
        throw win::error("CreateDirectory");
    const auto attrs = GetFileAttributesW(wide.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) || (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
        throw std::runtime_error("state directory must be a real directory");
#else
    const auto parent_dir = fs_path(path).parent_path();
    if (!parent_dir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parent_dir, ec);
    }
    if (::mkdir(path.c_str(), 0700) < 0 && errno != EEXIST) throw std::runtime_error("cannot create state directory: " + path);
    struct stat st{};
    if (::lstat(path.c_str(), &st) < 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid() || (st.st_mode & 0022))
        throw std::runtime_error("state directory must be owned by this user and not writable by others");
#endif
}
void write_private_file(const std::string& path, const std::string& contents) {
    auto parent = fs_string(fs_path(path).parent_path()); private_directory(parent);
    const auto temp = path + "." + random_hex(8) + ".tmp";
#ifdef _WIN32
    win::PrivateSecurity security;
    win::Handle fd(CreateFileW(win::wide(temp).c_str(), GENERIC_WRITE, 0, security.get(), CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!fd) throw win::error("CreateFile(token)");
    DWORD written = 0;
    if (!WriteFile(fd.get(), contents.data(), static_cast<DWORD>(contents.size()), &written, nullptr) || written != contents.size()) {
        fd.reset(); DeleteFileW(win::wide(temp).c_str()); throw win::error("WriteFile(token)");
    }
    if (!FlushFileBuffers(fd.get())) {
        fd.reset(); DeleteFileW(win::wide(temp).c_str()); throw win::error("FlushFileBuffers");
    }
    fd.reset();
    const auto wide_temp = win::wide(temp);
    const auto wide_path = win::wide(path);
    bool moved = false;
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (MoveFileExW(wide_temp.c_str(), wide_path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            moved = true;
            break;
        }
        const DWORD last = GetLastError();
        if (last != ERROR_ACCESS_DENIED && last != ERROR_SHARING_VIOLATION) break;
        Sleep(5);
    }
    if (!moved) {
        const DWORD last = GetLastError();
        DeleteFileW(wide_temp.c_str());
        SetLastError(last);
        throw win::error("MoveFileEx(token)");
    }
#else
    UniqueFd fd(::open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600)); // NOLINT(cppcoreguidelines-pro-type-vararg)
    if (!fd) throw std::runtime_error("cannot create token file");
    std::size_t offset = 0;
    while (offset < contents.size()) {
        const auto remaining = std::string_view(contents).substr(offset);
        auto n = ::write(fd.get(), remaining.data(), remaining.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { fd.reset(); ::unlink(temp.c_str()); throw std::runtime_error("cannot write token file"); }
        offset += static_cast<std::size_t>(n);
    }
    while (::fsync(fd.get()) < 0) {
        if (errno != EINTR) { fd.reset(); ::unlink(temp.c_str()); throw std::runtime_error("cannot sync token file"); }
    }
    fd.reset();
    if (::rename(temp.c_str(), path.c_str()) < 0) { ::unlink(temp.c_str()); throw std::runtime_error("cannot install token file"); }
    UniqueFd dir_fd(::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)); // NOLINT(cppcoreguidelines-pro-type-vararg)
    if (dir_fd) {
        while (::fsync(dir_fd.get()) < 0 && errno == EINTR) {}
    }
#endif
}
std::string read_token(const std::string& path) {
    std::string token;
#ifdef _WIN32
    std::ifstream file(fs_path(path), std::ios::binary);
    if (!std::getline(file, token)) token.clear();
#else
    UniqueFd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW)); // NOLINT(cppcoreguidelines-pro-type-vararg)
    struct stat st{};
    if (!fd || ::fstat(fd.get(), &st) < 0 || !S_ISREG(st.st_mode))
        throw std::runtime_error("invalid or unreadable bridge token file");
    std::array<char, 128> buf{};
    std::size_t total = 0;
    while (total < buf.size()) {
        const auto target = std::span<char>(buf).subspan(total);
        const auto n = ::read(fd.get(), target.data(), target.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        total += static_cast<std::size_t>(n);
    }
    std::string_view view(buf.data(), total);
    const auto nl = view.find('\n');
    if (nl != std::string_view::npos) view = view.substr(0, nl);
    if (!view.empty() && view.back() == '\r') view.remove_suffix(1);
    token.assign(view);
#endif
    if (token.size() != 64 || token.find_first_not_of("0123456789abcdef") != std::string::npos)
        throw std::runtime_error("invalid or unreadable bridge token file");
    return token;
}
int current_process_id() {
#ifdef _WIN32
    return static_cast<int>(GetCurrentProcessId());
#else
    return static_cast<int>(::getpid());
#endif
}
}
