#pragma once
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
namespace shellstead::win {
inline std::runtime_error error(const char* operation) {
    return std::runtime_error(std::string(operation) + " failed (Win32 " + std::to_string(GetLastError()) + ")");
}
inline std::wstring wide(const std::string& input) {
    if (input.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), nullptr, 0);
    if (size <= 0) throw error("UTF-8 conversion");
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), result.data(), size);
    return result;
}
inline std::string utf8(const std::wstring& input) {
    if (input.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) throw error("UTF-16 conversion");
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), result.data(), size, nullptr, nullptr);
    return result;
}
class Handle {
public:
    explicit Handle(HANDLE h = INVALID_HANDLE_VALUE) : h_(h) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : h_(std::exchange(other.h_, INVALID_HANDLE_VALUE)) {}
    Handle& operator=(Handle&& other) noexcept { reset(std::exchange(other.h_, INVALID_HANDLE_VALUE)); return *this; }
    HANDLE get() const { return h_; }
    explicit operator bool() const { return h_ != INVALID_HANDLE_VALUE && h_ != nullptr; }
    void reset(HANDLE h = INVALID_HANDLE_VALUE) { if (*this) CloseHandle(h_); h_ = h; }
private: HANDLE h_;
};
// Protected DACL: current logon user only. Used for tokens, ownership locks, and named pipes.
class PrivateSecurity {
public:
    PrivateSecurity() {
        HANDLE raw = nullptr; if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) throw error("OpenProcessToken");
        Handle token(raw); DWORD size = 0;
        GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size);
        std::vector<unsigned char> buffer(size);
        if (!GetTokenInformation(token.get(), TokenUser, buffer.data(), size, &size)) throw error("GetTokenInformation");
        struct LocalGuard {
            LPWSTR ptr = nullptr;
            ~LocalGuard() { if (ptr) LocalFree(ptr); }
            LocalGuard() = default;
            LocalGuard(const LocalGuard&) = delete;
            LocalGuard& operator=(const LocalGuard&) = delete;
            LocalGuard(LocalGuard&&) = delete;
            LocalGuard& operator=(LocalGuard&&) = delete;
        } sid;
        if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &sid.ptr)) throw error("ConvertSidToStringSid"); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
        std::wstring sddl = L"D:P(A;;GA;;;" + std::wstring(sid.ptr) + L")";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor_, nullptr))
            throw error("security descriptor");
        attributes_ = {sizeof(SECURITY_ATTRIBUTES), descriptor_, FALSE};
    }
    ~PrivateSecurity() { LocalFree(descriptor_); }
    PrivateSecurity(const PrivateSecurity&) = delete;
    PrivateSecurity& operator=(const PrivateSecurity&) = delete;
    PrivateSecurity(PrivateSecurity&&) = delete;
    PrivateSecurity& operator=(PrivateSecurity&&) = delete;
    SECURITY_ATTRIBUTES* get() { return &attributes_; }
private:
    PSECURITY_DESCRIPTOR descriptor_ = nullptr;
    SECURITY_ATTRIBUTES attributes_{};
};
inline std::wstring quote_argument(const std::wstring& arg) {
    std::wstring out = L"\""; std::size_t slashes = 0;
    for (wchar_t ch : arg) {
        if (ch == L'\\') { ++slashes; continue; }
        if (ch == L'\"') { out.append(slashes * 2 + 1, L'\\'); out += ch; }
        else { out.append(slashes, L'\\'); out += ch; }
        slashes = 0;
    }
    out.append(slashes * 2, L'\\'); return out + L'\"';
}
}
#endif
