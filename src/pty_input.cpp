#include "shellstead/pty_session.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace shellstead {
namespace {
GhosttyKey key_code(std::string_view key) noexcept {
    if (key.size() == 1 && key[0] >= 'A' && key[0] <= 'Z') {
        return static_cast<GhosttyKey>(std::to_underlying(GHOSTTY_KEY_A) + key[0] - 'A');
    }
    if (key.size() == 1 && key[0] >= '0' && key[0] <= '9') {
        return static_cast<GhosttyKey>(std::to_underlying(GHOSTTY_KEY_DIGIT_0) + key[0] - '0');
    }
    static constexpr std::array<std::pair<std::string_view, GhosttyKey>, 26> keys{{
        {"Enter", GHOSTTY_KEY_ENTER}, {"Backspace", GHOSTTY_KEY_BACKSPACE}, {"Tab", GHOSTTY_KEY_TAB},
        {"Escape", GHOSTTY_KEY_ESCAPE}, {"Up", GHOSTTY_KEY_ARROW_UP}, {"Down", GHOSTTY_KEY_ARROW_DOWN},
        {"Left", GHOSTTY_KEY_ARROW_LEFT}, {"Right", GHOSTTY_KEY_ARROW_RIGHT}, {"Home", GHOSTTY_KEY_HOME},
        {"End", GHOSTTY_KEY_END}, {"Insert", GHOSTTY_KEY_INSERT}, {"Delete", GHOSTTY_KEY_DELETE},
        {"PageUp", GHOSTTY_KEY_PAGE_UP}, {"PageDown", GHOSTTY_KEY_PAGE_DOWN}, {"Space", GHOSTTY_KEY_SPACE},
        {"[", GHOSTTY_KEY_BRACKET_LEFT}, {"]", GHOSTTY_KEY_BRACKET_RIGHT}, {"\\", GHOSTTY_KEY_BACKSLASH},
        {"`", GHOSTTY_KEY_BACKQUOTE}, {";", GHOSTTY_KEY_SEMICOLON}, {"'", GHOSTTY_KEY_QUOTE},
        {",", GHOSTTY_KEY_COMMA}, {".", GHOSTTY_KEY_PERIOD}, {"/", GHOSTTY_KEY_SLASH},
        {"-", GHOSTTY_KEY_MINUS}, {"=", GHOSTTY_KEY_EQUAL},
    }};
    if (const auto it = std::ranges::find(keys, key, &std::pair<std::string_view, GhosttyKey>::first); it != keys.end()) {
        return it->second;
    }
    if (key.size() >= 2 && key[0] == 'F') {
        unsigned f = 0;
        if (parse_uint(key.substr(1), f) && f >= 1 && f <= 25) {
            return static_cast<GhosttyKey>(std::to_underlying(GHOSTTY_KEY_F1) + static_cast<int>(f) - 1);
        }
    }
    return GHOSTTY_KEY_UNIDENTIFIED;
}
} // namespace

