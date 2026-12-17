#ifdef _WIN32
#include "shellstead/pty_session.hpp"
#include "shellstead/protocol.hpp"
#include "shellstead/raii.hpp"
#include "windows_util.hpp"
#include <algorithm>
#include <array>
#include <cwchar>
#include <filesystem>

namespace shellstead {
namespace {
struct CaseInsensitive {
    using is_transparent = void;
    bool operator()(std::wstring_view a, std::wstring_view b) const {
        const auto len = std::min(a.size(), b.size());
        const int cmp = _wcsnicmp(a.data(), b.data(), len);
        if (cmp != 0) return cmp < 0;
        return a.size() < b.size();
    }
};

struct PipePair { win::Handle host, conpty; };

PipePair make_pipe(bool host_reads) {
    const auto name = L"\\\\.\\pipe\\shellstead-" + win::wide(random_hex(16));
    win::PrivateSecurity security;
    PipePair pipe;
    pipe.host.reset(CreateNamedPipeW(name.c_str(),
        (host_reads ? PIPE_ACCESS_INBOUND : PIPE_ACCESS_OUTBOUND) | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 65536, 65536, 0, security.get()));
    if (!pipe.host) throw win::error("CreateNamedPipe");
    // ConPTY endpoints are synchronous. Only our host endpoints use OVERLAPPED.
    pipe.conpty.reset(CreateFileW(name.c_str(), host_reads ? GENERIC_WRITE : GENERIC_READ,
        0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!pipe.conpty) throw win::error("CreateFile(pipe)");
    win::Handle connected(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!connected) throw win::error("CreateEvent");
    OVERLAPPED ov{};
    ov.hEvent = connected.get();
    if (!ConnectNamedPipe(pipe.host.get(), &ov)) {
        const auto error = GetLastError();
        if (error == ERROR_IO_PENDING) {
            DWORD transferred = 0;
            if (!GetOverlappedResult(pipe.host.get(), &ov, &transferred, TRUE)) throw win::error("ConnectNamedPipe");
        } else if (error != ERROR_PIPE_CONNECTED) {
            throw win::error("ConnectNamedPipe");
        }
    }
    return pipe;
}

class WindowsPty final : public IPtyProcess {
public:
    WindowsPty() = default;
    WindowsPty(const WindowsPty&) = delete;
    WindowsPty& operator=(const WindowsPty&) = delete;
    WindowsPty(WindowsPty&&) = delete;
    WindowsPty& operator=(WindowsPty&&) = delete;
    ~WindowsPty() override { stop(); }

    void spawn(const SpawnOptions& opts, Output output, Exit exited) override {
        if (pc_ || opts.argv.empty() || !opts.cols || !opts.rows || opts.cols > 32767 || opts.rows > 32767) {
            throw std::runtime_error("invalid or repeated PTY spawn");
        }
        if (contains_nul(opts.cwd)) throw std::runtime_error("cwd must not contain NUL bytes");
        for (const auto& arg : opts.argv) {
            if (contains_nul(arg)) throw std::runtime_error("argv must not contain NUL bytes");
        }
        for (const auto& [key, value] : opts.environment) {
            if (key.empty() || key.find('=') != std::string::npos || contains_nul(key) || contains_nul(value)) {
                throw std::runtime_error("invalid environment entry");
            }
        }
        auto input = make_pipe(false);
        auto output_pipe = make_pipe(true);
        const COORD size{static_cast<SHORT>(opts.cols), static_cast<SHORT>(opts.rows)};
        const auto hr = CreatePseudoConsole(size, input.conpty.get(), output_pipe.conpty.get(), 0, out_ptr(pc_));
        if (FAILED(hr)) throw std::runtime_error("CreatePseudoConsole failed: " + std::to_string(hr));
        input.conpty.reset();
        output_pipe.conpty.reset();
        in_ = std::move(input.host);
        out_ = std::move(output_pipe.host);
        stop_read_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        stop_write_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        stop_wait_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!stop_read_ || !stop_write_ || !stop_wait_) {
            stop();
            throw win::error("CreateEvent");
        }
        try {
            SIZE_T bytes = 0;
            InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
            std::vector<unsigned char> buffer(bytes);
            auto attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer.data()); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
            if (!InitializeProcThreadAttributeList(attrs, 1, 0, &bytes)) throw win::error("InitializeProcThreadAttributeList");
            UniqueCHandle<LPPROC_THREAD_ATTRIBUTE_LIST, DeleteProcThreadAttributeList> guard(attrs);
            if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, pc_.get(), sizeof(HPCON), nullptr, nullptr)) {
                throw win::error("UpdateProcThreadAttribute");
            }
            STARTUPINFOEXW startup{};
            startup.StartupInfo.cb = sizeof(startup);
            startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
            startup.lpAttributeList = attrs;
            const std::wstring app_path = win::resolve_executable_no_cwd(opts.argv[0]);
            if (app_path.empty()) throw std::runtime_error("executable not found: " + opts.argv[0]);
            const bool is_cmd = _wcsicmp(std::filesystem::path(app_path).filename().c_str(), L"cmd.exe") == 0;
            std::wstring command;
            if (is_cmd && opts.argv.size() == 5 && opts.argv[1] == "/D" && opts.argv[2] == "/S" && opts.argv[3] == "/C") {
                command = win::quote_argument(win::wide(opts.argv[0])) + L" /D /S /C \"" + win::wide(opts.argv[4]) + L"\"";
            } else if (is_cmd && opts.argv.size() == 3 && opts.argv[1] == "/D" && opts.argv[2] == "/Q") {
                command = win::quote_argument(win::wide(opts.argv[0])) + L" /D /Q";
            } else {
                for (const auto& arg : opts.argv) {
                    if (!command.empty()) command += L' ';
                    command += win::quote_argument(win::wide(arg));
                }
            }
            std::map<std::wstring, std::wstring, CaseInsensitive> env;
            const UniqueCHandle<LPWCH, FreeEnvironmentStringsW> env_block(GetEnvironmentStringsW());
            if (!env_block) throw win::error("GetEnvironmentStrings");
            for (const wchar_t* p = env_block.get(); *p; p += std::wcslen(p) + 1) { // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
                const std::wstring_view entry(p);
                const auto eq = entry.find(L'=', entry.front() == L'=' ? 1 : 0);
                if (eq != std::wstring_view::npos) env.emplace(entry.substr(0, eq), entry.substr(eq + 1));
            }
            for (const auto& [key, value] : opts.environment) {
                env[win::wide(key)] = win::wide(value);
            }
            std::vector<wchar_t> environment;
            for (const auto& [key, value] : env) {
                const auto entry = key + L"=" + value;
                environment.insert(environment.end(), entry.begin(), entry.end());
                environment.push_back(0);
            }
            environment.push_back(0);
            const auto directory = win::wide(opts.cwd);
            job_.reset(CreateJobObjectW(nullptr, nullptr));
            if (!job_) throw win::error("CreateJobObject");
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (!SetInformationJobObject(job_.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
                throw win::error("SetInformationJobObject");
            }
            PROCESS_INFORMATION process{};
            if (!CreateProcessW(app_path.c_str(), command.data(), nullptr, nullptr, FALSE,
                    EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
                    environment.data(), directory.empty() ? nullptr : directory.c_str(), &startup.StartupInfo, &process)) {
                throw win::error("CreateProcessW");
            }
            process_.reset(process.hProcess);
            win::Handle main_thread(process.hThread);
            if (!AssignProcessToJobObject(job_.get(), process_.get())) {
                TerminateProcess(process_.get(), 1);
                throw win::error("AssignProcessToJobObject");
            }
            // Start draining BEFORE the child is resumed and keep draining during resize/close.
            reader_ = std::jthread([this, output = std::move(output)] {
                win::Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
                if (!event) return;
                std::array<char, 65536> data{};
                for (;;) {
                    ResetEvent(event.get());
                    OVERLAPPED ov{};
                    ov.hEvent = event.get();
                    DWORD n = 0;
                    BOOL ok = ReadFile(out_.get(), data.data(), static_cast<DWORD>(data.size()), &n, &ov);
                    if (!ok && GetLastError() == ERROR_IO_PENDING) {
                        std::array<HANDLE, 2> handles{stop_read_.get(), event.get()};
                        if (WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
                            CancelIoEx(out_.get(), &ov);
                            GetOverlappedResult(out_.get(), &ov, &n, TRUE);
                            break;
                        }
                        ok = GetOverlappedResult(out_.get(), &ov, &n, FALSE);
                    }
                    if (!ok || n == 0) break;
                    output({data.data(), n});
                }
            });
            // ConPTY output need not close when the initial child exits. Observe the process
            // independently; do not wait for pipe EOF to report its exit.
            waiter_ = std::jthread([this, exited = std::move(exited)] {
                std::array<HANDLE, 2> handles{stop_wait_.get(), process_.get()};
                if (WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
                    DWORD code = 0;
                    if (GetExitCodeProcess(process_.get(), &code) && exited) exited(static_cast<int>(code));
                }
            });
            if (ResumeThread(main_thread.get()) == static_cast<DWORD>(-1)) throw win::error("ResumeThread");
            // input.conpty/output_pipe.conpty are now released; ConPTY holds its own references.
        } catch (...) {
            stop();
            throw;
        }
    }

