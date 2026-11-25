#include "shellstead/pty_session.hpp"
#include <algorithm>
#include <map>
#include <stdexcept>

namespace shellstead {
namespace {
GhosttyKey key_code(const std::string& key) {
    if (key.size() == 1 && key[0] >= 'A' && key[0] <= 'Z') return static_cast<GhosttyKey>(GHOSTTY_KEY_A + key[0] - 'A');
    if (key.size() == 1 && key[0] >= '0' && key[0] <= '9') return static_cast<GhosttyKey>(GHOSTTY_KEY_DIGIT_0 + key[0] - '0');
    static const std::map<std::string, GhosttyKey> keys = {
        {"Enter",GHOSTTY_KEY_ENTER},{"Backspace",GHOSTTY_KEY_BACKSPACE},{"Tab",GHOSTTY_KEY_TAB},
        {"Escape",GHOSTTY_KEY_ESCAPE},{"Up",GHOSTTY_KEY_ARROW_UP},{"Down",GHOSTTY_KEY_ARROW_DOWN},
        {"Left",GHOSTTY_KEY_ARROW_LEFT},{"Right",GHOSTTY_KEY_ARROW_RIGHT},{"Home",GHOSTTY_KEY_HOME},
        {"End",GHOSTTY_KEY_END},{"Insert",GHOSTTY_KEY_INSERT},{"Delete",GHOSTTY_KEY_DELETE},
        {"PageUp",GHOSTTY_KEY_PAGE_UP},{"PageDown",GHOSTTY_KEY_PAGE_DOWN},{"Space",GHOSTTY_KEY_SPACE},
        {"[",GHOSTTY_KEY_BRACKET_LEFT},{"]",GHOSTTY_KEY_BRACKET_RIGHT},{"\\",GHOSTTY_KEY_BACKSLASH},
        {"`",GHOSTTY_KEY_BACKQUOTE},{";",GHOSTTY_KEY_SEMICOLON},{"'",GHOSTTY_KEY_QUOTE},
        {",",GHOSTTY_KEY_COMMA},{".",GHOSTTY_KEY_PERIOD},{"/",GHOSTTY_KEY_SLASH},
        {"-",GHOSTTY_KEY_MINUS},{"=",GHOSTTY_KEY_EQUAL}
    };
    if (auto it = keys.find(key); it != keys.end()) return it->second;
    if (key.size() >= 2 && key[0] == 'F') {
        try { int f = std::stoi(key.substr(1)); if (f >= 1 && f <= 25) return static_cast<GhosttyKey>(GHOSTTY_KEY_F1 + f - 1); } catch (...) {}
    }
    return GHOSTTY_KEY_UNIDENTIFIED;
}
}
bool PtySession::key_input(const Json& args) {
    std::scoped_lock lock(vt_mutex_);
    struct Guard {
        GhosttyKeyEncoder encoder = nullptr;
        GhosttyKeyEvent event = nullptr;
        Guard() = default;
        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;
        Guard(Guard&&) = delete;
        Guard& operator=(Guard&&) = delete;
        ~Guard() { ghostty_key_event_free(event); ghostty_key_encoder_free(encoder); }
    } guard;
    auto& encoder = guard.encoder;
    auto& event = guard.event;
    if (ghostty_key_encoder_new(nullptr, &encoder) != GHOSTTY_SUCCESS ||
        ghostty_key_event_new(nullptr, &event) != GHOSTTY_SUCCESS) throw std::runtime_error("key encoder allocation failed");
    ghostty_key_encoder_setopt_from_terminal(encoder, vt_);
    int action = args.value("action", 1); if (action < 0 || action > 2) throw std::runtime_error("invalid key action");
    ghostty_key_event_set_action(event, static_cast<GhosttyKeyAction>(action));
    ghostty_key_event_set_key(event, key_code(args.value("key", std::string{})));
    ghostty_key_event_set_mods(event, args.value("mods", 0) & 63);
    ghostty_key_event_set_consumed_mods(event, args.value("consumed", 0) & 63);
    ghostty_key_event_set_unshifted_codepoint(event, args.value("codepoint", 0u));
    auto text = args.value("text", std::string{});
    if (std::ranges::any_of(text, [](unsigned char c) { return c < 32U || c == 127U; })) text.clear();
    ghostty_key_event_set_utf8(event, text.data(), text.size());
    std::size_t needed = 0;
    const auto result = ghostty_key_encoder_encode(encoder, event, nullptr, 0, &needed);
    if (result != GHOSTTY_SUCCESS && result != GHOSTTY_OUT_OF_SPACE) return false;
    std::string bytes(needed, '\0');
    if (ghostty_key_encoder_encode(encoder, event, bytes.data(), bytes.size(), &needed) != GHOSTTY_SUCCESS) return false;
    bytes.resize(needed); return bytes.empty() || write_input(bytes);
}
bool PtySession::paste_input(std::string text) {
    std::scoped_lock lock(vt_mutex_);
    GhosttyTerminalModeConfig mode{GHOSTTY_MODE_BRACKETED_PASTE, false};
    if (ghostty_terminal_get(vt_, GHOSTTY_TERMINAL_DATA_MODE, &mode) != GHOSTTY_SUCCESS) return false;
    // The user explicitly invoked paste. Preserve newlines, while Ghostty strips
    // framing/control bytes and applies the application's bracketed-paste mode.
    std::string encoded(text.size() + 16, '\0'); std::size_t written = 0;
    auto result = ghostty_paste_encode(text.data(), text.size(), mode.value, encoded.data(), encoded.size(), &written);
    if (result == GHOSTTY_OUT_OF_SPACE) {
        encoded.resize(written);
        result = ghostty_paste_encode(text.data(), text.size(), mode.value, encoded.data(), encoded.size(), &written);
    }
    if (result != GHOSTTY_SUCCESS) return false;
    encoded.resize(written); return write_input(encoded);
}
}
