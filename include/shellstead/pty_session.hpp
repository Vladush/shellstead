#pragma once
#include "shellstead/protocol.hpp"
#include "shellstead/raii.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <ghostty/vt.h>

namespace shellstead {
struct SpawnOptions {
    // argv, not a shell command string. Explicitly invoke a shell for shell syntax.
    std::vector<std::string> argv;
    std::string cwd;
    std::map<std::string, std::string> environment;
    std::uint16_t cols = 80, rows = 24;
    // ConPTY reports bracketed-paste mode even for cmd.exe, which does not
    // consume the framing bytes. Platform adapters can opt out per shell.
    bool bracketed_paste = true;
};
enum class PtyWriteStatus : std::uint8_t { Ok, TimedOut, Cancelled, Closed };
struct PtyWriteResult {
    PtyWriteStatus status = PtyWriteStatus::Closed;
    std::size_t written = 0;
};
struct WheelResult {
    std::string route;
    int rows = 0;
    bool ok = true;
    std::string error;
    std::string code;
};
class IPtyProcess {
public:
    using Output = std::function<void(std::string_view)>;
    using Exit = std::function<void(int)>;
    virtual ~IPtyProcess() = default;
    IPtyProcess(const IPtyProcess&) = delete;
    IPtyProcess& operator=(const IPtyProcess&) = delete;
    IPtyProcess(IPtyProcess&&) = delete;
    IPtyProcess& operator=(IPtyProcess&&) = delete;
protected:
    IPtyProcess() = default;
public:
    virtual void spawn(const SpawnOptions&, Output, Exit) = 0;
    // Called only by the session's dedicated input writer; bounded/cancellable.
    [[nodiscard]] virtual PtyWriteResult write(std::string_view) = 0;
    virtual void resize(std::uint16_t, std::uint16_t) = 0;
    // Wake blocked input without closing handles or stopping the output reader.
    // The session joins its writer before calling stop() to release resources.
    virtual void cancel_io() noexcept = 0;
    virtual void stop() noexcept = 0;
    [[nodiscard]] virtual int child_pid() const noexcept { return -1; }
};
std::unique_ptr<IPtyProcess> make_pty_process();

class PtySession {
public:
    enum class FrameFormat : std::uint8_t { Cells, Runs };
    struct FrameCell {
        std::string text;
        std::uint32_t fg = 0;
        std::uint32_t bg = 0;
        std::uint8_t flags = 0;
        std::uint8_t wide = 0;
    };
    struct FrameRow {
        std::vector<FrameCell> cells;
        Json legacy_json;
        Json runs_json;
        std::size_t legacy_bytes = 0;
        std::size_t runs_bytes = 0;
        bool legacy_valid = false;
        bool runs_valid = false;
    };

    PtySession();
    explicit PtySession(std::unique_ptr<IPtyProcess>);
    ~PtySession();
    PtySession(const PtySession&) = delete;
    PtySession& operator=(const PtySession&) = delete;
    PtySession(PtySession&&) = delete;
    PtySession& operator=(PtySession&&) = delete;
    void spawn(const SpawnOptions&, IPtyProcess::Exit on_exit = {});
    void set_revision_observer(std::function<void()> observer);
    [[nodiscard]] bool write_input(std::string_view);
    [[nodiscard]] bool key_input(const Json&);
    [[nodiscard]] bool paste_input(std::string_view);
    [[nodiscard]] WheelResult wheel_input(const Json& args, bool pane_alive = true);
    [[nodiscard]] std::string dump_text(bool all = false) const;
    [[nodiscard]] std::uint64_t revision() const noexcept;
    [[nodiscard]] std::uint64_t idle_ms() const noexcept;
    [[nodiscard]] int pid() const noexcept { return child_pid_.load(std::memory_order_acquire); }
    [[nodiscard]] std::pair<std::uint16_t, std::uint16_t> size() const noexcept;
    [[nodiscard]] Json frame(std::uint64_t since = 0, FrameFormat format = FrameFormat::Cells);
    void scroll(int rows);
    void set_theme(bool light);
    void resize(std::uint16_t, std::uint16_t);
    void stop() noexcept;
private:
    std::unique_ptr<IPtyProcess> process_;
    // Backend lifecycle calls never overlap. Do not acquire this from VT callbacks:
    // stop/resize may depend on the output reader continuing to drain.
    std::mutex lifecycle_mutex_;
    bool spawned_ = false;
    std::atomic<int> child_pid_{-1};
    UniqueCHandle<GhosttyTerminal, ghostty_terminal_free> vt_;
    UniqueCHandle<GhosttyRenderState, ghostty_render_state_free> render_;
    std::uint64_t revision_ = 1, captured_ = 0, resized_ = 1;
    std::uint32_t default_fg_ = 0xE4E9F2U, default_bg_ = 0x10151EU;
    std::vector<FrameRow> render_rows_;
    std::vector<std::uint64_t> row_revisions_;
    Json cursor_;
    mutable std::mutex vt_mutex_;
    std::uint16_t cols_ = 80, rows_ = 24;
    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::deque<std::string> queue_;
    std::size_t queued_bytes_ = 0;
    std::atomic<bool> running_{false};
    std::atomic<std::int64_t> last_output_ms_{0};
    bool bracketed_paste_ = true;
    std::function<void()> on_revision_;
    std::jthread writer_;
};
}
