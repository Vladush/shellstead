#include "shellstead/hook_runner.hpp"
#include "test_support.hpp"
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

#ifndef _WIN32
#include <csignal>
#include <sys/stat.h>
#endif

namespace {
using shellstead::test::require;

template <class Pred>
void wait_until(const Pred& pred, int timeout_ms = 5000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    require(pred(), "hook condition timed out");
}
} // namespace

int main() {
    using namespace shellstead;
    try {
        // 1. Parser validation & O(1) bitmask checks.
        require(hook_event_kind_mask("message") != 0U, "message kind mask");
        require(hook_event_kind_mask("peer.expired") != 0U, "peer.expired kind mask");
        require(hook_event_kind_mask("unknown.kind") == 0U, "unknown kind mask is 0");
        require((hook_event_kind_mask("*") & hook_event_kind_mask("message")) != 0U, "wildcard matches message");

        {
            const auto rules = parse_hooks_conf(
                "# comment\n"
                "\n"
                "on message timeout=1500 stdin=json debounce=50 /bin/echo \"hello world\"\n"
                "on peer.expired stdin=none /bin/true\n");
            require(rules.size() == 2UZ, "parsed 2 rules");
            require(rules.at(0).kind == "message", "rule 0 kind");
            require(rules.at(0).timeout_ms == 1500, "rule 0 timeout");
            require(rules.at(0).debounce_ms == 50, "rule 0 debounce");
            require(rules.at(0).stdin_mode == HookStdinMode::json, "rule 0 stdin mode");
            require(rules.at(0).argv.size() == 2UZ, "rule 0 argv size");
            require(rules.at(0).argv.at(1) == "hello world", "rule 0 quoted arg");
            require(rules.at(1).stdin_mode == HookStdinMode::none, "rule 1 stdin mode");
        }

        // Invalid kind throws.
        {
            bool threw = false;
            try { (void)parse_hooks_conf("on bogus.kind /bin/true\n"); }
            catch (const std::runtime_error&) { threw = true; }
            require(threw, "invalid hook kind must throw");
        }

        const auto tmp_dir = std::filesystem::temp_directory_path() / ("shellstead-hook-test-" + uuid());
        private_directory(fs_string(tmp_dir));

        // 2. Shell-injection safety + JSON stdin + env pinning.
        {
            const auto out_file = tmp_dir / "hook_out.txt";
            const auto marker_file = tmp_dir / "should_not_exist.txt";
            const auto script = tmp_dir / "capture.py";
            {
                std::ofstream f(script);
                f << "import os, sys, json\n"
                  << "raw = sys.stdin.read().strip()\n"
                  << "data = json.loads(raw)\n"
                  << "with open(sys.argv[1], 'w') as out:\n"
                  << "    out.write(os.environ.get('SHELLSTEAD_EVENT_KIND','') + '|' + "
                  << "os.environ.get('SHELLSTEAD_EVENT_SESSION','') + '|' + "
                  << "str(data.get('seq',0)) + '|' + sys.argv[2] + '|' + "
                  << "os.environ.get('SHELLSTEAD_SOCKET','') + '|' + "
                  << "os.environ.get('SHELLSTEAD_TOKEN_FILE','') + '|' + "
                  << "os.environ.get('SHELLSTEAD_PANE_TOKEN_FILE','none'))\n";
            }
            // The configured values must win over what the test itself inherited,
            // and the pane token file of the parent must not reach the hook.
            const shellstead::test::ScopedEnvVar inherited_socket("SHELLSTEAD_SOCKET", "/tmp/inherited.sock");
            const shellstead::test::ScopedEnvVar inherited_token("SHELLSTEAD_TOKEN_FILE", "/tmp/inherited.token");
            const shellstead::test::ScopedEnvVar inherited_pane("SHELLSTEAD_PANE_TOKEN_FILE", "/tmp/inherited-pane.tok");
            HookRunner runner;
            runner.configure_environment("/tmp/test.sock", fs_string(tmp_dir), "/tmp/test.token");
            // Argument contains shell metacharacters; direct spawn must pass it literally without executing touch.
            const std::string evil_arg = ";touch " + fs_string(marker_file);
#ifdef _WIN32
            const std::string python_bin = "python";
#else
            const std::string python_bin = "python3";
#endif
            HookRule rule;
            rule.kind = "message";
            rule.kind_mask = hook_event_kind_mask("message");
            rule.argv = {python_bin, fs_string(script), fs_string(out_file), evil_arg};
            rule.timeout_ms = 5000;
            runner.set_rules({rule});
            require(runner.has_hooks(), "runner has hooks");
            require(runner.rule_count() == 1UZ, "runner rule count == 1");

            // Unsubscribed kind is short-circuited without execution.
            runner.enqueue({{"seq", 1}, {"kind", "notify"}, {"session", "s1"}, {"payload", Json::object()}}, "run-1");
            runner.enqueue({{"seq", 2}, {"kind", "message"}, {"session", "s1"}, {"payload", {{"id", "m1"}}}}, "run-1");
            wait_until([&] { return runner.stats().executed == 1U; });
            require(!std::filesystem::exists(marker_file), "shell injection marker must not exist");

            std::ifstream in(out_file);
            std::string captured;
            std::getline(in, captured);
            // A hook that calls shellsteadctl needs the endpoint and, for a TCP
            // endpoint, the token file. Without the latter it is refused.
            require(captured == "message|s1|2|" + evil_arg + "|/tmp/test.sock|/tmp/test.token|none",
                    "hook env, stdin and literal arg mismatch: " + captured);
            runner.shutdown();
        }

        // 2a. Inherited SHELLSTEAD_TOKEN_FILE must be stripped when daemon sets none.
        {
            const auto out_file = tmp_dir / "hook_env_empty_token.txt";
            const auto script = tmp_dir / "emit_token.py";
            {
                std::ofstream f(script);
                f << "import os, sys\n"
                  << "with open(sys.argv[1], 'w') as out:\n"
                  << "    out.write(os.environ.get('SHELLSTEAD_TOKEN_FILE', 'MISSING'))\n";
            }
            const shellstead::test::ScopedEnvVar inherited_token("SHELLSTEAD_TOKEN_FILE", "/tmp/leaked.token");
            HookRunner runner;
            runner.configure_environment("/tmp/test.sock", fs_string(tmp_dir));
            HookRule rule;
            rule.kind = "message";
            rule.kind_mask = hook_event_kind_mask("message");
#ifdef _WIN32
            rule.argv = {"python", fs_string(script), fs_string(out_file)};
#else
            rule.argv = {"python3", fs_string(script), fs_string(out_file)};
#endif
            rule.timeout_ms = 5000;
            rule.stdin_mode = HookStdinMode::none;
            runner.set_rules({rule});
            runner.enqueue({{"seq", 21}, {"kind", "message"}, {"session", "s1"}, {"payload", Json::object()}}, "run-1");
            wait_until([&] { return runner.stats().executed == 1U; });
            std::ifstream in(out_file);
            std::string captured;
            std::getline(in, captured);
            require(captured == "MISSING", "inherited SHELLSTEAD_TOKEN_FILE leaked into hook: " + captured);
            runner.shutdown();
        }

#ifndef _WIN32
        // 2c. Bare executable placed in CWD must not be executed when CWD is not on PATH.
        {
            const auto cwd_exe = tmp_dir / "shadow-hook-bin";
            {
                std::ofstream f(cwd_exe);
                f << "#!/bin/sh\nexit 0\n";
            }
            std::filesystem::permissions(cwd_exe,
                std::filesystem::perms::owner_all);
            const auto old_cwd = std::filesystem::current_path();
            const shellstead::test::ScopeExit restore_cwd([&]() noexcept {
                std::error_code ec;
                std::filesystem::current_path(old_cwd, ec);
            });
            std::filesystem::current_path(tmp_dir);
            HookRunner runner;
            HookRule rule;
            rule.kind = "message";
            rule.kind_mask = hook_event_kind_mask("message");
            rule.argv = {"shadow-hook-bin"};
            rule.timeout_ms = 1000;
            rule.stdin_mode = HookStdinMode::none;
            runner.set_rules({rule});
            runner.enqueue({{"seq", 22}, {"kind", "message"}, {"session", "s1"}, {"payload", Json::object()}}, "run-1");
            wait_until([&] { return runner.stats().failed == 1U; });
            runner.shutdown();
        }
#endif

#ifdef _WIN32
        // 2b. A program name that is not valid UTF-8 cannot be converted for
        // CreateProcessW. The rule must fail alone. Before, the exception left
        // the worker thread and ended the whole process.
        {
            HookRunner runner;
            HookRule rule;
            rule.kind = "message";
            rule.kind_mask = hook_event_kind_mask("message");
            rule.argv = {std::string("C:\\Users\\M\xFCller\\hook.exe")};
            rule.timeout_ms = 1000;
            rule.stdin_mode = HookStdinMode::none;
            runner.set_rules({rule});
            runner.enqueue({{"seq", 3}, {"kind", "message"}, {"session", "s1"}, {"payload", Json::object()}}, "run-1");
            wait_until([&] { return runner.stats().failed == 1U; });
            runner.shutdown();
        }
#endif

#ifndef _WIN32
        // 3. Timeout & process-group kill (child spawns a background grandchild that would linger without pgid kill).
        {
            const auto pgid_file = tmp_dir / "grandchild.pid";
            const auto script = tmp_dir / "hang.py";
            {
                std::ofstream f(script);
                f << "import subprocess, sys, time\n"
                  << "p = subprocess.Popen(['sleep', '30'])\n"
                  << "with open(sys.argv[1], 'w') as out: out.write(str(p.pid))\n"
                  << "time.sleep(30)\n";
            }
            HookRunner runner;
            HookRule rule;
            rule.kind = "status";
            rule.kind_mask = hook_event_kind_mask("status");
            rule.argv = {"python3", fs_string(script), fs_string(pgid_file)};
            rule.timeout_ms = 250;
            rule.stdin_mode = HookStdinMode::none;
            runner.set_rules({rule});
            runner.enqueue({{"seq", 10}, {"kind", "status"}, {"session", "s-timeout"}, {"payload", Json::object()}}, "run-2");
            wait_until([&] { return runner.stats().timed_out == 1U; });
            if (std::filesystem::exists(pgid_file)) {
                std::ifstream pf(pgid_file);
                pid_t gc_pid = -1;
                if (pf >> gc_pid && gc_pid > 1) {
                    auto is_dead = [gc_pid]() -> bool {
                        if (::kill(gc_pid, 0) != 0) return true;
                        std::ifstream st("/proc/" + std::to_string(gc_pid) + "/status");
                        std::string line;
                        while (std::getline(st, line)) {
                            if (line.starts_with("State:") && line.find('Z') != std::string::npos) return true;
                        }
                        return false;
                    };
                    wait_until(is_dead, 2000);
                }
            }
            runner.shutdown();
        }

        // 6. Opt-in trailing-edge debounce: rapid burst executes once with the latest seq.
        {
            const auto deb_file = tmp_dir / "debounce.txt";
            const auto script = tmp_dir / "deb.py";
            {
                std::ofstream f(script);
                f << "import os, sys\n"
                  << "with open(sys.argv[1], 'a') as out:\n"
                  << "    out.write(os.environ.get('SHELLSTEAD_EVENT_SEQ','') + '\\n')\n";
            }
            HookRunner runner;
            HookRule rule;
            rule.kind = "tree.changed";
            rule.kind_mask = hook_event_kind_mask("tree.changed");
            rule.argv = {"python3", fs_string(script), fs_string(deb_file)};
            rule.timeout_ms = 3000;
            rule.debounce_ms = 120;
            rule.stdin_mode = HookStdinMode::none;
            runner.set_rules({rule});
            for (std::uint64_t seq = 1; seq <= 5; ++seq) {
                runner.enqueue({{"seq", seq}, {"kind", "tree.changed"}, {"session", ""}, {"payload", Json::object()}}, "run-deb");
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            wait_until([&] { return runner.stats().executed == 1U; });
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            require(runner.stats().executed == 1U, "debounced burst executed exactly once");
            std::ifstream in(deb_file);
            std::string line;
            std::getline(in, line);
            require(line == "5", "debounced burst delivered latest seq");
            runner.shutdown();
        }

        // 4. Queue coalescing under flood: 400 rapid wake events for same (kind, session) coalesce without losing work.
        {
            HookRunner runner;
            HookRule rule;
            rule.kind = "message";
            rule.kind_mask = hook_event_kind_mask("message");
            rule.argv = {"/bin/sleep", "0.15"};
            rule.timeout_ms = 2000;
            rule.stdin_mode = HookStdinMode::none;
            runner.set_rules({rule});
            for (std::uint64_t i = 1; i <= 400; ++i) {
                runner.enqueue({{"seq", i}, {"kind", "message"}, {"session", "s-flood"}, {"payload", Json::object()}}, "run-3");
            }
            wait_until([&] { return runner.stats().executed >= 1U; });
            const auto st = runner.stats();
            require(st.coalesced > 0U, "flood events coalesced");
            require(st.dropped == 0U, "flood events not dropped");
            runner.shutdown();
        }

        // 5. Security: load_file refuses group/world-writable hooks.conf and symlinks.
        {
            const auto bad_conf = tmp_dir / "writable_hooks.conf";
            {
                std::ofstream f(bad_conf);
                f << "on message /bin/true\n";
            }
            const int bad_chmod = ::chmod(fs_string(bad_conf).c_str(), 0666);
            require(bad_chmod == 0, "chmod bad_conf to 0666");
            HookRunner runner;
            require(!runner.load_file(bad_conf), "world-writable hooks.conf rejected");
            require(!runner.has_hooks(), "no hooks loaded from rejected conf");

            const auto good_conf = tmp_dir / "good_hooks.conf";
            {
                std::ofstream f(good_conf);
                f << "on message stdin=none /bin/true\n";
            }
            const int good_chmod = ::chmod(fs_string(good_conf).c_str(), 0600);
            require(good_chmod == 0, "chmod good_conf to 0600");
            const bool loaded_good = runner.load_file(good_conf);
            require(loaded_good, "private hooks.conf loaded");
            require(runner.has_hooks(), "runner has hooks after valid load_file");
            runner.shutdown();
        }
#endif

        std::error_code ec;
        std::filesystem::remove_all(tmp_dir, ec);
    } catch (const std::exception& error) {
        std::cerr << "hook runner test: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "PASS: hook_runner_test\n";
    return 0;
}
