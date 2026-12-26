#include "shellstead/pty_session.hpp"
#include "byte_cast.hpp"
#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace shellstead {
namespace {
void check(GhosttyResult result, const char* operation) {
    if (result != GHOSTTY_SUCCESS) {
        throw std::runtime_error(std::string(operation) + ": " + std::to_string(std::to_underlying(result)));
    }
}

[[nodiscard]] std::int64_t steady_now_ms() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
} // namespace

PtySession::PtySession() : PtySession(make_pty_process()) {}

PtySession::PtySession(std::unique_ptr<IPtyProcess> process) : process_(std::move(process)) {
    if (!process_) throw std::invalid_argument("PTY process is required");
    check(ghostty_terminal_new(nullptr, out_ptr(vt_), cols_, rows_), "ghostty_terminal_new");
    check(ghostty_render_state_new(nullptr, out_ptr(render_)), "render state");
    std::size_t lines = 20000;
    std::size_t bytes = 32UZ * 1024UZ * 1024UZ;
    check(ghostty_terminal_set(vt_.get(), GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_LINES, &lines), "scrollback lines");
    check(ghostty_terminal_set(vt_.get(), GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES, &bytes), "scrollback bytes");
    check(ghostty_terminal_set(vt_.get(), GHOSTTY_TERMINAL_OPT_USERDATA, this), "userdata");
    auto reply = +[](GhosttyTerminal, void* context, const std::uint8_t* data, std::size_t length) noexcept {
        // Never block the output reader or reenter the VT engine from this callback.
        if (!context || (!data && length != 0)) return;
        try {
            std::ignore = static_cast<PtySession*>(context)->write_input({as_char_ptr(data), length});
        } catch (...) {}
    };
    check(ghostty_terminal_set(vt_.get(), GHOSTTY_TERMINAL_OPT_WRITE_PTY, reinterpret_cast<const void*>(reply)), "PTY callback"); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
}

PtySession::~PtySession() { stop(); }

void PtySession::set_revision_observer(std::function<void()> observer) {
    std::scoped_lock lifecycle(lifecycle_mutex_);
    if (spawned_) throw std::runtime_error("cannot set revision observer after spawn");
    on_revision_ = std::move(observer);
}