bool PtySession::key_input(const Json& args) {
    if (!args.is_object()) throw std::runtime_error("key_input arguments must be an object");
    auto int_arg = [&](const char* name, int fallback, int min_val, int max_val) {
        const auto it = args.find(name);
        if (it == args.end()) return fallback;
        if (!it->is_number_integer()) throw std::runtime_error(std::string(name) + " must be an integer");
        if (it->is_number_unsigned()) {
            const auto raw = it->get<std::uint64_t>();
            if (std::cmp_less(raw, min_val) || std::cmp_greater(raw, max_val)) {
                throw std::runtime_error(std::string(name) + " out of range");
            }
            return static_cast<int>(raw);
        }
        const auto raw = it->get<std::int64_t>();
        if (raw < min_val || raw > max_val) throw std::runtime_error(std::string(name) + " out of range");
        return static_cast<int>(raw);
    };
    const int action = int_arg("action", 1, 0, 2);
    const std::string key = [&] {
        const auto it = args.find("key");
        if (it == args.end()) return std::string{};
        if (!it->is_string()) throw std::runtime_error("key must be a string");
        return it->get<std::string>();
    }();
    const int mods = int_arg("mods", 0, 0, std::numeric_limits<int>::max());
    const int consumed = int_arg("consumed", 0, 0, std::numeric_limits<int>::max());
    const std::uint32_t codepoint = [&]() -> std::uint32_t {
        const auto it = args.find("codepoint");
        if (it == args.end()) return 0;
        if (!it->is_number_integer()) throw std::runtime_error("codepoint must be an integer");
        if (it->is_number_unsigned()) {
            const auto raw = it->get<std::uint64_t>();
            if (raw > 0x10FFFFULL) throw std::runtime_error("codepoint out of Unicode range");
            return static_cast<std::uint32_t>(raw);
        }
        const auto raw = it->get<std::int64_t>();
        if (raw < 0 || raw > 0x10FFFF) throw std::runtime_error("codepoint out of Unicode range");
        return static_cast<std::uint32_t>(raw);
    }();
    std::string text = [&] {
        const auto it = args.find("text");
        if (it == args.end()) return std::string{};
        if (!it->is_string()) throw std::runtime_error("text must be a string");
        return it->get<std::string>();
    }();

    std::scoped_lock lock(vt_mutex_);
    UniqueCHandle<GhosttyKeyEncoder, ghostty_key_encoder_free> encoder;
    UniqueCHandle<GhosttyKeyEvent, ghostty_key_event_free> event;
    if (ghostty_key_encoder_new(nullptr, out_ptr(encoder)) != GHOSTTY_SUCCESS ||
        ghostty_key_event_new(nullptr, out_ptr(event)) != GHOSTTY_SUCCESS) {
        throw std::runtime_error("key encoder allocation failed");
    }
    ghostty_key_encoder_setopt_from_terminal(encoder.get(), vt_.get());
    ghostty_key_event_set_action(event.get(), static_cast<GhosttyKeyAction>(action));
    ghostty_key_event_set_key(event.get(), key_code(key));
    ghostty_key_event_set_mods(event.get(), mods & 63);
    ghostty_key_event_set_consumed_mods(event.get(), consumed & 63);
    ghostty_key_event_set_unshifted_codepoint(event.get(), codepoint);
    if (std::ranges::any_of(text, [](unsigned char c) { return c < 32U || c == 127U; })) text.clear();
    ghostty_key_event_set_utf8(event.get(), text.data(), text.size());
    std::size_t needed = 0;
    const auto result = ghostty_key_encoder_encode(encoder.get(), event.get(), nullptr, 0, &needed);
    if (result != GHOSTTY_SUCCESS && result != GHOSTTY_OUT_OF_SPACE) return false;
    std::string bytes;
    GhosttyResult encode_result = GHOSTTY_SUCCESS;
    bytes.resize_and_overwrite(needed, [&](char* ptr, std::size_t cap) noexcept {
        std::size_t written = cap;
        encode_result = ghostty_key_encoder_encode(encoder.get(), event.get(), ptr, cap, &written);
        return encode_result == GHOSTTY_SUCCESS ? std::min(written, cap) : 0UZ;
    });
    if (encode_result != GHOSTTY_SUCCESS) return false;
    if (bytes.empty()) return running_.load();
    return write_input(bytes);
}

bool PtySession::paste_input(std::string_view text) {
    std::scoped_lock lock(vt_mutex_);
    GhosttyTerminalModeConfig mode{GHOSTTY_MODE_BRACKETED_PASTE, false};
    if (ghostty_terminal_get(vt_.get(), GHOSTTY_TERMINAL_DATA_MODE, &mode) != GHOSTTY_SUCCESS) return false;
    // The user explicitly invoked paste. Preserve newlines, while Ghostty strips
    // framing/control bytes and applies the application's bracketed-paste mode.
    // Single-line text cannot inject a command and does not need framing; a
    // shell that reports mode 2004 but does not understand it (notably cmd.exe
    // under ConPTY) would otherwise display the markers as literal text. A
    // platform adapter can also disable framing for a specific shell.
    const bool bracketed = bracketed_paste_ && mode.value &&
        text.find_first_of("\r\n") != std::string_view::npos;
    std::string input(text);
    std::size_t written = 0;
    auto result = ghostty_paste_encode(input.data(), input.size(), bracketed, nullptr, 0, &written);
    if (result != GHOSTTY_SUCCESS && result != GHOSTTY_OUT_OF_SPACE) return false;
    std::string encoded;
    GhosttyResult encode_result = GHOSTTY_SUCCESS;
    encoded.resize_and_overwrite(written, [&](char* ptr, std::size_t cap) noexcept {
        std::size_t used = cap;
        encode_result = ghostty_paste_encode(input.data(), input.size(), bracketed, ptr, cap, &used);
        return encode_result == GHOSTTY_SUCCESS ? std::min(used, cap) : 0UZ;
    });
    if (encode_result != GHOSTTY_SUCCESS) return false;
    return write_input(encoded);
}

} // namespace shellstead
