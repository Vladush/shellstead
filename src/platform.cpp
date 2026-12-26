#ifdef __APPLE__
#define __STDC_WANT_LIB_EXT1__ 1 // NOLINT(cppcoreguidelines-macro-usage)
#endif
#include "shellstead/protocol.hpp"
#include "shellstead/raii.hpp"
#include <array>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <span>
#include <stdexcept>
#ifdef _WIN32
#include "shellstead/signal_flag.hpp"
#include "windows_util.hpp"
#include <aclapi.h>
#include <bcrypt.h>
#else
#include "posix_util.hpp"
#include <fcntl.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace shellstead {
void secure_zero(std::span<std::byte> bytes) noexcept {
    if (bytes.empty()) return;
#ifdef _WIN32
    SecureZeroMemory(bytes.data(), bytes.size());
#elif defined(__APPLE__)
    (void)::memset_s(bytes.data(), bytes.size(), 0, bytes.size());
#elif defined(__GLIBC__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    ::explicit_bzero(bytes.data(), bytes.size());
#else
    auto* volatile ptr = reinterpret_cast<volatile unsigned char*>(bytes.data());
    for (std::size_t i = 0; i < bytes.size(); ++i) ptr[i] = 0;
#endif
}

std::string redact_secrets(std::string_view text) {
    auto is_hex = [](char ch) noexcept {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
    };
    constexpr std::string_view pane_prefix = "stp1_";
    constexpr std::string_view ext_prefix = "ste1_";
    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        const auto rem = text.substr(i);
        const std::size_t prefix_len = rem.starts_with(pane_prefix) ? pane_prefix.size()
            : (rem.starts_with(ext_prefix) ? ext_prefix.size() : 0UZ);
        if (prefix_len > 0UZ) {
            std::size_t j = i + prefix_len;
            while (j < text.size() && is_hex(text.at(j))) ++j;
            if (j - (i + prefix_len) >= 16UZ) {
                out.append("[REDACTED]");
                i = j;
                continue;
            }
        }
        if (is_hex(text.at(i)) && (i == 0 || !is_hex(text.at(i - 1)))) {
            std::size_t j = i;
            while (j < text.size() && is_hex(text.at(j))) ++j;
            if (j - i >= 64UZ) {
                out.append("[REDACTED]");
                i = j;
                continue;
            }
        }
        out.push_back(text.at(i));
        ++i;
    }
    return out;
}

std::string random_hex(std::size_t count) {
    std::vector<unsigned char> bytes(count);
    const ScopeExit zero_bytes([&bytes]() noexcept {
        secure_zero(std::as_writable_bytes(std::span<unsigned char>(bytes.data(), bytes.size())));
    });
#ifdef _WIN32
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        throw std::runtime_error("BCryptGenRandom failed");
    }
#else
    const UniqueFd fd(posix::open_readonly("/dev/urandom"));
    if (!fd) throw std::runtime_error("cannot open OS random source");
    std::size_t offset = 0;
    while (offset < count) {
        const auto target = std::span<unsigned char>(bytes).subspan(offset);
        const auto n = ::read(fd.get(), target.data(), target.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::runtime_error("OS random source failed");
        offset += static_cast<std::size_t>(n);
    }
#endif
    constexpr std::string_view hex = "0123456789abcdef";
    std::string result;
    result.reserve(count * 2);
    for (auto byte : bytes) {
        result += hex.at(byte >> 4U);
        result += hex.at(byte & 15U);
    }
    return result;
}

std::string uuid() {
    auto value = random_hex(16);
    value.at(12) = '4';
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
    const auto* value = std::getenv(key);
    return value ? value : "";
#endif
}

std::string environment_value(const char* key) {
    return raw_environment_value(key);
}