void PtySession::spawn(const SpawnOptions& options, IPtyProcess::Exit on_exit) {
    if (!options.cols || !options.rows || options.cols > 32767 || options.rows > 32767 ||
        static_cast<std::size_t>(options.cols) * static_cast<std::size_t>(options.rows) > 1'000'000UZ) {
        throw std::runtime_error("terminal dimensions must be 1..32767 (max 1,000,000 cells)");
    }
    std::scoped_lock lifecycle(lifecycle_mutex_);
    if (spawned_) throw std::runtime_error("session already spawned");
    spawned_ = true;
    {
        std::scoped_lock lock(queue_mutex_);
        running_ = true;
    }
    try {
        {
            std::scoped_lock lock(vt_mutex_);
            check(ghostty_terminal_resize(vt_.get(), options.cols, options.rows, 0, 0), "VT resize");
            cols_ = options.cols;
            rows_ = options.rows;
            bracketed_paste_ = options.bracketed_paste;
            resized_ = ++revision_;
        }
        last_output_ms_.store(steady_now_ms(), std::memory_order_relaxed);
        process_->spawn(options, [this](std::string_view data) {
            last_output_ms_.store(steady_now_ms(), std::memory_order_relaxed);
            {
                std::scoped_lock lock(vt_mutex_);
                ghostty_terminal_vt_write(vt_.get(), as_u8_ptr(data.data()), data.size());
                ++revision_;
            }
            if (on_revision_) on_revision_();
        }, std::move(on_exit));
        child_pid_.store(process_->child_pid(), std::memory_order_release);
        writer_ = std::jthread([this] {
            for (;;) {
                std::unique_lock lock(queue_mutex_);
                queue_cv_.wait(lock, [this] { return !running_ || !queue_.empty(); });
                if (!running_) return;
                auto data = std::move(queue_.front());
                queue_.pop_front();
                queued_bytes_ -= data.size();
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
    } catch (...) {
        {
            std::scoped_lock guard(queue_mutex_);
            running_ = false;
            queue_.clear();
            queued_bytes_ = 0;
        }
        process_->cancel_io();
        process_->stop();
        spawned_ = false;
        throw;
    }
}

bool PtySession::write_input(std::string_view bytes) {
    constexpr std::size_t max_queued = 4UZ * 1024UZ * 1024UZ;
    constexpr std::size_t max_queue_chunks = 65536UZ;
    std::scoped_lock lock(queue_mutex_);
    if (!running_) return false;
    if (bytes.empty()) return true;
    if (queue_.size() >= max_queue_chunks || bytes.size() > max_queued || queued_bytes_ > max_queued - bytes.size()) {
        return false;
    }
    queue_.emplace_back(bytes);
    queued_bytes_ += bytes.size();
    queue_cv_.notify_one();
    return true;
}

std::uint64_t PtySession::revision() const noexcept {
    std::scoped_lock lock(vt_mutex_);
    return revision_;
}

std::uint64_t PtySession::idle_ms() const noexcept {
    const auto last = last_output_ms_.load(std::memory_order_relaxed);
    if (last <= 0) return 0;
    const auto now = steady_now_ms();
    return now > last ? static_cast<std::uint64_t>(now - last) : 0ULL;
}

std::pair<std::uint16_t, std::uint16_t> PtySession::size() const noexcept {
    std::scoped_lock lock(vt_mutex_);
    return {cols_, rows_};
}

std::string PtySession::dump_text(bool all) const {
    std::scoped_lock lock(vt_mutex_);
    GhosttySelection selection{};
    selection.size = sizeof(selection);
    if (!all) {
        GhosttyPoint start{}, end{};
        start.tag = end.tag = GHOSTTY_POINT_TAG_VIEWPORT;
        end.value.coordinate = {static_cast<std::uint16_t>(cols_ - 1), static_cast<std::uint32_t>(rows_ - 1)};
        check(ghostty_terminal_grid_ref(vt_.get(), start, &selection.start), "viewport start");
        check(ghostty_terminal_grid_ref(vt_.get(), end, &selection.end), "viewport end");
    }
    GhosttyFormatterTerminalOptions options{};
    options.size = sizeof(options);
    options.emit = GHOSTTY_FORMATTER_FORMAT_PLAIN;
    options.unwrap = false;
    options.trim = true;
    options.selection = all ? nullptr : &selection;
    UniqueCHandle<GhosttyFormatter, ghostty_formatter_free> formatter;
    check(ghostty_formatter_terminal_new(nullptr, out_ptr(formatter), vt_.get(), options), "formatter new");
    std::size_t length = 0;
    const auto result = ghostty_formatter_format_buf(formatter.get(), nullptr, 0, &length);
    if (result != GHOSTTY_SUCCESS && result != GHOSTTY_OUT_OF_SPACE) check(result, "formatter size");
    if (length > 48UZ * 1024UZ * 1024UZ) throw std::runtime_error("text exceeds response budget");
    std::string text;
    GhosttyResult format_result = GHOSTTY_SUCCESS;
    text.resize_and_overwrite(length, [&](char* ptr, std::size_t cap) noexcept {
        std::size_t written = cap;
        format_result = ghostty_formatter_format_buf(formatter.get(), as_u8_ptr(ptr), cap, &written);
        return format_result == GHOSTTY_SUCCESS ? std::min(written, cap) : 0UZ;
    });
    check(format_result, "formatter text");
    return text;
}

void PtySession::resize(std::uint16_t cols, std::uint16_t rows) {
    if (!cols || !rows || cols > 32767 || rows > 32767 ||
        static_cast<std::size_t>(cols) * static_cast<std::size_t>(rows) > 1'000'000UZ) {
        throw std::runtime_error("terminal dimensions must be 1..32767 (max 1,000,000 cells)");
    }
    std::scoped_lock lifecycle(lifecycle_mutex_);
    if (!running_) return;
    {
        std::scoped_lock lock(vt_mutex_);
        if (cols == cols_ && rows == rows_) return;
    }
    // Resize the OS backend first and drain must remain unlocked from vt_mutex_.
    process_->resize(cols, rows);
    {
        std::scoped_lock lock(vt_mutex_);
        check(ghostty_terminal_resize(vt_.get(), cols, rows, 0, 0), "VT resize");
        cols_ = cols;
        rows_ = rows;
        resized_ = ++revision_;
    }
    if (on_revision_) on_revision_();
}

void PtySession::set_theme(bool light) {
    {
        std::scoped_lock lock(vt_mutex_);
        GhosttyColorRgb foreground = light ? GhosttyColorRgb{23, 32, 46} : GhosttyColorRgb{228, 233, 242};
        GhosttyColorRgb background = light ? GhosttyColorRgb{244, 245, 247} : GhosttyColorRgb{16, 21, 30};
        check(ghostty_terminal_set(vt_.get(), GHOSTTY_TERMINAL_OPT_COLOR_FOREGROUND, &foreground), "theme foreground");
        check(ghostty_terminal_set(vt_.get(), GHOSTTY_TERMINAL_OPT_COLOR_BACKGROUND, &background), "theme background");
        check(ghostty_terminal_set(vt_.get(), GHOSTTY_TERMINAL_OPT_COLOR_CURSOR, &foreground), "theme cursor");
        resized_ = ++revision_;
    }
    if (on_revision_) on_revision_();
}

void PtySession::stop() noexcept {
    std::scoped_lock lifecycle(lifecycle_mutex_);
    {
        std::scoped_lock lock(queue_mutex_);
        running_ = false;
    }
    queue_cv_.notify_all();
    process_->cancel_io();
    if (writer_.joinable()) writer_.join();
    process_->stop();
    std::scoped_lock lock(queue_mutex_);
    queue_.clear();
    queued_bytes_ = 0;
}

} // namespace shellstead