    PtyWriteResult write(std::string_view bytes) override {
        win::Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!event) return {PtyWriteStatus::Closed, 0};
        std::size_t total = 0;
        while (!bytes.empty()) {
            if (WaitForSingleObject(stop_write_.get(), 0) == WAIT_OBJECT_0) return {PtyWriteStatus::Cancelled, total};
            ResetEvent(event.get());
            OVERLAPPED ov{};
            ov.hEvent = event.get();
            DWORD n = 0;
            BOOL ok = WriteFile(in_.get(), bytes.data(), static_cast<DWORD>(std::min<std::size_t>(bytes.size(), 65536)), &n, &ov);
            if (!ok && GetLastError() == ERROR_IO_PENDING) {
                std::array<HANDLE, 2> handles{stop_write_.get(), event.get()};
                const DWORD waited = WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, 5000);
                if (waited == WAIT_OBJECT_0) {
                    CancelIoEx(in_.get(), &ov);
                    GetOverlappedResult(in_.get(), &ov, &n, TRUE);
                    return {PtyWriteStatus::Cancelled, total};
                }
                if (waited == WAIT_TIMEOUT) {
                    CancelIoEx(in_.get(), &ov);
                    if (GetOverlappedResult(in_.get(), &ov, &n, TRUE) && n > 0) {
                        total += n;
                        bytes.remove_prefix(n);
                    }
                    return {PtyWriteStatus::TimedOut, total};
                }
                if (waited != WAIT_OBJECT_0 + 1) {
                    CancelIoEx(in_.get(), &ov);
                    GetOverlappedResult(in_.get(), &ov, &n, TRUE);
                    return {PtyWriteStatus::Closed, total};
                }
                ok = GetOverlappedResult(in_.get(), &ov, &n, FALSE);
            }
            if (!ok || n == 0) return {PtyWriteStatus::Closed, total};
            total += n;
            bytes.remove_prefix(n);
        }
        return {PtyWriteStatus::Ok, total};
    }

    void resize(std::uint16_t cols, std::uint16_t rows) override {
        if (!cols || !rows || cols > 32767 || rows > 32767) {
            throw std::runtime_error("PTY dimensions must be between 1 and 32767");
        }
        if (FAILED(ResizePseudoConsole(pc_.get(), {static_cast<SHORT>(cols), static_cast<SHORT>(rows)}))) {
            throw std::runtime_error("ResizePseudoConsole failed");
        }
    }

    void cancel_io() noexcept override {
        if (stop_write_) SetEvent(stop_write_.get());
        if (in_) CancelIoEx(in_.get(), nullptr);
    }

    void stop() noexcept override {
        if (!pc_) return;
        cancel_io();
        auto join_or_detach = [](std::jthread& worker) noexcept {
            if (!worker.joinable()) return;
            if (worker.get_id() == std::this_thread::get_id()) worker.detach();
            else worker.join();
        };
        if (stop_wait_) SetEvent(stop_wait_.get());
        join_or_detach(waiter_);
        if (job_) TerminateJobObject(job_.get(), 1);
        // Output reader remains alive: ClosePseudoConsole can synchronously flush output.
        pc_.reset();
        if (stop_read_) SetEvent(stop_read_.get());
        if (out_) CancelIoEx(out_.get(), nullptr);
        join_or_detach(reader_);
        if (process_) WaitForSingleObject(process_.get(), 1000);
        in_.reset();
        out_.reset();
        process_.reset();
        job_.reset();
    }

    [[nodiscard]] int child_pid() const noexcept override {
        return process_ ? static_cast<int>(GetProcessId(process_.get())) : -1;
    }

private:
    UniqueCHandle<HPCON, ClosePseudoConsole> pc_;
    win::Handle in_, out_, process_, job_, stop_read_, stop_write_, stop_wait_;
    std::jthread reader_, waiter_;
};
} // namespace

std::unique_ptr<IPtyProcess> make_pty_process() { return std::make_unique<WindowsPty>(); }
} // namespace shellstead
#endif
