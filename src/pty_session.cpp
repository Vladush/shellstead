#include "shellstead/pty_session.hpp"
#include <stdexcept>

namespace shellstead {
namespace {
void check(GhosttyResult result, const char* operation) {
    if (result != GHOSTTY_SUCCESS) throw std::runtime_error(std::string(operation) + ": " + std::to_string(result));
}
}
PtySession::PtySession() : process_(make_pty_process()) {
    check(ghostty_terminal_new(nullptr, &vt_, cols_, rows_), "ghostty_terminal_new");
    try {
        check(ghostty_render_state_new(nullptr, &render_), "render state");
        std::size_t lines = 20000, bytes = 32 * 1024 * 1024;
        check(ghostty_terminal_set(vt_, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_LINES, &lines), "scrollback lines");
        check(ghostty_terminal_set(vt_, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES, &bytes), "scrollback bytes");
        check(ghostty_terminal_set(vt_, GHOSTTY_TERMINAL_OPT_USERDATA, this), "userdata");
        auto reply = +[](GhosttyTerminal, void* context, const std::uint8_t* data, std::size_t length) {
            // Never block the output reader or reenter the VT engine from this callback.
            static_cast<PtySession*>(context)->write_input({reinterpret_cast<const char*>(data), length});
        };
        check(ghostty_terminal_set(vt_, GHOSTTY_TERMINAL_OPT_WRITE_PTY, reinterpret_cast<const void*>(reply)), "PTY callback");
    } catch (...) { if (render_) ghostty_render_state_free(render_); ghostty_terminal_free(vt_); vt_ = nullptr; throw; }
}
PtySession::~PtySession() { stop(); ghostty_render_state_free(render_); ghostty_terminal_free(vt_); }
void PtySession::spawn(const SpawnOptions& options, IPtyProcess::Exit on_exit) {
    if (running_.exchange(true)) throw std::runtime_error("session already running");
    try {
        if (!options.cols || !options.rows || options.cols > 32767 || options.rows > 32767)
            throw std::runtime_error("terminal dimensions must be 1..32767");
        cols_ = options.cols; rows_ = options.rows;
        check(ghostty_terminal_resize(vt_, cols_, rows_, 0, 0), "VT resize");
        process_->spawn(options, [this](std::string_view data) {
            std::lock_guard lock(vt_mutex_);
            ghostty_terminal_vt_write(vt_, reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
            ++revision_;
        }, std::move(on_exit));
        writer_ = std::thread([this] {
            for (;;) {
                std::unique_lock lock(queue_mutex_);
                queue_cv_.wait(lock, [this] { return !running_ || !queue_.empty(); });
                if (!running_) return;
                auto data = std::move(queue_.front()); queue_.pop_front(); queued_bytes_ -= data.size();
                lock.unlock();
                if (!process_->write(data)) { running_ = false; return; }
            }
        });
    } catch (...) { running_ = false; process_->stop(); throw; }
}
bool PtySession::write_input(std::string_view bytes) {
    std::lock_guard lock(queue_mutex_);
    if (!running_ || queued_bytes_ + bytes.size() > 4 * 1024 * 1024) return false;
    queue_.emplace_back(bytes); queued_bytes_ += bytes.size(); queue_cv_.notify_one(); return true;
}
std::string PtySession::dump_text(bool all) const {
    std::lock_guard lock(vt_mutex_);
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
    struct Guard { GhosttyFormatter f; ~Guard() { ghostty_formatter_free(f); } } guard{formatter};
    std::size_t length = 0;
    auto result = ghostty_formatter_format_buf(formatter, nullptr, 0, &length);
    if (result != GHOSTTY_SUCCESS && result != GHOSTTY_OUT_OF_SPACE) check(result, "formatter size");
    if (length > 48 * 1024 * 1024) throw std::runtime_error("text exceeds response budget");
    std::string text(length, '\0');
    check(ghostty_formatter_format_buf(formatter, reinterpret_cast<std::uint8_t*>(text.data()), text.size(), &length), "formatter text");
    text.resize(length); return text;
}
void PtySession::resize(std::uint16_t cols, std::uint16_t rows) {
    if (!cols || !rows || cols > 32767 || rows > 32767) throw std::runtime_error("terminal dimensions must be 1..32767");
    {
        std::lock_guard lock(vt_mutex_);
        check(ghostty_terminal_resize(vt_, cols, rows, 0, 0), "VT resize"); cols_ = cols; rows_ = rows;
        resized_ = ++revision_;
    }
    // Never hold the VT mutex across ConPTY resize; output must continue to drain.
    process_->resize(cols, rows);
}
void PtySession::stop() noexcept {
    running_ = false; queue_cv_.notify_all();
    if (writer_.joinable()) writer_.join();
    process_->stop();
    std::lock_guard lock(queue_mutex_); queue_.clear(); queued_bytes_ = 0;
}
}
