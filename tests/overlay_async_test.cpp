#include "shellstead/mux.hpp"
#include "shellstead/overlay_file_reader.hpp"
#include "test_support.hpp"
#include <condition_variable>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <thread>

namespace {
using namespace shellstead;
using namespace std::chrono_literals;
using shellstead::test::eventually;
using shellstead::test::require;
using shellstead::test::TemporaryDirectory;
void write(const std::filesystem::path& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary); file << text; require(bool(file), "write fixture");
}
struct Gate {
    std::mutex mutex;
    std::condition_variable changed;
    std::filesystem::path path;
    unsigned entered = 0;
    bool released = true;
    void arm(const std::filesystem::path& value) { std::scoped_lock lock(mutex); path = value; entered = 0; released = false; }
    void read(const std::filesystem::path& value) {
        std::unique_lock lock(mutex);
        if (path != value || released) return;
        ++entered; changed.notify_all(); changed.wait(lock, [&] { return released; });
    }
    bool started(unsigned count = 1) { std::scoped_lock lock(mutex); return entered >= count; }
    void release() { std::scoped_lock lock(mutex); released = true; changed.notify_all(); }
};
Json request(std::string command, Json args = Json::object(), const std::string& target = "active") {
    if (args.is_null()) args = Json::object();
    return {{"cmd", std::move(command)}, {"args", std::move(args)}, {"target", target}};
}
Json resolve(MuxState& state, ControlReply reply, bool ok = true) {
    Json value;
    if (reply.completion.valid()) {
        eventually([&] { state.tick(); return reply.completion.wait_for(0ms) == std::future_status::ready; }, "deferred response");
        value = reply.completion.get();
    } else value = reply.response;
    if (value.value("ok", false) != ok) throw std::runtime_error("unexpected reply: " + value.dump());
    return ok ? value.at("result") : value;
}
Json call(MuxState& state, const Json& input, bool ok = true) { return resolve(state, state.dispatch(input), ok); }
Json session(MuxState& state, const std::string& id) {
    auto tree = call(state, request("tree")).at("tree");
    for (auto& ws : tree.at("workspaces")) for (auto& item : ws.at("sessions")) if (item.at("id") == id) return item;
    throw std::runtime_error("session not found in fixture");
}
void reader_capacity() {
    TemporaryDirectory temporary;
    const auto path = temporary.path / "read.txt"; write(path, "read content\n");
    auto gate = std::make_shared<Gate>(); gate->arm(path);
    OverlayFileReader reader([gate](const auto& file) { gate->read(file); }, 3, 2);
    const shellstead::test::ScopeExit release([gate] { gate->release(); }); // release gates before reader destruction even on failure
    auto one = reader.submit("one", 1, path, {}), two = reader.submit("two", 2, path, {});
    eventually([&] { return gate->started(2); }, "both workers reading");
    auto three = reader.submit("three", 3, path, {});
    require(one && two && three && !reader.submit("full", 4, path, {}), "bounded outstanding reads");
    three->store(true); gate->release();
    eventually([&] { return reader.status().at("completed") == 3; }, "read completion messages");
    require(!reader.submit("unread", 5, path, {}), "unread completions count against capacity");
    auto results = reader.take_completed(); require(results.size() == 3, "every admitted read has a completion");
    for (const auto& result : results) {
        if (result.job == "three") require(result.ticket->load() && result.content.empty(), "queued cancellation skips I/O");
        else require(result.content == "read content\n" && result.error.empty(), "read content survives completion");
    }
    require(bool(reader.submit("reused", 6, path, {})), "consumed completion frees admission");
    eventually([&] { return reader.status().at("completed") == 1; }, "reused read finished");
    std::ignore = reader.take_completed();
#ifndef _WIN32
    // M4 Option B: initial symlink resolves once; --follow refresh rejects symlink swaps.
    const auto target = temporary.path / "target.txt";
    const auto secret = temporary.path / "secret.txt";
    write(target, "target-v1\n");
    write(secret, "SECRET\n");
    const auto symlink_log = temporary.path / "latest.log";
    std::filesystem::create_symlink(target, symlink_log);
    require(bool(reader.submit("sym-open", 7, symlink_log, {}, true)), "initial symlink submit");
    eventually([&] { return reader.status().at("completed") == 1; }, "initial symlink read finished");
    auto sym_res = reader.take_completed();
    require(sym_res.size() == 1 && sym_res[0].content == "target-v1\n" && sym_res[0].resolved_path == std::filesystem::canonical(target),
            "initial symlink open resolves target");
    std::filesystem::remove(sym_res[0].resolved_path);
    std::filesystem::create_symlink(secret, sym_res[0].resolved_path);
    require(bool(reader.submit("sym-follow", 8, sym_res[0].resolved_path, {}, false)), "follow symlink submit");
    eventually([&] { return reader.status().at("completed") == 1; }, "follow symlink swap finished");
    auto follow_res = reader.take_completed();
    require(follow_res.size() == 1 && !follow_res[0].error.empty() && follow_res[0].content.empty(),
            "symlink swap on follow must fail cleanly");

    const auto logs_dir = temporary.path / "logs";
    const auto secret_dir = temporary.path / "secret_dir";
    std::filesystem::create_directory(logs_dir);
    std::filesystem::create_directory(secret_dir);
    write(logs_dir / "app.log", "app-v1\n");
    write(secret_dir / "app.log", "SECRET_DIR\n");
    require(bool(reader.submit("dir-open", 9, logs_dir / "app.log", {}, true)), "initial parent dir open");
    eventually([&] { return reader.status().at("completed") == 1; }, "initial parent dir read finished");
    auto dir_res = reader.take_completed();
    require(dir_res.size() == 1 && dir_res[0].content == "app-v1\n" && !dir_res[0].resolved_path.empty(),
            "initial read resolves canonical path");
    std::filesystem::remove_all(logs_dir);
    std::filesystem::create_symlink(secret_dir, logs_dir);
    require(bool(reader.submit("dir-follow", 10, logs_dir / "app.log", {}, false)), "parent symlink swap follow submit");
    eventually([&] { return reader.status().at("completed") == 1; }, "parent symlink swap follow finished");
    auto dir_follow = reader.take_completed();
    require(dir_follow.size() == 1 && !dir_follow[0].error.empty() && dir_follow[0].content.empty(),
            "parent directory symlink swap on follow must fail cleanly");
#endif
    reader.shutdown(); reader.shutdown();
    require(!reader.submit("stopped", 7, path, {}), "shutdown rejects admission");
    std::cout << "PASS: file reader bounds queued/active/completed work and cancels queued reads\n";
}
void model_responsiveness() {
    TemporaryDirectory temporary;
    const auto base = std::filesystem::canonical(temporary.path);
    const auto path = base / "follow.txt"; write(path, "initial\n");
    auto gate = std::make_shared<Gate>();
    MuxOptions options;
    options.cwd = fs_string(temporary.path); options.socket = fs_string(temporary.path / "unused.sock");
    options.child_endpoint = options.socket;
#ifdef _WIN32
    auto shell = environment_value("COMSPEC"); options.shell = {shell.empty() ? "cmd.exe" : shell, "/D", "/Q"};
    const std::string command = "echo FILE_READER_OTHER_PROCESS";
#else
    options.shell = {"/bin/sh", "-i"}; const std::string command = "printf FILE_READER_OTHER_PROCESS";
#endif
    options.before_overlay_read = [gate](const auto& file) { gate->read(file); };
    MuxState state(options);
    const shellstead::test::ScopeExit release([gate] { gate->release(); });
    state.start();
    auto first = call(state, request("tree")).at("tree").at("workspaces")[0].at("sessions")[0].at("id").get<std::string>();
    auto second = call(state, request("session.new", {{"name", "other"}})).at("id").get<std::string>();
    auto client = call(state, request("shellstead.attach")).at("client");

    // A close reply fences actual cleanup. A subsequent result query must also
    // observe cancellation even if no periodic tick occurred after that cleanup.
#ifdef _WIN32
    const std::string long_command = "ping -n 60 127.0.0.1 >NUL";
#else
    const std::string long_command = "sleep 60";
#endif
    auto process_id = call(state, request("session.overlay.open", {{"command", long_command}}, second)).at("jobID").get<std::string>();
    auto closing = state.dispatch(request("session.overlay.close", {}, second));
    require(closing.completion.valid(), "process close waits for retirement");
    require(closing.completion.wait_for(5s) == std::future_status::ready && closing.completion.get().at("ok"), "close finishes without tick");
    auto closed = state.dispatch(request("shellstead.overlay.result", {}, process_id));
    require(!closed.completion.valid() && closed.response.at("result").at("overlay").at("result") == "cancelled", "result after close cannot depend on next tick");

    // Initial admission reserves the slot but neither blocks dispatch nor
    // publishes an empty overlay. Close must settle that opening request.
    gate->arm(path);
    auto opened = state.dispatch(request("session.overlay.open", {{"file", fs_string(path)}}, first));
    require(opened.completion.valid(), "initial file open is deferred");
    eventually([&] { return gate->started(); }, "initial read gate");
    require(session(state, first).at("overlays").empty(), "pending first read is hidden");
    call(state, request("session.overlay.open", {{"text", "occupied"}}, first), false);
    call(state, request("session.overlay.close", {}, first));
    require(opened.completion.wait_for(0ms) == std::future_status::ready, "close resolves pending open without waiting on read");
    resolve(state, std::move(opened), false);
    call(state, request("session.overlay.open", {{"text", "replacement"}}, first));
    gate->release();
    eventually([&] { state.tick(); return call(state, request("version")).at("fileReads").at("outstanding") == 0; }, "cancelled read drained");
    require(session(state, first).at("overlays")[0].at("content") == "replacement", "late initial read cannot replace new overlay");
    call(state, request("session.overlay.close", {}, first));

    // Preserve initial error semantics and free the reservation on failure.
    call(state, request("session.overlay.open", {{"file", fs_string(temporary.path / "missing")}}, first), false);
    require(session(state, first).at("overlays").empty(), "failed first read rolls back reservation");
    call(state, request("session.overlay.open", {{"file", fs_string(path)}, {"follow", true}}, first));
    require(session(state, first).at("overlays")[0].at("content") == "initial\n", "open waits for initial contents");
    gate->arm(path); write(path, "stale update\n");
    eventually([&] { state.tick(); return gate->started(); }, "follow refresh gate");
    auto waiting = state.dispatch(request("session.wait", {{"status", "completed"}, {"timeoutMs", 50}}, second));
    auto process = state.dispatch(request("session.overlay.open", {{"command", command}, {"block", true}}, second));
    const auto began = std::chrono::steady_clock::now();
    call(state, request("version")); call(state, request("session.status", {{"status", "idle"}}, second));
    call(state, request("shellstead.snapshot", {{"client", client}})); state.tick();
    require(std::chrono::steady_clock::now() - began < 1s, "model control remains responsive during read");
    require(resolve(state, std::move(waiting), false).at("error") == "session wait timed out", "wait expiry runs while read blocked");
    require(resolve(state, std::move(process)).at("overlay").at("result") == "exited", "unrelated process overlay completes while read blocked");
    require(call(state, request("version")).at("fileReads").at("active") == 1, "file is still blocked throughout other work");
    require(session(state, first).at("overlays")[0].at("content") == "initial\n", "refresh keeps previous content until commit");
    call(state, request("session.overlay.close", {}, first));
    call(state, request("session.overlay.open", {{"text", "new generation"}}, first));
    gate->release();
    eventually([&] { state.tick(); return call(state, request("version")).at("fileReads").at("outstanding") == 0; }, "stale refresh drained");
    require(session(state, first).at("overlays")[0].at("content") == "new generation", "late refresh cannot resurrect old overlay");
    call(state, request("session.overlay.close", {}, first));

    // Transport cancellation (disconnect or deferred admission rejection) uses
    // the same idempotent reservation rollback, with no synchronous I/O wait.
    gate->arm(path);
    auto cancelled = state.dispatch(request("session.overlay.open", {{"file", fs_string(path)}}, first));
    eventually([&] { return gate->started(); }, "cancelled open read gate");
    require(bool(cancelled.cancel), "pending open has cancellation");
    cancelled.cancel(); cancelled.cancel(); resolve(state, std::move(cancelled), false);
    gate->release();
    eventually([&] { state.tick(); return call(state, request("version")).at("fileReads").at("outstanding") == 0; }, "disconnect read drained");
    call(state, request("session.overlay.open", {{"text", "slot recovered"}}, first));
    call(state, request("session.overlay.close", {}, first));

    // Closing the containing session invalidates its reservation as well.
    gate->arm(path);
    auto removed = state.dispatch(request("session.overlay.open", {{"file", fs_string(path)}}, first));
    eventually([&] { return gate->started(); }, "session-close read gate");
    call(state, request("session.close", {}, first)); resolve(state, std::move(removed), false);
    gate->release();
    eventually([&] { state.tick(); return call(state, request("version")).at("fileReads").at("outstanding") == 0; }, "removed-session read drained");

    // Shutdown resolves pending opens and releases the model lock before joining
    // an active read. It must not claim that an uninterruptible read was stopped.
    gate->arm(path);
    auto pending = state.dispatch(request("session.overlay.open", {{"file", fs_string(path)}}, second));
    eventually([&] { return gate->started(); }, "shutdown read gate");
    auto shutting = std::async(std::launch::async, [&] { return state.shutdown(); });
    const shellstead::test::ScopeExit shutdown_release([gate] { gate->release(); }); // must precede the future's joining destructor
    eventually([&] { return call(state, request("version")).at("fileReads").at("stopping").get<bool>(); }, "reader shutdown admission fence");
    require(pending.completion.wait_for(0ms) == std::future_status::ready, "shutdown settles pending initial open before join");
    resolve(state, std::move(pending), false);
    require(shutting.wait_for(0ms) != std::future_status::ready, "shutdown waits for active read ownership");
    call(state, request("session.overlay.open", {{"file", fs_string(path)}}, second), false);
    gate->release();
    require(shutting.wait_for(5s) == std::future_status::ready, "shutdown joins after read returns");
    require(shutting.get().at("error").get<std::string>().empty(), "shutdown after async file reads");
    std::cout << "PASS: gated initial/follow reads, responsive control/tick, stale rollback, cancellation and shutdown\n";
}
}
int main() {
    try { reader_capacity(); model_responsiveness(); }
    catch (const std::exception& error) { std::cerr << "Overlay async: " << error.what() << '\n'; return EXIT_FAILURE; }
}
