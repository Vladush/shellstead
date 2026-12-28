#pragma once
#ifdef _WIN32
#include "shellstead/raii.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>
#include <array>
#include <filesystem>
#include <memory>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace shellstead::win {

inline std::runtime_error error(const char* operation) {
    return std::runtime_error(std::string(operation) + " failed (Win32 " + std::to_string(GetLastError()) + ")");
}

[[nodiscard]] inline std::wstring wide(std::string_view input) {
    if (input.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), nullptr, 0);
    if (size <= 0) throw error("UTF-8 conversion");
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), result.data(), size);
    return result;
}

[[nodiscard]] inline std::string utf8(std::wstring_view input) {
    if (input.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) throw error("UTF-16 conversion");
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), result.data(), size, nullptr, nullptr);
    return result;
}

class Handle {
public:
    explicit Handle(HANDLE h = INVALID_HANDLE_VALUE) noexcept : h_(h) {}
    ~Handle() noexcept { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : h_(std::exchange(other.h_, INVALID_HANDLE_VALUE)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) reset(other.release());
        return *this;
    }
    [[nodiscard]] HANDLE get() const noexcept { return h_; }
    [[nodiscard]] explicit operator bool() const noexcept { return h_ != INVALID_HANDLE_VALUE && h_ != nullptr; }
    [[nodiscard]] HANDLE release() noexcept { return std::exchange(h_, INVALID_HANDLE_VALUE); }
    void reset(HANDLE h = INVALID_HANDLE_VALUE) noexcept {
        if (h_ == h) return;
        if (*this) CloseHandle(h_);
        h_ = h;
    }

private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
};

// Protected DACL: current logon user only. Used for tokens, ownership locks, and named pipes.
class PrivateSecurity {
public:
    explicit PrivateSecurity(bool inheritable = false) {
        HANDLE raw = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) throw error("OpenProcessToken");
        Handle token(raw);
        DWORD size = 0;
        GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size);
        std::vector<unsigned char> buffer(size);
        if (!GetTokenInformation(token.get(), TokenUser, buffer.data(), size, &size)) throw error("GetTokenInformation");
        UniqueCHandle<LPWSTR, LocalFree> sid;
        if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, out_ptr(sid))) // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
            throw error("ConvertSidToStringSid");
        const std::wstring sddl = std::wstring(inheritable ? L"D:P(A;OICI;GA;;;" : L"D:P(A;;GA;;;") +
            std::wstring(sid.get()) + L")";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, out_ptr(descriptor_), nullptr))
            throw error("security descriptor");
        attributes_ = {sizeof(SECURITY_ATTRIBUTES), descriptor_.get(), FALSE};
    }

    [[nodiscard]] SECURITY_ATTRIBUTES* get() noexcept { return &attributes_; }

private:
    UniqueCHandle<PSECURITY_DESCRIPTOR, LocalFree> descriptor_;
    SECURITY_ATTRIBUTES attributes_{};
};

[[nodiscard]] inline std::wstring quote_argument(std::wstring_view arg) {
    std::wstring out = L"\"";
    std::size_t slashes = 0;
    for (wchar_t ch : arg) {
        if (ch == L'\\') {
            ++slashes;
            continue;
        }
        if (ch == L'\"') {
            out.append(slashes * 2 + 1, L'\\');
            out += ch;
        } else {
            out.append(slashes, L'\\');
            out += ch;
        }
        slashes = 0;
    }
    out.append(slashes * 2, L'\\');
    return out + L'\"';
}

// Resolve a bare executable name without searching the current working directory.
[[nodiscard]] inline std::wstring resolve_executable_no_cwd(std::string_view executable) {
    const std::wstring wexe = wide(executable);
    if (wexe.empty()) return {};
    if (wexe.find(L'\\') != std::wstring::npos || wexe.find(L'/') != std::wstring::npos ||
        (wexe.size() >= 2 && wexe[1] == L':')) {
        return std::filesystem::path(wexe).lexically_normal().wstring();
    }
    const bool has_ext = std::filesystem::path(wexe).has_extension();
    auto probe_dir = [&](std::wstring_view dir) -> std::wstring {
        if (dir.empty()) return {};
        const std::filesystem::path base(dir);
        auto check = [](const std::filesystem::path& p) {
            std::error_code ec;
            return std::filesystem::is_regular_file(p, ec);
        };
        if (has_ext) {
            const auto candidate = base / wexe;
            if (check(candidate)) return candidate.wstring();
        }
        for (const auto* ext : {L".exe", L".com", L".bat", L".cmd"}) {
            const auto candidate = base / (wexe + ext);
            if (check(candidate)) return candidate.wstring();
        }
        return {};
    };
    std::array<wchar_t, 32768> mod_path{};
    const DWORD mod_len = GetModuleFileNameW(nullptr, mod_path.data(), static_cast<DWORD>(mod_path.size()));
    if (mod_len > 0 && mod_len < mod_path.size()) {
        const auto mod_dir = std::filesystem::path(std::wstring_view(mod_path.data(), mod_len)).parent_path();
        if (auto hit = probe_dir(mod_dir.native()); !hit.empty()) return hit;
    }
    std::array<wchar_t, 32768> sysdir{};
    const DWORD syslen = GetSystemDirectoryW(sysdir.data(), static_cast<DWORD>(sysdir.size()));
    if (syslen > 0 && syslen < sysdir.size()) {
        if (auto hit = probe_dir(std::wstring_view(sysdir.data(), syslen)); !hit.empty()) return hit;
    }
    const DWORD path_len = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (path_len > 0) {
        std::wstring path_buf(path_len, L'\0');
        const DWORD copied = GetEnvironmentVariableW(L"PATH", path_buf.data(), path_len);
        if (copied > 0 && copied < path_len) {
            path_buf.resize(copied);
            for (const auto part : std::views::split(std::wstring_view(path_buf), L';')) {
                std::wstring_view dir(part);
                while (dir.size() >= 2 && dir.front() == L'"' && dir.back() == L'"') {
                    dir.remove_prefix(1);
                    dir.remove_suffix(1);
                }
                if (dir.empty() || !std::filesystem::path(dir).is_absolute()) continue;
                if (auto hit = probe_dir(dir); !hit.empty()) return hit;
            }
        }
    }
    return {};
}

} // namespace shellstead::win
#endif