std::string default_socket() {
    if (auto value = raw_environment_value("SHELLSTEAD_SOCKET"); !value.empty()) return value;
    if (auto value = raw_environment_value("SHELLSTEAD_STATE_DIR"); !value.empty()) return fs_string(fs_path(value) / "shellstead.sock");
#ifdef _WIN32
    const auto base = environment_value("LOCALAPPDATA");
    if (base.empty()) throw std::runtime_error("LOCALAPPDATA is unset; use --socket");
    return fs_string(fs_path(base) / "shellstead" / "shellstead.sock");
#elif defined(__APPLE__)
    const auto base = environment_value("HOME");
    if (!base.empty()) {
        auto candidate = base + "/Library/Application Support/shellstead/shellstead.sock";
        if (candidate.size() < 100) return candidate;
    }
    return "/tmp/shellstead-" + std::to_string(::getuid()) + "/shellstead.sock";
#else
    const auto base = environment_value("XDG_RUNTIME_DIR");
    return base.empty() ? "/tmp/shellstead-" + std::to_string(::getuid()) + "/shellstead.sock" : base + "/shellstead.sock";
#endif
}

namespace {
[[nodiscard]] bool path_exists(std::string_view path) noexcept {
    std::error_code ec;
    return std::filesystem::exists(fs_path(path), ec);
}
} // namespace

std::string default_client_endpoint() {
    const auto configured = default_socket();
    if (configured.starts_with("tcp://")) return configured;
    // A live AF_UNIX listener keeps clients on the zero-configuration path.
    // Only consult readiness metadata when that endpoint is absent; this avoids
    // letting a stale ready file redirect an explicitly configured AF_UNIX daemon.
    if (path_exists(configured)) return configured;
    const auto ready = configured + ".ready.json";
    if (path_exists(ready)) {
        try {
            return read_ready_endpoint(ready, true);
        } catch (const std::exception&) {
            // Fall through to the configured path and let the caller report a
            // transport error with the user's original endpoint.
        }
    }
    return configured;
}

std::string default_token_path() {
    if (auto value = raw_environment_value("SHELLSTEAD_TOKEN_FILE"); !value.empty()) return value;
    const auto configured = default_socket();
    if (configured.starts_with("tcp://")) return {};
    const auto parent = fs_path(configured).parent_path();
    if (parent.empty()) return {};
    auto candidate = fs_string(parent / "shellstead.token");
    return path_exists(candidate) ? candidate : std::string{};
}

#ifdef _WIN32
namespace detail {
BOOL WINAPI windows_ctrl_handler(DWORD event) noexcept {
    switch (event) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
        termination_flag().store(true, std::memory_order_relaxed);
        return TRUE;
    default:
        return FALSE;
    }
}

void install_windows_termination_handlers() noexcept {
    SetConsoleCtrlHandler(windows_ctrl_handler, TRUE);
    std::signal(SIGTERM, handle_termination_signal);
}
} // namespace detail

namespace {
[[nodiscard]] bool dacl_is_restricted(PACL dacl, PSID self_sid) {
    if (dacl == nullptr) return false;
    ACL_SIZE_INFORMATION acl_info{};
    if (!GetAclInformation(dacl, &acl_info, sizeof(acl_info), AclSizeInformation)) {
        return false;
    }
    SID_IDENTIFIER_AUTHORITY nt_auth = SECURITY_NT_AUTHORITY;
    PSID system_sid = nullptr;
    PSID admins_sid = nullptr;
    AllocateAndInitializeSid(&nt_auth, 1, SECURITY_LOCAL_SYSTEM_RID, 0, 0, 0, 0, 0, 0, 0, &system_sid);
    AllocateAndInitializeSid(&nt_auth, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &admins_sid);
    const ScopeExit free_sids([&]() noexcept {
        if (system_sid) FreeSid(system_sid);
        if (admins_sid) FreeSid(admins_sid);
    });
    for (DWORD idx = 0; idx < acl_info.AceCount; ++idx) {
        void* ace_ptr = nullptr;
        if (!GetAce(dacl, idx, &ace_ptr)) return false;
        auto* header = static_cast<PACE_HEADER>(ace_ptr);
        if (header->AceType == ACCESS_ALLOWED_ACE_TYPE) {
            auto* allowed = static_cast<PACCESS_ALLOWED_ACE>(ace_ptr);
            PSID ace_sid = &allowed->SidStart;
            const bool trusted = EqualSid(ace_sid, self_sid) ||
                (system_sid && EqualSid(ace_sid, system_sid)) ||
                (admins_sid && EqualSid(ace_sid, admins_sid));
            if (!trusted) return false;
        } else if (header->AceType == ACCESS_ALLOWED_OBJECT_ACE_TYPE ||
                   header->AceType == ACCESS_ALLOWED_CALLBACK_ACE_TYPE ||
                   header->AceType == ACCESS_ALLOWED_CALLBACK_OBJECT_ACE_TYPE) {
            return false;
        }
    }
    return true;
}

void verify_dacl_restricted(PACL dacl, PSID self_sid, const char* message) {
    if (!dacl_is_restricted(dacl, self_sid)) throw std::runtime_error(message);
}
} // namespace
#endif

