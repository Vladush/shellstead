#include "shellstead/protocol.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#ifdef _WIN32
#include "windows_util.hpp"
#include <bcrypt.h>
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
    int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) throw std::runtime_error("cannot open OS random source");
    std::size_t offset = 0;
    while (offset < count) {
        auto n = ::read(fd, bytes.data() + offset, count - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ::close(fd); throw std::runtime_error("OS random source failed"); }
        offset += static_cast<std::size_t>(n);
    }
    ::close(fd);
#endif
    const char* hex = "0123456789abcdef";
    std::string result; result.reserve(count * 2);
    for (auto byte : bytes) { result += hex[byte >> 4]; result += hex[byte & 15]; }
    return result;
}
std::string uuid() {
    auto value = random_hex(16); value[12] = '4';
    value[16] = "89ab"[std::string_view("0123456789abcdef").find(value[16]) & 3];
    return value.substr(0, 8) + "-" + value.substr(8, 4) + "-" + value.substr(12, 4) + "-" + value.substr(16, 4) + "-" + value.substr(20);
}
static std::string raw_environment_value(const char* key) {
#ifdef _WIN32
    auto name = win::wide(key);
    DWORD length = GetEnvironmentVariableW(name.c_str(), nullptr, 0);
    if (!length) return {};
    std::wstring value(length, L'\0');
    DWORD copied = GetEnvironmentVariableW(name.c_str(), value.data(), length);
    if (copied >= length) throw std::runtime_error("environment changed during read");
    value.resize(copied); return win::utf8(value);
#else
    const auto* value = std::getenv(key); return value ? value : "";
#endif
}
std::string environment_value(const char* key) {
    auto value = raw_environment_value(key);
    if (value.empty() && std::string_view(key).starts_with("SHELLSTEAD_"))
        value = raw_environment_value(("AGTERM_" + std::string(key + 11)).c_str());
    return value;
}
std::string default_socket() {
    // Explicit new configuration wins as a family; legacy state keeps its filename.
    if (auto value = raw_environment_value("SHELLSTEAD_SOCKET"); !value.empty()) return value;
    if (auto value = raw_environment_value("SHELLSTEAD_STATE_DIR"); !value.empty()) return fs_string(fs_path(value) / "shellstead.sock");
    if (auto value = raw_environment_value("AGTERM_SOCKET"); !value.empty()) return value;
    if (auto value = raw_environment_value("AGTERM_STATE_DIR"); !value.empty()) return fs_string(fs_path(value) / "agterm.sock");
#ifdef _WIN32
    auto base = environment_value("LOCALAPPDATA"); if (base.empty()) throw std::runtime_error("LOCALAPPDATA is unset; use --socket");
    return fs_string(fs_path(base) / "shellstead" / "shellstead.sock");
#elif defined(__APPLE__)
    auto base = environment_value("HOME");
    return base.empty() ? "/tmp/shellstead/shellstead.sock" : base + "/Library/Application Support/shellstead/shellstead.sock";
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
    fd.reset();
    if (!MoveFileExW(win::wide(temp).c_str(), win::wide(path).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(win::wide(temp).c_str()); throw win::error("MoveFileEx(token)");
    }
#else
    int fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) throw std::runtime_error("cannot create token file");
    std::size_t offset = 0;
    while (offset < contents.size()) {
        auto n = ::write(fd, contents.data() + offset, contents.size() - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ::close(fd); ::unlink(temp.c_str()); throw std::runtime_error("cannot write token file"); }
        offset += static_cast<std::size_t>(n);
    }
    ::close(fd);
    if (::rename(temp.c_str(), path.c_str()) < 0) { ::unlink(temp.c_str()); throw std::runtime_error("cannot install token file"); }
#endif
}
std::string read_token(const std::string& path) {
    std::ifstream file(fs_path(path), std::ios::binary); std::string token;
    if (!std::getline(file, token) || token.size() != 64 || token.find_first_not_of("0123456789abcdef") != std::string::npos)
        throw std::runtime_error("invalid or unreadable bridge token file");
    return token;
}
}
