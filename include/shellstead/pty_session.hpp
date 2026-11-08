#pragma once
#include "shellstead/protocol.hpp"
#include <atomic>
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
};
class IPtyProcess {
public:
    using Output = std::function<void(std::string_view)>;
    using Exit = std::function<void(int)>;
    virtual ~IPtyProcess() = default;
    virtual void spawn(const SpawnOptions&, Output, Exit) = 0;
    // Called only by the session's dedicated input writer; bounded/cancellable.
    virtual bool write(std::string_view) = 0;
    virtual void resize(std::uint16_t, std::uint16_t) = 0;
    virtual void stop() noexcept = 0;
};
std::unique_ptr<IPtyProcess> make_pty_process();

class PtySession {
public:
    PtySession();
    ~PtySession();
    PtySession(const PtySession&) = delete;
    PtySession& operator=(const PtySession&) = delete;
    void spawn(const SpawnOptions&, IPtyProcess::Exit on_exit = {});
    bool write_input(std::string_view);
    bool key_input(const Json&);
    bool paste_input(std::string);
    std::string dump_text(bool all = false) const;
    Json frame(std::uint64_t since = 0);
    void scroll(int rows);
    void resize(std::uint16_t, std::uint16_t);
    void stop() noexcept;
private:
    std::unique_ptr<IPtyProcess> process_;
    GhosttyTerminal vt_ = nullptr;
    GhosttyRenderState render_ = nullptr;
    std::uint64_t revision_ = 1, captured_ = 0, resized_ = 1;
    std::vector<Json> render_rows_;
    std::vector<std::uint64_t> row_revisions_;
    Json cursor_;
    mutable std::mutex vt_mutex_;
    std::uint16_t cols_ = 80, rows_ = 24;
    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::deque<std::string> queue_;
    std::size_t queued_bytes_ = 0;
    std::atomic<bool> running_{false};
    std::thread writer_;
};
}
