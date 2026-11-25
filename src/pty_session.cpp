#include "shellstead/pty_session.hpp"
#include <cstdint>
#include <stdexcept>

namespace shellstead {
namespace {
const std::uint8_t* as_u8_bytes(const char* data) noexcept {
    return reinterpret_cast<const std::uint8_t*>(data); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
}
std::uint8_t* as_u8_bytes(char* data) noexcept {
    return reinterpret_cast<std::uint8_t*>(data); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
}
const char* as_chars(const std::uint8_t* data) noexcept {
    return reinterpret_cast<const char*>(data); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
}
void check(GhosttyResult result, const char* operation) {
    if (result != GHOSTTY_SUCCESS) throw std::runtime_error(std::string(operation) + ": " + std::to_string(result));
}
}
PtySession::PtySession() : PtySession(make_pty_process()) {}
PtySession::PtySession(std::unique_ptr<IPtyProcess> process) : process_(std::move(process)) {
    if (!process_) throw std::invalid_argument("PTY process is required");
    check(ghostty_terminal_new(nullptr, &vt_, cols_, rows_), "ghostty_terminal_new");
    try {
        check(ghostty_render_state_new(nullptr, &render_), "render state");
        std::size_t lines = 20000, bytes = 32UZ * 1024UZ * 1024UZ;
        check(ghostty_terminal_set(vt_, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_LINES, &lines), "scrollback lines");
        check(ghostty_terminal_set(vt_, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES, &bytes), "scrollback bytes");
        check(ghostty_terminal_set(vt_, GHOSTTY_TERMINAL_OPT_USERDATA, this), "userdata");
        auto reply = +[](GhosttyTerminal, void* context, const std::uint8_t* data, std::size_t length) noexcept {
            // Never block the output reader or reenter the VT engine from this callback.
            if (!context || (!data && length != 0)) return;
            try {
                static_cast<PtySession*>(context)->write_input({as_chars(data), length});
            } catch (...) {}
        };
        check(ghostty_terminal_set(vt_, GHOSTTY_TERMINAL_OPT_WRITE_PTY, reinterpret_cast<const void*>(reply)), "PTY callback"); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    } catch (...) { if (render_) ghostty_render_state_free(render_); ghostty_terminal_free(vt_); vt_ = nullptr; throw; }
}
PtySession::~PtySession() { stop(); ghostty_render_state_free(render_); ghostty_terminal_free(vt_); }
void PtySession::spawn(const SpawnOptions& options, IPtyProcess::Exit on_exit) {
    std::scoped_lock lifecycle(lifecycle_mutex_);
    if (spawned_) throw std::runtime_error("session already spawned");
    spawned_ = true;
    running_ = true;
    try {
        if (!options.cols || !options.rows || options.cols > 32767 || options.rows > 32767 ||
            static_cast<std::size_t>(options.cols) * static_cast<std::size_t>(options.rows) > 1'000'000UZ)
            throw std::runtime_error("terminal dimensions must be 1..32767 (max 1,000,000 cells)");
        {
            std::scoped_lock lock(vt_mutex_);
            cols_ = options.cols; rows_ = options.rows;
            check(ghostty_terminal_resize(vt_, cols_, rows_, 0, 0), "VT resize");
        }
        process_->spawn(options, [this](std::string_view data) {
            std::scoped_lock lock(vt_mutex_);
            ghostty_terminal_vt_write(vt_, as_u8_bytes(data.data()), data.size());
            ++revision_;
        }, std::move(on_exit));
        writer_ = std::jthread([this] {
            for (;;) {
                std::unique_lock lock(queue_mutex_);
                queue_cv_.wait(lock, [this] { return !running_ || !queue_.empty(); });
                if (!running_) return;
                auto data = std::move(queue_.front()); queue_.pop_front(); queued_bytes_ -= data.size();
                lock.unlock();
                std::size_t offset = 0;
                while (offset < data.size() && running_) {
                    const auto result = process_->write(std::string_view(data).substr(offset));
                    offset += result.written;
                    if (result.status == PtyWriteStatus::Ok) break;
                    if (result.status == PtyWriteStatus::TimedOut) continue;
                    std::scoped_lock guard(queue_mutex_);
                    running_ = false;
                    return;
                }
            }
        });
    } catch (...) { { std::scoped_lock guard(queue_mutex_); running_ = false; } process_->cancel_io(); process_->stop(); throw; }
}
bool PtySession::write_input(std::string_view bytes) {
    constexpr std::size_t max_queued = 4UZ * 1024UZ * 1024UZ;
    std::scoped_lock lock(queue_mutex_);
    if (!running_ || bytes.size() > max_queued || queued_bytes_ > max_queued - bytes.size()) return false;
    queue_.emplace_back(bytes); queued_bytes_ += bytes.size(); queue_cv_.notify_one(); return true;
}
std::string PtySession::dump_text(bool all) const {
    std::scoped_lock lock(vt_mutex_);
    GhosttySelection selection{}; selection.size = sizeof(selection);
    if (!all) {
        GhosttyPoint start{}, end{};
        start.tag = end.tag = GHOSTTY_POINT_TAG_VIEWPORT;
        end.value.coordinate = {static_cast<std::uint16_t>(cols_ - 1), static_cast<std::uint32_t>(rows_ - 1)};
        check(ghostty_terminal_grid_ref(vt_, start, &selection.start), "viewport start");
        check(ghostty_terminal_grid_ref(vt_, end, &selection.end), "viewport end");
    }
    GhosttyFormatterTerminalOptions options{};
    options.size = sizeof(options); options.emit = GHOSTTY_FORMATTER_FORMAT_PLAIN;
    options.unwrap = false; options.trim = true; options.selection = all ? nullptr : &selection;
    GhosttyFormatter formatter = nullptr;
    check(ghostty_formatter_terminal_new(nullptr, &formatter, vt_, options), "formatter new");
    struct Guard {
        GhosttyFormatter f = nullptr;
        explicit Guard(GhosttyFormatter value) : f(value) {}
        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;
        Guard(Guard&&) = delete;
        Guard& operator=(Guard&&) = delete;
        ~Guard() { ghostty_formatter_free(f); }
    } guard{formatter};
    std::size_t length = 0;
    auto result = ghostty_formatter_format_buf(formatter, nullptr, 0, &length);
    if (result != GHOSTTY_SUCCESS && result != GHOSTTY_OUT_OF_SPACE) check(result, "formatter size");
    if (length > 48UZ * 1024UZ * 1024UZ) throw std::runtime_error("text exceeds response budget");
    std::string text(length, '\0');
    check(ghostty_formatter_format_buf(formatter, as_u8_bytes(text.data()), text.size(), &length), "formatter text");
    text.resize(length); return text;
}
void PtySession::resize(std::uint16_t cols, std::uint16_t rows) {
    if (!cols || !rows || cols > 32767 || rows > 32767 ||
        static_cast<std::size_t>(cols) * static_cast<std::size_t>(rows) > 1'000'000UZ)
        throw std::runtime_error("terminal dimensions must be 1..32767 (max 1,000,000 cells)");
    std::scoped_lock lifecycle(lifecycle_mutex_);
    if (!running_) return;
    // Resize the OS backend first and drain must remain unlocked from vt_mutex_.
    process_->resize(cols, rows);
    {
        std::scoped_lock lock(vt_mutex_);
        check(ghostty_terminal_resize(vt_, cols, rows, 0, 0), "VT resize"); cols_ = cols; rows_ = rows;
        resized_ = ++revision_;
    }
}
void PtySession::set_theme(bool light) {
    std::scoped_lock lock(vt_mutex_);
    GhosttyColorRgb foreground = light ? GhosttyColorRgb{23, 32, 46} : GhosttyColorRgb{228, 233, 242};
    GhosttyColorRgb background = light ? GhosttyColorRgb{244, 245, 247} : GhosttyColorRgb{16, 21, 30};
    check(ghostty_terminal_set(vt_, GHOSTTY_TERMINAL_OPT_COLOR_FOREGROUND, &foreground), "theme foreground");
    check(ghostty_terminal_set(vt_, GHOSTTY_TERMINAL_OPT_COLOR_BACKGROUND, &background), "theme background");
    check(ghostty_terminal_set(vt_, GHOSTTY_TERMINAL_OPT_COLOR_CURSOR, &foreground), "theme cursor");
    resized_ = ++revision_;
}
void PtySession::stop() noexcept {
    std::scoped_lock lifecycle(lifecycle_mutex_);
    { std::scoped_lock lock(queue_mutex_); running_ = false; }
    queue_cv_.notify_all();
    process_->cancel_io();
    if (writer_.joinable()) writer_.join();
    process_->stop();
    std::scoped_lock lock(queue_mutex_); queue_.clear(); queued_bytes_ = 0;
}
}
