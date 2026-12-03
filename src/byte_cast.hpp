#pragma once
#include <cstdint>

namespace shellstead {

inline const std::uint8_t* as_u8_ptr(const char* data) noexcept {
    return reinterpret_cast<const std::uint8_t*>(data); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
}

inline std::uint8_t* as_u8_ptr(char* data) noexcept {
    return reinterpret_cast<std::uint8_t*>(data); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
}

inline const char* as_char_ptr(const std::uint8_t* data) noexcept {
    return reinterpret_cast<const char*>(data); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
}

} // namespace shellstead