void private_directory(std::string_view path) {
    if (path.empty()) throw std::runtime_error("endpoint must have an absolute parent directory");
#ifdef _WIN32
    win::PrivateSecurity security(true);
    const auto wide = win::wide(path);
    if (!CreateDirectoryW(wide.c_str(), security.get()) && GetLastError() != ERROR_ALREADY_EXISTS) {
        throw win::error("CreateDirectory");
    }
    const win::Handle dir_handle(CreateFileW(wide.c_str(), READ_CONTROL | WRITE_DAC,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!dir_handle) throw win::error("CreateFile(state directory)");
    BY_HANDLE_FILE_INFORMATION dir_info{};
    if (!GetFileInformationByHandle(dir_handle.get(), &dir_info) ||
        !(dir_info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (dir_info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        throw std::runtime_error("state directory must be a real directory");
    }
    HANDLE raw_proc_token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw_proc_token)) throw win::error("OpenProcessToken");
    const win::Handle proc_token(raw_proc_token);
    DWORD tok_size = 0;
    GetTokenInformation(proc_token.get(), TokenUser, nullptr, 0, &tok_size);
    std::vector<unsigned char> tok_buf(tok_size);
    if (!GetTokenInformation(proc_token.get(), TokenUser, tok_buf.data(), tok_size, &tok_size)) throw win::error("GetTokenInformation");
    PSID self_sid = reinterpret_cast<TOKEN_USER*>(tok_buf.data())->User.Sid; // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    std::vector<unsigned char> token_owner_buf;
    PSID token_owner_sid = nullptr;
    DWORD owner_tok_size = 0;
    GetTokenInformation(proc_token.get(), TokenOwner, nullptr, 0, &owner_tok_size);
    if (owner_tok_size > 0) {
        token_owner_buf.resize(owner_tok_size);
        if (GetTokenInformation(proc_token.get(), TokenOwner, token_owner_buf.data(), owner_tok_size, &owner_tok_size)) {
            token_owner_sid = reinterpret_cast<TOKEN_OWNER*>(token_owner_buf.data())->Owner; // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
        }
    }
    PSID owner_sid = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR raw_sd = nullptr;
    if (GetSecurityInfo(dir_handle.get(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                        &owner_sid, nullptr, &dacl, nullptr, &raw_sd) != ERROR_SUCCESS) {
        throw win::error("GetSecurityInfo(state directory)");
    }
    UniqueCHandle<PSECURITY_DESCRIPTOR, LocalFree> sd_guard(raw_sd);
    const bool owner_ok = owner_sid &&
        (EqualSid(owner_sid, self_sid) || (token_owner_sid && EqualSid(owner_sid, token_owner_sid)));
    if (!owner_ok) {
        throw std::runtime_error("state directory must be owned by this user");
    }
    if (!dacl_is_restricted(dacl, self_sid)) {
        BOOL dacl_present = FALSE;
        BOOL dacl_defaulted = FALSE;
        PACL desired_dacl = nullptr;
        if (!GetSecurityDescriptorDacl(security.get()->lpSecurityDescriptor, &dacl_present, &desired_dacl, &dacl_defaulted) ||
            !dacl_present || desired_dacl == nullptr) {
            throw win::error("GetSecurityDescriptorDacl");
        }
        if (SetSecurityInfo(dir_handle.get(), SE_FILE_OBJECT,
                            DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                            nullptr, nullptr, desired_dacl, nullptr) != ERROR_SUCCESS) {
            throw win::error("SetSecurityInfo(state directory)");
        }
        sd_guard.reset();
        owner_sid = nullptr;
        dacl = nullptr;
        raw_sd = nullptr;
        if (GetSecurityInfo(dir_handle.get(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                            &owner_sid, nullptr, &dacl, nullptr, &raw_sd) != ERROR_SUCCESS) {
            throw win::error("GetSecurityInfo(state directory)");
        }
        sd_guard.reset(raw_sd);
    }
    verify_dacl_restricted(dacl, self_sid, "state directory ACL must be explicit and not grant access to other users");
#else
    const auto parent_dir = fs_path(path).parent_path();
    if (!parent_dir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parent_dir, ec);
    }
    const std::string path_str(path);
    if (::mkdir(path_str.c_str(), 0700) < 0 && errno != EEXIST) throw std::runtime_error("cannot create state directory: " + path_str);
    struct stat st{};
    if (::lstat(path_str.c_str(), &st) < 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid() || (st.st_mode & 0077)) {
        throw std::runtime_error("state directory must be owned by this user and inaccessible to others (mode 0700)");
    }
#endif
}

void write_private_file(std::string_view path, std::string_view contents) {
    const auto parent = fs_string(fs_path(path).parent_path());
    private_directory(parent);
    const std::string path_str(path);
    const std::string temp = path_str + "." + random_hex(8) + ".tmp";
#ifdef _WIN32
    const auto wide_temp = win::wide(temp);
    const auto wide_path = win::wide(path);
    win::PrivateSecurity security;
    win::Handle fd(CreateFileW(wide_temp.c_str(), GENERIC_WRITE, 0, security.get(), CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!fd) throw win::error("CreateFile(token)");
    ScopeExit temp_guard([&]() noexcept {
        fd.reset();
        DeleteFileW(wide_temp.c_str());
    });
    DWORD written = 0;
    if (!WriteFile(fd.get(), contents.data(), static_cast<DWORD>(contents.size()), &written, nullptr) ||
        written != contents.size()) {
        throw win::error("WriteFile(token)");
    }
    if (!FlushFileBuffers(fd.get())) throw win::error("FlushFileBuffers");
    fd.reset();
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
    if (!moved) throw win::error("MoveFileEx(token)");
    temp_guard.release();
#else
    UniqueFd fd(posix::open_create_private(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!fd) throw std::runtime_error("cannot create token file");
    ScopeExit temp_guard([&]() noexcept {
        fd.reset();
        ::unlink(temp.c_str());
    });
    std::size_t offset = 0;
    while (offset < contents.size()) {
        const auto remaining = contents.substr(offset);
        const auto n = ::write(fd.get(), remaining.data(), remaining.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::runtime_error("cannot write token file");
        offset += static_cast<std::size_t>(n);
    }
    while (::fsync(fd.get()) < 0) {
        if (errno != EINTR) throw std::runtime_error("cannot sync token file");
    }
    fd.reset();
    if (::rename(temp.c_str(), path_str.c_str()) < 0) throw std::runtime_error("cannot install token file");
    temp_guard.release();
    const UniqueFd dir_fd(posix::open_directory(parent.c_str()));
    if (dir_fd) {
        while (::fsync(dir_fd.get()) < 0 && errno == EINTR) {}
    }
#endif
}

bool is_loopback_tcp_endpoint(std::string_view endpoint) noexcept {
    if (!endpoint.starts_with("tcp://")) return false;
    const std::string_view authority = endpoint.substr(6);
    std::string_view port_str;
    if (authority.starts_with("127.0.0.1:")) {
        port_str = authority.substr(10);
    } else if (authority.starts_with("[::1]:")) {
        port_str = authority.substr(6);
    } else {
        return false;
    }
    if (port_str.empty() || port_str.size() > 5) return false;
    unsigned port = 0;
    return parse_uint(port_str, port) && port >= 1 && port <= 65535;
}

std::string read_ready_endpoint(std::string_view ready_file, bool require_loopback_tcp) {
    if (ready_file.empty() || contains_nul(ready_file)) {
        throw std::runtime_error("invalid readiness metadata path");
    }
    std::string content;
#ifdef _WIN32
    const win::Handle fd(CreateFileW(win::wide(ready_file).c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!fd || GetFileType(fd.get()) != FILE_TYPE_DISK || !GetFileInformationByHandle(fd.get(), &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        throw std::runtime_error("invalid or unreadable readiness metadata file");
    }
    std::array<char, 8192> chunk{};
    while (content.size() <= request_limit) {
        DWORD n = 0;
        if (!ReadFile(fd.get(), chunk.data(), static_cast<DWORD>(chunk.size()), &n, nullptr)) {
            throw std::runtime_error("invalid or unreadable readiness metadata file");
        }
        if (n == 0) break;
        if (static_cast<std::size_t>(n) > request_limit - content.size()) {
            throw std::runtime_error("readiness metadata exceeds size limit");
        }
        content.append(chunk.data(), n);
    }
#else
    const std::string path_str(ready_file);
    const UniqueFd fd(posix::open_readonly(path_str.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW));
    struct stat st{};
    if (!fd || ::fstat(fd.get(), &st) < 0 || !S_ISREG(st.st_mode)) {
        throw std::runtime_error("invalid or unreadable readiness metadata file");
    }
    if (st.st_uid != ::geteuid() || (st.st_mode & 0077) != 0) {
        throw std::runtime_error("readiness metadata file has unsafe ownership or permissions");
    }
    std::array<char, 8192> chunk{};
    while (content.size() <= request_limit) {
        const auto n = ::read(fd.get(), chunk.data(), chunk.size());
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) throw std::runtime_error("invalid or unreadable readiness metadata file");
        if (n == 0) break;
        const auto count = static_cast<std::size_t>(n);
        if (count > request_limit - content.size()) {
            throw std::runtime_error("readiness metadata exceeds size limit");
        }
        content.append(chunk.data(), count);
    }
#endif
    const auto ready = parse_json_bounded(content);
    if (!ready.is_object() || !ready.contains("socket") || !ready.at("socket").is_string()) {
        throw std::runtime_error("readiness metadata missing socket string");
    }
    if (const auto ready_it = ready.find("ready"); ready_it != ready.end() &&
        (!ready_it->is_boolean() || !ready_it->get<bool>())) {
        throw std::runtime_error("readiness metadata reports daemon not ready");
    }
    auto endpoint = ready.at("socket").get<std::string>();
    if (require_loopback_tcp && !is_loopback_tcp_endpoint(endpoint)) {
        throw std::runtime_error("readiness metadata socket must be a loopback TCP endpoint");
    }
    return endpoint;
}

std::string read_private_file_line(std::string_view path, std::string_view error_message) {
    const std::string err(error_message);
    std::array<char, 256> buf{};
    const ScopeExit zero_buf([&buf]() noexcept {
        secure_zero(std::as_writable_bytes(std::span<char>(buf)));
    });
    std::size_t total = 0;
#ifdef _WIN32
    const win::Handle fd(CreateFileW(win::wide(path).c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!fd || GetFileType(fd.get()) != FILE_TYPE_DISK || !GetFileInformationByHandle(fd.get(), &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        throw std::runtime_error(err);
    }
    HANDLE raw_proc_token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw_proc_token)) throw win::error("OpenProcessToken");
    const win::Handle proc_token(raw_proc_token);
    DWORD tok_size = 0;
    GetTokenInformation(proc_token.get(), TokenUser, nullptr, 0, &tok_size);
    std::vector<unsigned char> tok_buf(tok_size);
    if (!GetTokenInformation(proc_token.get(), TokenUser, tok_buf.data(), tok_size, &tok_size)) throw win::error("GetTokenInformation");
    PSID self_sid = reinterpret_cast<TOKEN_USER*>(tok_buf.data())->User.Sid; // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    std::vector<unsigned char> token_owner_buf;
    PSID token_owner_sid = nullptr;
    DWORD owner_tok_size = 0;
    GetTokenInformation(proc_token.get(), TokenOwner, nullptr, 0, &owner_tok_size);
    if (owner_tok_size > 0) {
        token_owner_buf.resize(owner_tok_size);
        if (GetTokenInformation(proc_token.get(), TokenOwner, token_owner_buf.data(), owner_tok_size, &owner_tok_size)) {
            token_owner_sid = reinterpret_cast<TOKEN_OWNER*>(token_owner_buf.data())->Owner; // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
        }
    }
    PSID owner_sid = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR raw_sd = nullptr;
    if (GetSecurityInfo(fd.get(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                        &owner_sid, nullptr, &dacl, nullptr, &raw_sd) != ERROR_SUCCESS) {
        throw std::runtime_error(err);
    }
    UniqueCHandle<PSECURITY_DESCRIPTOR, LocalFree> sd_guard(raw_sd);
    const bool owner_ok = owner_sid &&
        (EqualSid(owner_sid, self_sid) || (token_owner_sid && EqualSid(owner_sid, token_owner_sid)));
    if (!owner_ok) {
        throw std::runtime_error(err);
    }
    verify_dacl_restricted(dacl, self_sid, err.c_str());
    DWORD win_total = 0;
    while (win_total < buf.size()) {
        DWORD n = 0;
        if (!ReadFile(fd.get(), buf.data() + win_total, static_cast<DWORD>(buf.size() - win_total), &n, nullptr)) {
            throw std::runtime_error(err);
        }
        if (n == 0) break;
        win_total += n;
    }
    total = static_cast<std::size_t>(win_total);
#else
    const std::string path_str(path);
    const UniqueFd fd(posix::open_readonly(path_str.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW));
    struct stat st{};
    if (!fd || ::fstat(fd.get(), &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != ::geteuid() || (st.st_mode & 0077)) {
        throw std::runtime_error(err);
    }
    while (total < buf.size()) {
        const auto target = std::span<char>(buf).subspan(total);
        const auto n = ::read(fd.get(), target.data(), target.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        total += static_cast<std::size_t>(n);
    }
#endif
    if (total == 0) {
        throw std::runtime_error(err);
    }
    std::string_view view(buf.data(), total);
    if (const auto nl = view.find('\n'); nl != std::string_view::npos) view = view.substr(0, nl);
    if (!view.empty() && view.back() == '\r') view.remove_suffix(1);
    return std::string(view);
}

std::string read_token(std::string_view path) {
    auto token = read_private_file_line(path, "invalid or unreadable bridge token file");
    if (token.size() != 64 || token.find_first_not_of("0123456789abcdef") != std::string::npos) {
        secure_zero(std::as_writable_bytes(std::span<char>(token.data(), token.size())));
        throw std::runtime_error("invalid or unreadable bridge token file");
    }
    return token;
}

int current_process_id() {
#ifdef _WIN32
    return static_cast<int>(GetCurrentProcessId());
#else
    return static_cast<int>(::getpid());
#endif
}
} // namespace shellstead
