#include "shellstead/hook_runner.hpp"
#include "shellstead/raii.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

#ifdef _WIN32
#include "windows_util.hpp"
#include <windows.h>
#include <cwchar>
#include <cwctype>
#include <map>
#else
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
extern char** environ; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
#endif
#endif

namespace shellstead {
namespace {
using Clock = std::chrono::steady_clock;

constexpr std::array<std::string_view, 16> known_event_kinds = {
    "status", "notify", "session.created", "session.closed", "session.selected",
    "tree.changed", "pane.split", "pane.scratch", "pane.focused", "app.launched",
    "message", "inbox.discarded", "inbox.drained", "peer.joined", "peer.left", "peer.expired",
};

constexpr std::uint32_t all_kinds_mask = (1U << 16U) - 1U;

[[nodiscard]] constexpr bool is_coalescable_kind(std::string_view kind) noexcept {
    return kind == "message" || kind == "status" || kind == "tree.changed" ||
           kind == "pane.focused" || kind == "session.selected";
}

[[nodiscard]] std::vector<std::string> tokenize_line(std::string_view line) {
    std::vector<std::string> tokens;
    std::size_t i = 0;
    const auto n = line.size();
    while (i < n) {
        while (i < n && (line.at(i) == ' ' || line.at(i) == '\t' || line.at(i) == '\r')) ++i;
        if (i >= n || line.at(i) == '#') break;
        std::string current;
        bool in_single = false;
        bool in_double = false;
        while (i < n) {
            const char ch = line.at(i);
            if (!in_single && !in_double && (ch == ' ' || ch == '\t' || ch == '\r')) break;
            if (!in_single && !in_double && ch == '#') break;
            if (!in_double && ch == '\'') {
                in_single = !in_single;
                ++i;
                continue;
            }
            if (!in_single && ch == '"') {
                in_double = !in_double;
                ++i;
                continue;
            }
            if (!in_single && ch == '\\' && i + 1 < n) {
                ++i;
                current.push_back(line.at(i));
                ++i;
                continue;
            }
            current.push_back(ch);
            ++i;
        }
        if (in_single || in_double) {
            throw std::runtime_error("unterminated quote in hooks.conf");
        }
        tokens.push_back(std::move(current));
    }
    return tokens;
}

#ifdef _WIN32
std::wstring utf8_to_wide(std::string_view input) {
    if (input.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, input.data(), static_cast<int>(input.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, input.data(), static_cast<int>(input.size()), out.data(), needed);
    return out;
}

std::wstring quote_win_arg(std::string_view arg) {
    const std::wstring w = utf8_to_wide(arg);
    if (!w.empty() && w.find_first_of(L" \t\n\v\"") == std::wstring::npos) return w;
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t ch : w) {
        if (ch == L'\\') {
            ++backslashes;
        } else if (ch == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            out.push_back(ch);
            backslashes = 0;
        }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}
#else
void write_all_nonblocking(int fd, std::string_view data, std::chrono::steady_clock::time_point deadline) noexcept {
    std::size_t offset = 0;
    while (offset < data.size()) {
        const auto now = Clock::now();
        if (now >= deadline) break;
        const auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        struct pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLOUT;
        const int ready = ::poll(&pfd, 1, static_cast<int>(std::clamp<std::int64_t>(rem_ms, 1, 200)));
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ready == 0) continue;
        const auto chunk = std::span<const char>(data.data(), data.size()).subspan(offset);
        const auto written = ::write(fd, chunk.data(), chunk.size());
        if (written < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            break;
        }
        offset += static_cast<std::size_t>(written);
    }
}
#endif
} // namespace

std::uint32_t hook_event_kind_mask(std::string_view kind) noexcept {
    if (kind == "*") return all_kinds_mask;
    for (std::size_t i = 0; i < known_event_kinds.size(); ++i) {
        if (known_event_kinds.at(i) == kind) {
            return 1U << static_cast<unsigned>(i);
        }
    }
    return 0U;
}

std::vector<HookRule> parse_hooks_conf(std::string_view content) {
    if (contains_nul(content)) {
        throw std::runtime_error("hooks.conf must not contain NUL bytes");
    }
    std::vector<HookRule> rules;
    std::size_t pos = 0;
    while (pos <= content.size()) {
        const auto nl = content.find('\n', pos);
        const std::string_view line = (nl == std::string_view::npos)
            ? content.substr(pos)
            : content.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? (content.size() + 1) : (nl + 1);
        auto tokens = tokenize_line(line);
        if (tokens.empty()) continue;
        if (tokens.at(0) != "on" || tokens.size() < 3UZ) {
            throw std::runtime_error("hooks.conf lines must use: on <kind> [opts...] <cmd> [args...]");
        }
        HookRule rule;
        rule.kind = tokens.at(1);
        rule.kind_mask = hook_event_kind_mask(rule.kind);
        if (rule.kind_mask == 0U) {
            throw std::runtime_error("unknown hook event kind: " + rule.kind);
        }
        std::size_t idx = 2;
        while (idx < tokens.size()) {
            const std::string_view tok = tokens.at(idx);
            if (tok.starts_with("timeout=")) {
                unsigned ms = 0;
                if (!parse_uint(tok.substr(8), ms)) {
                    throw std::runtime_error("invalid hook timeout");
                }
                rule.timeout_ms = static_cast<int>(std::clamp(ms, 100U, 60000U));
                ++idx;
            } else if (tok.starts_with("debounce=")) {
                unsigned ms = 0;
                if (!parse_uint(tok.substr(9), ms)) {
                    throw std::runtime_error("invalid hook debounce");
                }
                rule.debounce_ms = static_cast<int>(std::clamp(ms, 0U, 10000U));
                ++idx;
            } else if (tok == "stdin=json") {
                rule.stdin_mode = HookStdinMode::json;
                ++idx;
            } else if (tok == "stdin=none") {
                rule.stdin_mode = HookStdinMode::none;
                ++idx;
            } else {
                break;
            }
        }
        if (idx >= tokens.size()) {
            throw std::runtime_error("hook rule missing command executable");
        }
        for (std::size_t j = idx; j < tokens.size(); ++j) {
            if (contains_nul(tokens.at(j))) {
                throw std::runtime_error("hook argument contains NUL");
            }
            rule.argv.push_back(std::move(tokens.at(j)));
        }
        rules.push_back(std::move(rule));
        if (rules.size() > 64UZ) {
            throw std::runtime_error("hooks.conf exceeds maximum of 64 rules");
        }
    }
    return rules;
}

HookRunner::~HookRunner() noexcept {
    shutdown();
}

void HookRunner::configure_environment(std::string socket_endpoint, std::string state_dir, std::string token_file) {
    std::scoped_lock lock(mutex_);
    socket_endpoint_ = std::move(socket_endpoint);
    state_dir_ = std::move(state_dir);
    token_file_ = std::move(token_file);
}

bool HookRunner::load_file(const std::filesystem::path& path) {
    std::string content;
#ifdef _WIN32
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) || ec) return false;
    if (std::filesystem::is_symlink(path, ec) || !std::filesystem::is_regular_file(path, ec)) {
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    content = read_bounded_stream(in, 64UZ * 1024UZ);
#else
    const auto path_str = fs_string(path);
    const UniqueFd fd(::open(path_str.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW)); // NOLINT(cppcoreguidelines-pro-type-vararg)
    if (!fd) return false;
    struct stat st{};
    if (::fstat(fd.get(), &st) < 0 || !S_ISREG(st.st_mode)) return false;
    if (st.st_uid != ::geteuid() || (st.st_mode & 0022) != 0) return false;
    std::array<char, 4096> buf{};
    while (content.size() <= 64UZ * 1024UZ) {
        const auto n = ::read(fd.get(), buf.data(), buf.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        const auto count = static_cast<std::size_t>(n);
        if (count > (64UZ * 1024UZ) - content.size()) return false;
        content.append(buf.data(), count);
    }
#endif
    auto parsed = parse_hooks_conf(content);
    set_rules(std::move(parsed));
    return true;
}

void HookRunner::set_rules(std::vector<HookRule> rules) {
    std::uint32_t mask = 0U;
    for (const auto& rule : rules) mask |= rule.kind_mask;
    std::scoped_lock lock(mutex_);
    rules_ = std::move(rules);
    debounced_.clear();
    rule_count_.store(rules_.size(), std::memory_order_release);
    subscribed_mask_.store(mask, std::memory_order_release);
    if (mask != 0U && !stopping_) {
        ensure_worker_locked();
    }
}

void HookRunner::ensure_worker_locked() {
    if (!worker_.joinable()) {
        worker_ = std::jthread([this](std::stop_token stop) { worker_loop(std::move(stop)); });
    }
}

void HookRunner::enqueue(const Json& event, std::string_view run_id) {
    const auto active_mask = subscribed_mask_.load(std::memory_order_acquire);
    if (active_mask == 0U) return;
    if (!event.is_object() || !event.contains("kind") || !event.at("kind").is_string()) return;
    const auto& kind = event.at("kind").get_ref<const std::string&>();
    const auto event_mask = hook_event_kind_mask(kind);
    if ((active_mask & event_mask) == 0U) return;

    HookEvent item;
    item.run = std::string(run_id);
    item.seq = event.value("seq", std::uint64_t{0});
    item.kind = kind;
    item.session = event.value("session", std::string{});
    item.payload = event;

    std::scoped_lock lock(mutex_);
    if (stopping_) return;
    if (is_coalescable_kind(item.kind)) {
        for (auto& existing : queue_) {
            if (existing.kind == item.kind && existing.session == item.session) {
                item.count = existing.count + 1U;
                existing = std::move(item);
                ++stats_.coalesced;
                cv_.notify_one();
                return;
            }
        }
    }
    if (queue_.size() >= max_queue_size) {
        // Evict oldest coalescable wake event before dropping distinct non-coalescable targets.
        const auto evict_it = std::ranges::find_if(queue_, [](const HookEvent& candidate) {
            return is_coalescable_kind(candidate.kind);
        });
        if (evict_it != queue_.end()) {
            queue_.erase(evict_it);
        } else {
            queue_.pop_front();
        }
        ++stats_.dropped;
    }
    queue_.push_back(std::move(item));
    cv_.notify_one();
}

void HookRunner::shutdown() noexcept {
    try {
        subscribed_mask_.store(0U, std::memory_order_release);
        std::jthread worker_to_join;
        {
            std::scoped_lock lock(mutex_);
            stopping_ = true;
            queue_.clear();
            debounced_.clear();
            worker_to_join = std::move(worker_);
        }
        if (worker_to_join.joinable()) {
            worker_to_join.request_stop();
            cv_.notify_all();
            worker_to_join.join();
        }
    } catch (...) {}
}

HookStats HookRunner::stats() const {
    std::scoped_lock lock(mutex_);
    return stats_;
}

std::size_t HookRunner::rule_count() const noexcept {
    return rule_count_.load(std::memory_order_acquire);
}

void HookRunner::worker_loop(std::stop_token stop) {
    while (!stop.stop_requested()) {
        std::vector<std::pair<HookRule, HookEvent>> batch;
        {
            std::unique_lock lock(mutex_);
            auto has_ready = [&]() -> bool {
                if (stopping_ || stop.stop_requested()) return true;
                if (!queue_.empty()) return true;
                const auto now = Clock::now();
                return std::ranges::any_of(debounced_, [now](const DebouncedItem& item) {
                    return now >= item.due_at;
                });
            };
            if (!has_ready()) {
                if (debounced_.empty()) {
                    cv_.wait(lock, stop, has_ready);
                } else {
                    auto next_due = Clock::time_point::max();
                    for (const auto& item : debounced_) {
                        next_due = std::min(next_due, item.due_at);
                    }
                    cv_.wait_until(lock, stop, next_due, has_ready);
                }
            }
            if (stopping_ || stop.stop_requested()) break;

            const auto now = Clock::now();
            while (!queue_.empty()) {
                auto ev = std::move(queue_.front());
                queue_.pop_front();
                const auto ev_mask = hook_event_kind_mask(ev.kind);
                for (std::size_t idx = 0; idx < rules_.size(); ++idx) {
                    const auto& rule = rules_.at(idx);
                    if ((rule.kind_mask & ev_mask) == 0U) continue;
                    if (rule.debounce_ms > 0) {
                        const auto due = now + std::chrono::milliseconds(rule.debounce_ms);
                        auto existing = std::ranges::find_if(debounced_, [&](const DebouncedItem& d) {
                            return d.rule_index == idx && d.event.kind == ev.kind && d.event.session == ev.session;
                        });
                        if (existing != debounced_.end()) {
                            const auto prev_count = existing->event.count;
                            existing->event = ev;
                            existing->event.count = prev_count + ev.count;
                            existing->due_at = due;
                            ++stats_.coalesced;
                        } else {
                            debounced_.push_back(DebouncedItem{idx, ev, due});
                        }
                    } else {
                        batch.emplace_back(rule, ev);
                    }
                }
            }
            std::erase_if(debounced_, [&](DebouncedItem& d) {
                if (now < d.due_at) return false;
                if (d.rule_index < rules_.size()) {
                    batch.emplace_back(rules_.at(d.rule_index), std::move(d.event));
                }
                return true;
            });
        }
        for (const auto& [rule, ev] : batch) {
            if (stop.stop_requested()) break;
            try {
                run_rule(rule, ev, stop);
            } catch (const std::exception& error) {
                std::cerr << "shellstead: hook rule failed: " << error.what() << '\n';
                std::scoped_lock lock(mutex_);
                ++stats_.failed;
            } catch (...) {
                // A rule that cannot be started fails alone, for example a program
                // path that is not valid UTF-8 on Windows. An exception that leaves
                // this thread would end the daemon, and every pane with it.
                std::cerr << "shellstead: hook rule failed with unknown error\n";
                std::scoped_lock lock(mutex_);
                ++stats_.failed;
            }
        }
    }
}

void HookRunner::run_rule(const HookRule& rule, const HookEvent& event, std::stop_token stop) {
    if (rule.argv.empty()) return;
    std::string socket_ep;
    std::string state_d;
    std::string token_f;
    {
        std::scoped_lock lock(mutex_);
        socket_ep = socket_endpoint_;
        state_d = state_dir_;
        token_f = token_file_;
    }

#ifdef _WIN32
    struct CaseInsensitiveLess {
        bool operator()(std::wstring_view a, std::wstring_view b) const noexcept {
            const std::size_t n = std::min(a.size(), b.size());
            for (std::size_t i = 0; i < n; ++i) {
                const auto ca = std::towlower(a[i]);
                const auto cb = std::towlower(b[i]);
                if (ca != cb) return ca < cb;
            }
            return a.size() < b.size();
        }
    };
    const std::wstring app_path = win::resolve_executable_no_cwd(rule.argv.at(0));
    if (app_path.empty()) {
        std::scoped_lock lock(mutex_);
        ++stats_.failed;
        return;
    }
    std::wstring cmdline;
    for (std::size_t i = 0; i < rule.argv.size(); ++i) {
        if (i > 0) cmdline.push_back(L' ');
        cmdline += quote_win_arg(rule.argv.at(i));
    }
    auto starts_with_ci = [](std::wstring_view hay, std::wstring_view prefix) noexcept {
        if (hay.size() < prefix.size()) return false;
        for (std::size_t i = 0; i < prefix.size(); ++i) {
            if (std::towlower(hay[i]) != std::towlower(prefix[i])) return false;
        }
        return true;
    };
    std::map<std::wstring, std::wstring, CaseInsensitiveLess> env_map;
    const UniqueCHandle<LPWCH, FreeEnvironmentStringsW> env_block(GetEnvironmentStringsW());
    if (env_block) {
        for (const wchar_t* p = env_block.get(); *p; p += std::wcslen(p) + 1) { // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
            const std::wstring_view entry(p);
            const auto eq = entry.find(L'=', entry.front() == L'=' ? 1 : 0);
            if (eq == std::wstring_view::npos) continue;
            const auto key = entry.substr(0, eq);
            if (starts_with_ci(key, L"SHELLSTEAD_PANE_TOKEN_FILE") ||
                starts_with_ci(key, L"SHELLSTEAD_EVENT_") ||
                key == L"SHELLSTEAD_SOCKET" ||
                key == L"SHELLSTEAD_STATE_DIR" ||
                key == L"SHELLSTEAD_TOKEN_FILE") {
                continue;
            }
            env_map.emplace(std::wstring(key), std::wstring(entry.substr(eq + 1)));
        }
    }
    env_map[L"SHELLSTEAD_EVENT_KIND"] = win::wide(event.kind);
    env_map[L"SHELLSTEAD_EVENT_SESSION"] = win::wide(event.session);
    env_map[L"SHELLSTEAD_EVENT_SEQ"] = std::to_wstring(event.seq);
    env_map[L"SHELLSTEAD_EVENT_COUNT"] = std::to_wstring(event.count);
    env_map[L"SHELLSTEAD_EVENT_RUN"] = win::wide(event.run);
    if (!socket_ep.empty()) env_map[L"SHELLSTEAD_SOCKET"] = win::wide(socket_ep);
    if (!state_d.empty()) env_map[L"SHELLSTEAD_STATE_DIR"] = win::wide(state_d);
    // With a TCP endpoint the client finds no token by itself, so the hook gets
    // the path of the token file, as a pane does.
    if (!token_f.empty()) env_map[L"SHELLSTEAD_TOKEN_FILE"] = win::wide(token_f);
    std::vector<wchar_t> environment;
    for (const auto& [key, value] : env_map) {
        const auto entry = key + L"=" + value;
        environment.insert(environment.end(), entry.begin(), entry.end());
        environment.push_back(L'\0');
    }
    environment.push_back(L'\0');
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) {
        std::scoped_lock lock(mutex_);
        ++stats_.failed;
        return;
    }
    const ScopeExit close_job([job]() noexcept { CloseHandle(job); });
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
    jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));

    HANDLE stdin_read = nullptr;
    HANDLE stdin_write = nullptr;
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    if (rule.stdin_mode == HookStdinMode::json) {
        if (!CreatePipe(&stdin_read, &stdin_write, &sa, 0)) {
            std::scoped_lock lock(mutex_);
            ++stats_.failed;
            return;
        }
        SetHandleInformation(stdin_write, HANDLE_FLAG_INHERIT, 0);
    }
    const ScopeExit close_pipes([&]() noexcept {
        if (stdin_read) CloseHandle(stdin_read);
        if (stdin_write) CloseHandle(stdin_write);
    });
    HANDLE nul_handle = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    const ScopeExit close_nul([&]() noexcept {
        if (nul_handle && nul_handle != INVALID_HANDLE_VALUE) CloseHandle(nul_handle);
    });

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = (rule.stdin_mode == HookStdinMode::json) ? stdin_read : nul_handle;
    si.hStdOutput = nul_handle;
    si.hStdError = nul_handle;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(app_path.c_str(), cmdline.data(), nullptr, nullptr, TRUE,
                        CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                        environment.data(), nullptr, &si, &pi)) {
        std::scoped_lock lock(mutex_);
        ++stats_.failed;
        return;
    }
    const ScopeExit close_proc([&]() noexcept {
        if (pi.hThread) CloseHandle(pi.hThread);
        if (pi.hProcess) CloseHandle(pi.hProcess);
    });
    AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    if (stdin_read) { CloseHandle(stdin_read); stdin_read = nullptr; }
    if (stdin_write) {
        DWORD written = 0;
        const std::string line = event.payload.dump(-1, ' ', false, Json::error_handler_t::replace) + "\n";
        (void)WriteFile(stdin_write, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
        CloseHandle(stdin_write);
        stdin_write = nullptr;
    }
    const DWORD wait_rc = WaitForSingleObject(pi.hProcess, static_cast<DWORD>(rule.timeout_ms));
    if (wait_rc == WAIT_TIMEOUT) {
        TerminateJobObject(job, 1);
        WaitForSingleObject(pi.hProcess, 1000);
        std::scoped_lock lock(mutex_);
        ++stats_.timed_out;
        return;
    }
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    std::scoped_lock lock(mutex_);
    if (exit_code == 0) ++stats_.executed;
    else ++stats_.failed;
#else
    std::array<int, 2> pipe_fds{-1, -1};
    UniqueFd stdin_read;
    UniqueFd stdin_write;
    if (rule.stdin_mode == HookStdinMode::json) {
        if (::pipe(pipe_fds.data()) != 0) {
            std::scoped_lock lock(mutex_);
            ++stats_.failed;
            return;
        }
        stdin_read.reset(pipe_fds.at(0));
        stdin_write.reset(pipe_fds.at(1));
        (void)::fcntl(stdin_read.get(), F_SETFD, FD_CLOEXEC); // NOLINT(cppcoreguidelines-pro-type-vararg)
        (void)::fcntl(stdin_write.get(), F_SETFD, FD_CLOEXEC); // NOLINT(cppcoreguidelines-pro-type-vararg)
        (void)::fcntl(stdin_write.get(), F_SETFL, O_NONBLOCK); // NOLINT(cppcoreguidelines-pro-type-vararg)
    }

    posix_spawn_file_actions_t actions{};
    if (::posix_spawn_file_actions_init(&actions) != 0) {
        std::scoped_lock lock(mutex_);
        ++stats_.failed;
        return;
    }
    const ScopeExit destroy_actions([&actions]() noexcept { ::posix_spawn_file_actions_destroy(&actions); });

    if (rule.stdin_mode == HookStdinMode::json) {
        ::posix_spawn_file_actions_adddup2(&actions, stdin_read.get(), STDIN_FILENO);
        ::posix_spawn_file_actions_addclose(&actions, stdin_read.get());
        ::posix_spawn_file_actions_addclose(&actions, stdin_write.get());
    } else {
        ::posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    }
    ::posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    ::posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    posix_spawnattr_t attr{};
    if (::posix_spawnattr_init(&attr) != 0) {
        std::scoped_lock lock(mutex_);
        ++stats_.failed;
        return;
    }
    const ScopeExit destroy_attr([&attr]() noexcept { ::posix_spawnattr_destroy(&attr); });
    ::posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    ::posix_spawnattr_setpgroup(&attr, 0);

    std::vector<std::string> argv_storage = rule.argv;
    std::vector<char*> argv_ptrs;
    argv_ptrs.reserve(argv_storage.size() + 1);
    for (auto& arg : argv_storage) argv_ptrs.push_back(arg.data());
    argv_ptrs.push_back(nullptr);

    std::vector<std::string> env_storage;
    if (environ != nullptr) {
        for (std::size_t i = 0; ; ++i) {
            const char* entry = environ[i]; // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
            if (entry == nullptr) break;
            const std::string_view sv(entry);
            if (sv.starts_with("SHELLSTEAD_PANE_TOKEN_FILE=") ||
                sv.starts_with("SHELLSTEAD_EVENT_") ||
                sv.starts_with("SHELLSTEAD_SOCKET=") ||
                sv.starts_with("SHELLSTEAD_STATE_DIR=") ||
                sv.starts_with("SHELLSTEAD_TOKEN_FILE=")) {
                continue;
            }
            env_storage.emplace_back(sv);
        }
    }
    env_storage.push_back("SHELLSTEAD_EVENT_KIND=" + event.kind);
    env_storage.push_back("SHELLSTEAD_EVENT_SESSION=" + event.session);
    env_storage.push_back("SHELLSTEAD_EVENT_SEQ=" + std::to_string(event.seq));
    env_storage.push_back("SHELLSTEAD_EVENT_COUNT=" + std::to_string(event.count));
    env_storage.push_back("SHELLSTEAD_EVENT_RUN=" + event.run);
    if (!socket_ep.empty()) env_storage.push_back("SHELLSTEAD_SOCKET=" + socket_ep);
    if (!state_d.empty()) env_storage.push_back("SHELLSTEAD_STATE_DIR=" + state_d);
    // With a TCP endpoint the client finds no token by itself, so the hook gets
    // the path of the token file, as a pane does.
    if (!token_f.empty()) env_storage.push_back("SHELLSTEAD_TOKEN_FILE=" + token_f);

    std::vector<char*> env_ptrs;
    env_ptrs.reserve(env_storage.size() + 1);
    for (auto& kv : env_storage) env_ptrs.push_back(kv.data());
    env_ptrs.push_back(nullptr);

    pid_t pid = -1;
    const int spawn_rc = ::posix_spawnp(&pid, argv_ptrs.at(0), &actions, &attr, argv_ptrs.data(), env_ptrs.data());
    stdin_read.reset();
    if (spawn_rc != 0 || pid <= 0) {
        stdin_write.reset();
        std::scoped_lock lock(mutex_);
        ++stats_.failed;
        return;
    }

    const auto deadline = Clock::now() + std::chrono::milliseconds(rule.timeout_ms);
    if (stdin_write) {
        const std::string payload_line = event.payload.dump(-1, ' ', false, Json::error_handler_t::replace) + "\n";
        write_all_nonblocking(stdin_write.get(), payload_line, deadline);
        stdin_write.reset();
    }

    int status = 0;
    bool exited = false;
    bool timed_out = false;
    while (true) {
        const pid_t rc = ::waitpid(pid, &status, WNOHANG);
        if (rc == pid) {
            exited = true;
            break;
        }
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (stop.stop_requested() || Clock::now() >= deadline) {
            timed_out = !stop.stop_requested();
            (void)::kill(-pid, SIGTERM);
            const auto kill_deadline = Clock::now() + std::chrono::milliseconds(200);
            while (Clock::now() < kill_deadline) {
                if (::waitpid(pid, &status, WNOHANG) == pid) {
                    exited = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            // Always SIGKILL the entire process group so surviving grandchildren are terminated
            // even if the group leader already exited on SIGTERM.
            (void)::kill(-pid, SIGKILL);
            if (!exited) {
                while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            }
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    std::scoped_lock lock(mutex_);
    if (timed_out) {
        ++stats_.timed_out;
    } else if (exited && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        ++stats_.executed;
    } else {
        ++stats_.failed;
    }
#endif
}

} // namespace shellstead
