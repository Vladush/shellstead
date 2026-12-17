#include "shellstead/hook_runner.hpp"
#include <cassert>
#include <chrono>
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
template <class Pred>
void wait_until(const Pred& pred, int timeout_ms = 5000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    assert(pred());
}
} // namespace

int main() {
    using namespace shellstead;

    // 1. Parser validation & O(1) bitmask checks.
    assert(hook_event_kind_mask("message") != 0U);
    assert(hook_event_kind_mask("peer.expired") != 0U);
    assert(hook_event_kind_mask("unknown.kind") == 0U);
    assert((hook_event_kind_mask("*") & hook_event_kind_mask("message")) != 0U);

    {
        const auto rules = parse_hooks_conf(
            "# comment\n"
            "\n"
            "on message timeout=1500 stdin=json debounce=50 /bin/echo \"hello world\"\n"
            "on peer.expired stdin=none /bin/true\n");
        assert(rules.size() == 2UZ);
        assert(rules.at(0).kind == "message");
        assert(rules.at(0).timeout_ms == 1500);
        assert(rules.at(0).debounce_ms == 50);
        assert(rules.at(0).stdin_mode == HookStdinMode::json);
        assert(rules.at(0).argv.size() == 2UZ);
        assert(rules.at(0).argv.at(1) == "hello world");
        assert(rules.at(1).stdin_mode == HookStdinMode::none);
    }

    // Invalid kind throws.
    {
        bool threw = false;
        try { (void)parse_hooks_conf("on bogus.kind /bin/true\n"); }
        catch (const std::runtime_error&) { threw = true; }
        assert(threw);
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
              << "str(data.get('seq',0)) + '|' + sys.argv[2])\n";
        }
        HookRunner runner;
        runner.configure_environment("/tmp/test.sock", fs_string(tmp_dir));
        // Argument contains shell metacharacters; direct posix_spawn must pass it literally without executing touch.
        const std::string evil_arg = ";touch " + fs_string(marker_file);
        HookRule rule;
        rule.kind = "message";
        rule.kind_mask = hook_event_kind_mask("message");
        rule.argv = {"python3", fs_string(script), fs_string(out_file), evil_arg};
        rule.timeout_ms = 5000;
        runner.set_rules({rule});
        assert(runner.has_hooks());
        assert(runner.rule_count() == 1UZ);

        // Unsubscribed kind is short-circuited without execution.
        runner.enqueue({{"seq", 1}, {"kind", "notify"}, {"session", "s1"}, {"payload", Json::object()}}, "run-1");
        runner.enqueue({{"seq", 2}, {"kind", "message"}, {"session", "s1"}, {"payload", {{"id", "m1"}}}}, "run-1");
        wait_until([&] { return runner.stats().executed == 1U; });
        assert(!std::filesystem::exists(marker_file));

        std::ifstream in(out_file);
        std::string captured;
        std::getline(in, captured);
        assert(captured == "message|s1|2|" + evil_arg);
        runner.shutdown();
    }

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
        assert(runner.stats().executed == 1U);
        std::ifstream in(deb_file);
        std::string line;
        std::getline(in, line);
        assert(line == "5");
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
        assert(st.coalesced > 0U);
        assert(st.dropped == 0U);
        runner.shutdown();
    }

    // 5. Security: load_file refuses group/world-writable hooks.conf and symlinks.
    {
        const auto bad_conf = tmp_dir / "writable_hooks.conf";
        {
            std::ofstream f(bad_conf);
            f << "on message /bin/true\n";
        }
        assert(::chmod(fs_string(bad_conf).c_str(), 0666) == 0);
        HookRunner runner;
        assert(!runner.load_file(bad_conf));
        assert(!runner.has_hooks());

        const auto good_conf = tmp_dir / "good_hooks.conf";
        {
            std::ofstream f(good_conf);
            f << "on message stdin=none /bin/true\n";
        }
        assert(::chmod(fs_string(good_conf).c_str(), 0600) == 0);
        assert(runner.load_file(good_conf));
        assert(runner.has_hooks());
        runner.shutdown();
    }
#endif

    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    std::cout << "PASS: hook_runner_test\n";
    return 0;
}
