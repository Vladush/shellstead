#include "shellstead/mux.hpp"
#include "shellstead/pty_session.hpp"
#include <algorithm>
#include <charconv>
#include <fstream>
#include <regex>

namespace shellstead {
namespace {
using Clock = std::chrono::steady_clock;
bool toggle(const Json& args, bool current) {
    auto mode = args.value("mode", std::string("toggle"));
    if (mode == "on" || mode == "show") return true;
    if (mode == "off" || mode == "hide") return false;
    if (mode == "toggle") return !current;
    throw std::runtime_error("mode must be on/show, off/hide or toggle");
}
std::uint64_t parse_sequence(const std::string& s) {
    std::uint64_t result = 0; auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), result);
    if (ec != std::errc{} || end != s.data() + s.size()) throw std::runtime_error("invalid sequence");
    return result;
}
std::string plain_name(const Json& args, const char* key, const std::string& fallback) {
    auto value = args.value(key, fallback);
    if (value.empty() || value.size() > 256 || value.find_first_of("\r\n\t") != std::string::npos)
        throw std::runtime_error(std::string(key) + " must be nonempty, single-line text (max 256 bytes)");
    return value;
}
}
struct MuxState::Impl {
    struct Pane {
        struct ExitState { std::atomic<bool> exited{false}; std::atomic<int> code{0}; };
        std::string id = uuid(), role, cwd, command;
        PtySession terminal;
        std::shared_ptr<ExitState> exit_state = std::make_shared<ExitState>();
        std::atomic<bool>& exited = exit_state->exited;
        std::atomic<int>& code = exit_state->code;
        bool reported = false;
    };
    struct Session {
        std::string id = uuid(), name, cwd, status = "idle", color, parent;
        std::shared_ptr<Pane> primary, split, scratch;
        bool split_visible = false, scratch_visible = false, split_focused = false;
        std::string axis = "vertical";
        double ratio = .5;
        std::map<std::string, std::string> overlays; // pane key -> job id
    };
    struct Workspace {
        std::string id = uuid(), name;
        std::vector<std::shared_ptr<Session>> sessions;
    };
    struct Window {
        std::string id = uuid(), name = "shellstead", selected;
        std::vector<Workspace> workspaces;
    };
    struct Job {
        std::string id = uuid(), kind, session, window, pane;
        Json args, result = {{"result", "pending"}};
        bool done = false, waiting = false;
        int percent = 100;
        std::shared_ptr<Pane> process;
        std::promise<Json> promise;
        std::shared_future<Json> future = promise.get_future().share();
    };
    struct Client { std::string window; Clock::time_point seen = Clock::now(); };
    MuxOptions options;
    mutable std::mutex mutex;
    EventRingBuffer events;
    std::vector<Window> windows;
    std::map<std::string, std::shared_ptr<Job>> jobs;
    std::deque<std::string> completed;
    std::map<std::string, Client> clients;
    std::shared_ptr<Pane> quick;
    std::string quick_window;
    bool quick_visible = false, stopping = false, layout_dirty = false;
    std::uint64_t revision = 1;
    std::string selected_window;
    explicit Impl(MuxOptions value) : options(std::move(value)) {}
    ~Impl() {
        std::vector<std::shared_ptr<Job>> pending;
        for (auto& [id, job] : jobs) if (!job->done) pending.push_back(job);
        for (auto& job : pending) finish(job, {{"result", "cancelled"}, {"reason", "daemon-stopped"}});
        // All PTYs belong to this process; destroying the GUI cannot reach these owners.
        jobs.clear(); windows.clear(); quick.reset();
    }
    void changed() { ++revision; layout_dirty = true; }
    Window& window(const Json& args) {
        auto target = args.value("window", std::string("active"));
        if (target == "active") target = selected_window;
        Window* found = nullptr;
        for (auto& w : windows) if (!target.empty() && w.id.starts_with(target)) {
            if (found) throw std::runtime_error("ambiguous window"); found = &w;
        }
        if (!found) throw std::runtime_error("window not found"); return *found;
    }
    std::shared_ptr<Session> session(Window& w, std::string target) {
        if (target == "active") target = w.selected;
        if (auto colon = target.find(':'); colon != std::string::npos) target.resize(colon);
        std::shared_ptr<Session> found;
        for (auto& ws : w.workspaces) for (auto& s : ws.sessions)
            if (!target.empty() && s->id.starts_with(target)) { if (found) throw std::runtime_error("ambiguous session"); found = s; }
        if (!found) throw std::runtime_error("session not found"); return found;
    }
    Workspace& workspace(Window& w, const std::string& target) {
        if (target == "active" || target.empty()) {
            for (auto& ws : w.workspaces) for (auto& s : ws.sessions) if (s->id == w.selected) return ws;
            return w.workspaces.front();
        }
        Workspace* found = nullptr;
        for (auto& ws : w.workspaces) if (ws.id.starts_with(target) || ws.name == target) {
            if (found) throw std::runtime_error("ambiguous workspace"); found = &ws;
        }
        if (!found) throw std::runtime_error("workspace not found"); return *found;
    }
    std::shared_ptr<Pane> spawn(const std::string& sid, const std::string& role, const std::string& cwd, const std::string& command = {}) {
        if (!std::filesystem::is_directory(fs_path(cwd))) throw std::runtime_error("working directory does not exist");
        auto pane = std::make_shared<Pane>(); pane->role = role; pane->cwd = cwd; pane->command = command;
        auto argv = options.shell;
        if (!command.empty()) {
#ifdef _WIN32
            auto shell = environment_value("COMSPEC"); argv = {shell.empty() ? "cmd.exe" : shell, "/D", "/S", "/C", command};
#else
            argv = {"/bin/sh", "-c", command};
#endif
        }
        SpawnOptions opts{argv, cwd, {{"SHELLSTEAD_SOCKET", options.child_endpoint}, {"SHELLSTEAD_SESSION_ID", sid},
            {"SHELLSTEAD_PANE_ID", pane->id}, {"SHELLSTEAD_STATE_DIR", fs_string(fs_path(options.socket).parent_path())},
            {"TERM", "xterm-256color"}, {"COLORTERM", "truecolor"}}, 100, 30};
        if (!options.token_file.empty()) opts.environment["SHELLSTEAD_TOKEN_FILE"] = options.token_file;
        for (const auto& [key, value] : opts.environment)
            if (key.starts_with("SHELLSTEAD_")) opts.environment["AGTERM_" + key.substr(11)] = value;
        // The callback must never acquire the last Pane owner and destroy/join
        // its own PTY reader/waiter thread during concurrent session closure.
        pane->terminal.spawn(opts, [state = pane->exit_state](int code) {
            state->code = code; state->exited = true;
        });
        return pane;
    }
    std::shared_ptr<Session> add_session(Window& w, Workspace& ws, const Json& args, std::string parent = {}) {
        std::size_t count = 0; for (auto& win : windows) for (auto& space : win.workspaces) count += space.sessions.size();
        if (count >= 128) throw std::runtime_error("session limit reached (128)");
        auto s = std::make_shared<Session>(); s->parent = std::move(parent);
        s->name = plain_name(args, "name", "shell"); s->cwd = args.value("cwd", options.cwd);
        s->primary = spawn(s->id, "left", s->cwd, args.value("command", std::string{}));
        ws.sessions.push_back(s); if (!args.value("noSelect", false)) w.selected = s->id;
        events.publish("session.created", s->id, {{"name", s->name}}); changed(); return s;
    }
    std::shared_ptr<Pane> pane(const std::shared_ptr<Session>& s, const Json& args, const std::string& target = {}) {
        std::string role = s->scratch_visible ? "scratch" : (s->split_focused && s->split_visible ? "right" : "left");
        if (auto colon = target.find(':'); colon != std::string::npos) role = target.substr(colon + 1);
        role = args.value("pane", role);
        if (args.contains("paneID")) {
            const auto id = args.at("paneID").get<std::string>();
            for (auto p : {s->primary, s->split, s->scratch}) if (p && p->id == id) return p;
            for (auto& [key, jobid] : s->overlays) { auto& j = jobs.at(jobid); if (j->process && j->process->id == id) return j->process; }
            throw std::runtime_error("pane not found");
        }
        if (role == "primary" || role == "top") role = "left";
        if (role == "split" || role == "bottom") role = "right";
        auto p = role == "left" ? s->primary : role == "right" ? s->split : role == "scratch" ? s->scratch : nullptr;
        if (!p) throw std::runtime_error("pane not found"); return p;
    }
    std::shared_ptr<Pane> pane_id(const std::string& id) {
        if (quick && quick->id == id) return quick;
        for (auto& w : windows) for (auto& ws : w.workspaces) for (auto& s : ws.sessions)
            for (auto p : {s->primary, s->split, s->scratch}) if (p && p->id == id) return p;
        for (auto& [key, j] : jobs) if (j->process && j->process->id == id) return j->process;
        throw std::runtime_error("pane not found");
    }
    Json session_json(const std::shared_ptr<Session>& s, const Window& w) {
        Json surfaces = Json::array();
        for (auto p : {s->primary, s->split, s->scratch}) if (p) {
            bool visible = p == s->scratch ? s->scratch_visible : !s->scratch_visible && (p == s->primary || s->split_visible);
            surfaces.push_back({{"id", s->id + ":" + p->role}, {"paneID", p->id}, {"kind", p->role == "left" ? "primary" : p->role},
                {"active", visible && (p == s->scratch || (p == s->split) == s->split_focused)}, {"visible", visible},
                {"exited", p->exited.load()}, {"exitCode", p->code.load()}});
        }
        Json overlays = Json::array();
        for (auto& [key, jid] : s->overlays) {
            auto& j = jobs.at(jid);
            overlays.push_back({{"id", jid}, {"pane", key}, {"paneID", j->process->id}, {"sizePercent", j->percent}});
        }
        Json node = {{"id", s->id}, {"name", s->name}, {"cwd", s->cwd}, {"active", s->id == w.selected},
            {"status", s->status}, {"statusColor", s->color}, {"flagged", false}, {"split", s->split_visible},
            {"splitAxis", s->axis}, {"splitRatio", s->ratio}, {"splitFocused", s->split_focused},
            {"scratch", s->scratch_visible}, {"overlay", !overlays.empty()}, {"overlays", overlays}, {"surfaces", surfaces}};
        if (!s->parent.empty()) node["parentID"] = s->parent;
        return node;
    }
    Json tree(Window& w) {
        Json spaces = Json::array();
        for (auto& ws : w.workspaces) {
            Json sessions = Json::array(); bool active = false;
            for (auto& s : ws.sessions) {
                if (s->id == w.selected) active = true;
                if (!s->parent.empty()) continue;
                auto node = session_json(s, w); node["companions"] = Json::array();
                for (auto& child : ws.sessions) if (child->parent == s->id) node["companions"].push_back(session_json(child, w));
                sessions.push_back(std::move(node));
            }
            spaces.push_back({{"id", ws.id}, {"name", ws.name}, {"active", active}, {"sessions", sessions}});
        }
        return {{"workspaces", spaces}};
    }
    Json job_response(const std::shared_ptr<Job>& j) { return success({{"id", j->id}, {j->kind, j->result}}); }
    void finish(const std::shared_ptr<Job>& j, Json result) {
        if (j->done) return;
        j->done = true; j->result = std::move(result);
        if (j->kind == "overlay") {
            for (auto& w : windows) for (auto& ws : w.workspaces) for (auto& s : ws.sessions) if (s->id == j->session) {
                auto it = s->overlays.find(j->pane); if (it != s->overlays.end() && it->second == j->id) s->overlays.erase(it);
            }
            // Resolve only after process shutdown; the primary PTY is never replaced.
            if (j->process) { j->process->terminal.stop(); j->process.reset(); }
            events.publish("tree.changed", j->session, {{"reason", "overlay.closed"}});
        }
        j->promise.set_value(job_response(j)); completed.push_back(j->id); changed();
        while (completed.size() > 64) { jobs.erase(completed.front()); completed.pop_front(); }
    }
    void cancel(const std::string& id, const std::string& reason) {
        std::lock_guard lock(mutex); auto found = jobs.find(id);
        if (found != jobs.end()) finish(found->second, {{"result", "cancelled"}, {"reason", reason}});
    }
    bool has_gui(const std::string& window_id) {
        for (const auto& [id, c] : clients) if (c.window == window_id && Clock::now() - c.seen < std::chrono::seconds(10)) return true;
        return false;
    }
    void check_job_capacity() {
        auto count = std::count_if(jobs.begin(), jobs.end(), [](const auto& pair) { return !pair.second->done; });
        if (count >= 4) throw std::runtime_error("interactive job limit reached (4)");
    }
    void save_layout() {
        if (options.layout_file.empty() || !layout_dirty) return;
        Json saved = {{"version", 1}, {"windows", Json::array()}};
        for (auto& w : windows) {
            Json win = {{"name", w.name}, {"workspaces", Json::array()}};
            for (auto& ws : w.workspaces) {
                Json space = {{"name", ws.name}, {"sessions", Json::array()}};
                for (auto& s : ws.sessions) space["sessions"].push_back({{"id", s->id}, {"parent", s->parent},
                    {"name", s->name}, {"cwd", s->cwd}, {"command", s->primary->command}, {"split", bool(s->split)},
                    {"splitVisible", s->split_visible}, {"splitCommand", s->split ? s->split->command : ""},
                    {"axis", s->axis}, {"ratio", s->ratio}, {"scratch", bool(s->scratch)},
                    {"scratchCommand", s->scratch ? s->scratch->command : ""}});
                win["workspaces"].push_back(std::move(space));
            }
            saved["windows"].push_back(std::move(win));
        }
        write_private_file(options.layout_file, saved.dump(2) + "\n"); layout_dirty = false;
    }
    void start() {
        std::lock_guard lock(mutex);
        events.publish("app.launched", "");
        if (!options.layout_file.empty() && std::filesystem::exists(fs_path(options.layout_file))) {
            std::ifstream file(fs_path(options.layout_file)); Json saved; file >> saved;
            if (saved.value("version", 0) != 1 || !saved.at("windows").is_array()) throw std::runtime_error("unsupported layout file");
            for (auto& saved_w : saved.at("windows")) {
                if (windows.size() >= 8) throw std::runtime_error("too many saved windows");
                windows.emplace_back(); auto& w = windows.back(); w.name = saved_w.value("name", "shellstead");
                for (auto& saved_ws : saved_w.at("workspaces")) {
                    w.workspaces.push_back({uuid(), saved_ws.at("name"), {}}); auto& ws = w.workspaces.back();
                    std::map<std::string, std::string> ids;
                    for (auto& saved_s : saved_ws.at("sessions")) {
                        auto args = saved_s; if (options.restore_mode != "commands") args.erase("command");
                        auto s = add_session(w, ws, args); ids[saved_s.at("id")] = s->id;
                        // Mode 1 skips execution, but must keep the recorded command
                        // available for a later explicit Mode 2 restart.
                        s->primary->command = saved_s.value("command", "");
                        if (saved_s.value("split", false)) {
                            s->split = spawn(s->id, "right", s->cwd, options.restore_mode == "commands" ? saved_s.value("splitCommand", "") : "");
                            s->split_visible = saved_s.value("splitVisible", true); s->axis = saved_s.value("axis", "vertical");
                            s->split->command = saved_s.value("splitCommand", "");
                            s->ratio = std::clamp(saved_s.value("ratio", .5), .05, .95);
                        }
                        if (saved_s.value("scratch", false)) {
                            s->scratch = spawn(s->id, "scratch", s->cwd, options.restore_mode == "commands" ? saved_s.value("scratchCommand", "") : "");
                            s->scratch->command = saved_s.value("scratchCommand", "");
                        }
                    }
                    for (std::size_t i = 0; i < ws.sessions.size(); ++i) {
                        auto parent = saved_ws["sessions"][i].value("parent", std::string{});
                        if (!parent.empty() && ids.contains(parent)) ws.sessions[i]->parent = ids.at(parent);
                    }
                }
                if (w.workspaces.empty()) w.workspaces.push_back({uuid(), "default", {}});
            }
        }
        if (windows.empty()) {
            windows.emplace_back(); auto& w = windows.back(); w.workspaces.push_back({uuid(), "default", {}});
            add_session(w, w.workspaces.front(), {{"name", "shell"}});
        }
        selected_window = windows.front().id; changed(); save_layout();
    }

    ControlReply dispatch(const Json& request) {
        std::lock_guard lock(mutex);
        auto cmd = request.at("cmd").get<std::string>();
        if (cmd.starts_with("agterm-x.")) cmd.replace(0, 9, "shellstead.");
        auto args = request.value("args", Json::object());
        if (!args.is_object()) return failure("args must be an object");
        const auto target = request.value("target", std::string("active"));
        if (cmd == "shellstead.shutdown") { stopping = true; return success(); }
        if (cmd == "events.read") {
            std::optional<std::pair<std::string, std::uint64_t>> cursor;
            if (args.contains("run") != args.contains("after")) return failure("run and after must be supplied together");
            if (args.contains("run")) cursor = {args.at("run").get<std::string>(), parse_sequence(args.at("after").get<std::string>())};
            std::set<std::string> kinds;
            static const std::set<std::string> allowed = {"status", "notify", "session.created", "session.closed", "session.selected",
                "tree.changed", "pane.split", "pane.scratch", "pane.focused", "remote.opened", "remote.closed", "app.launched", "message"};
            for (auto& field : args.value("kinds", std::vector<std::string>{})) {
                std::size_t begin = 0;
                do {
                    auto end = field.find(',', begin); if (end == std::string::npos) end = field.size();
                    auto kind = field.substr(begin, end - begin);
                    auto first = kind.find_first_not_of(" \t\r\n"), last = kind.find_last_not_of(" \t\r\n");
                    kind = first == std::string::npos ? "" : kind.substr(first, last - first + 1);
                    if (!allowed.contains(kind)) return failure("invalid event kind: " + kind);
                    kinds.insert(kind); begin = end + 1;
                } while (begin <= field.size());
            }
            return events.read(cursor, kinds, args.value("limit", 100));
        }
        if (cmd == "shellstead.wait") {
            auto j = jobs.at(target);
            if (j->done) return job_response(j);
            if (j->waiting) return failure("job already has a blocking waiter");
            j->waiting = true;
            return ControlReply(j->future, [this, id = j->id] { cancel(id, "client-disconnected"); });
        }
        if (cmd == "pick.result" || cmd == "ask.result" || cmd == "shellstead.overlay.result") return job_response(jobs.at(target));
        if (cmd == "pick.cancel" || cmd == "ask.cancel" || cmd == "shellstead.cancel") {
            auto j = jobs.at(target); finish(j, {{"result", "cancelled"}}); return success({{"id", j->id}});
        }
        // Explicit session IDs are globally unique, including hooks from another window.
        if (cmd.starts_with("session.") && target != "active" && !args.contains("window")) {
            auto prefix = target.substr(0, target.find(':')); std::string found;
            for (auto& win : windows) for (auto& ws : win.workspaces) for (auto& candidate : ws.sessions)
                if (!prefix.empty() && candidate->id.starts_with(prefix)) {
                    if (!found.empty()) return failure("ambiguous session"); found = win.id;
                }
            if (!found.empty()) args["window"] = found;
        }
        auto& w = window(args);
        if (cmd == "shellstead.attach") {
            const auto id = uuid(); clients[id] = {w.id};
            return success({{"client", id}, {"window", w.id}, {"protocol", 1}});
        }
        if (cmd == "shellstead.detach") { clients.erase(target); return success(); }
        if (cmd == "shellstead.snapshot") {
            auto client = args.at("client").get<std::string>(); auto found = clients.find(client);
            if (found == clients.end() || found->second.window != w.id) return failure("viewer lease expired; attach again");
            found->second.seen = Clock::now();
            Json payload = {{"revision", revision}, {"window", w.id}, {"tree", tree(w)}, {"selected", w.selected},
                {"quickVisible", quick_visible && quick_window == w.id}, {"quickPane", quick ? quick->id : ""}, {"frames", Json::array()}, {"dialogs", Json::array()},
                {"windows", Json::array()}};
            for (auto& win : windows) payload["windows"].push_back({{"id", win.id}, {"name", win.name}});
            auto frames = args.value("frames", Json::array());
            if (!frames.is_array() || frames.size() > 32) return failure("at most 32 surface frames per snapshot");
            for (auto& frame : frames) {
                try { auto p = pane_id(frame.at("id")); auto data = p->terminal.frame(frame.value("since", std::uint64_t{0}));
                    data["id"] = p->id; payload["frames"].push_back(std::move(data)); } catch (const std::exception&) {}
            }
            for (auto& [id, j] : jobs) if (!j->done && j->kind != "overlay" && j->window == w.id)
                payload["dialogs"].push_back({{"id", j->id}, {"kind", j->kind}, {"args", j->args}});
            return success(std::move(payload));
        }
        if (cmd == "shellstead.answer") {
            auto j = jobs.at(target);
            auto viewer = clients.find(args.at("client").get<std::string>());
            if (viewer == clients.end() || viewer->second.window != j->window) return failure("viewer not attached to dialog window");
            if (j->done) return failure("dialog already resolved");
            if (args.value("cancel", false)) { finish(j, {{"result", j->kind == "ask" ? "escaped" : "cancelled"}}); return success(); }
            const auto chosen = args.value("id", std::string{});
            const auto& choices = j->args.at(j->kind == "pick" ? "items" : "buttons");
            int index = 0; bool found = false; Json result;
            for (auto& item : choices) { if (item.at("id") == chosen) {
                result = {{"result", j->kind == "pick" ? "picked" : "answered"}, {"id", chosen}, {"label", item.at("label")}, {"index", index}};
                found = true; break; } ++index; }
            if (!found && j->kind == "pick" && j->args.value("allowCustom", false)) result = {{"result", "custom"}, {"query", args.value("text", "")}};
            else if (!found) return failure("unknown choice");
            if (j->kind == "ask" && j->args.contains("input")) result["text"] = args.value("text", "");
            if (j->kind == "ask" && chosen == j->args.value("cancelButton", "cancel")) result = {{"result", "escaped"}};
            finish(j, std::move(result)); return success();
        }
        if (cmd == "tree") return success({{"tree", tree(w)}});
        if (cmd == "window.new") {
            if (windows.size() >= 8) return failure("window limit reached");
            windows.emplace_back(); auto& win = windows.back(); win.name = args.value("name", "shellstead");
            win.workspaces.push_back({uuid(), "default", {}}); add_session(win, win.workspaces.front(), Json::object());
            return success({{"id", win.id}});
        }
        if (cmd == "workspace.new") {
            if (w.workspaces.size() >= 32) return failure("workspace limit reached");
            w.workspaces.push_back({uuid(), plain_name(args, "name", "workspace"), {}}); changed();
            return success({{"id", w.workspaces.back().id}});
        }
        if (cmd == "session.new" || cmd == "session.companion.new") {
            std::string parent;
            auto ws_target = args.value("workspace", std::string("active"));
            if (cmd == "session.companion.new") {
                auto s = session(w, target); parent = s->parent.empty() ? s->id : s->parent;
                for (auto& ws : w.workspaces) for (auto& candidate : ws.sessions) if (candidate->id == parent) ws_target = ws.id;
                if (!args.contains("cwd")) args["cwd"] = s->cwd;
            }
            auto s = add_session(w, workspace(w, ws_target), args, parent); return success({{"id", s->id}});
        }
        if (cmd == "pick.open" || cmd == "ask.open") {
            if (!has_gui(w.id)) return failure("no GUI is attached to this window");
            check_job_capacity();
            const bool pick = cmd == "pick.open";
            if (!pick) {
                plain_name(args, "title", "Question");
                if (args.contains("choices")) return failure("ask choice lists are not implemented; use pick");
                if (!args.contains("buttons")) args["buttons"] = Json::array({{{"id", "ok"}, {"label", "OK"}}, {{"id", "cancel"}, {"label", "Cancel"}}});
                auto input = args.value("input", std::string{});
                if (!input.empty() && input != "line" && input != "multiline") return failure("input must be line or multiline");
            }
            auto& choices = args.at(pick ? "items" : "buttons");
            if (!choices.is_array() || choices.empty() || choices.size() > (pick ? 1000 : 6)) return failure("invalid choice count");
            std::set<std::string> ids;
            for (auto& item : choices) {
                auto id = item.at("id").get<std::string>(); plain_name(item, "label", "");
                if (id.empty() || !ids.insert(id).second) return failure("choice IDs must be nonempty and unique");
            }
            auto j = std::make_shared<Job>(); j->kind = pick ? "pick" : "ask"; j->window = w.id; j->args = args;
            jobs[j->id] = j; changed(); return success({{"id", j->id}});
        }
        if (cmd == "quick") {
            quick_visible = toggle(args, quick_visible);
            if (quick_visible && !quick) quick = spawn(uuid(), "quick", options.cwd);
            if (quick_visible) quick_window = w.id;
            changed(); return success();
        }
        if (cmd == "quick.type" || cmd == "quick.text") {
            if (!quick) return failure("quick terminal has not been opened");
            if (cmd == "quick.text") return success({{"text", quick->terminal.dump_text(args.value("all", false))}});
            auto text = args.at("text").get<std::string>(); std::replace(text.begin(), text.end(), '\n', '\r');
            return quick->terminal.write_input(text) ? success() : failure("quick terminal unavailable");
        }
        if (cmd == "shellstead.input" || cmd == "shellstead.resize" || cmd == "shellstead.scroll" || cmd == "shellstead.key" || cmd == "shellstead.paste") {
            auto p = pane_id(target);
            if (cmd == "shellstead.resize") {
                const int cols = args.at("cols"), rows = args.at("rows");
                if (cols < 1 || rows < 1 || cols > 512 || rows > 256) return failure("render size must be at most 512x256");
                p->terminal.resize(cols, rows); return success();
            }
            if (cmd == "shellstead.scroll") { p->terminal.scroll(args.value("rows", 0)); return success(); }
            if (cmd == "shellstead.key") return !p->exited && p->terminal.key_input(args) ? success() : failure("pane unavailable");
            if (cmd == "shellstead.paste") return !p->exited && p->terminal.paste_input(args.at("text")) ? success() : failure("pane unavailable");
            return !p->exited && p->terminal.write_input(args.at("text").get<std::string>()) ? success() : failure("pane unavailable");
        }
        auto s = session(w, target);
        if (cmd == "session.select") { w.selected = s->id; selected_window = w.id; changed(); return success({{"id", s->id}}); }
        if (cmd == "session.rename") { s->name = plain_name(args, "name", "shell"); changed(); return success({{"id", s->id}}); }
        if (cmd == "session.close") {
            std::set<std::string> removed{s->id};
            for (auto& ws : w.workspaces) for (auto& child : ws.sessions) if (child->parent == s->id) removed.insert(child->id);
            std::vector<std::shared_ptr<Job>> cancel_jobs;
            for (auto& [id, j] : jobs) if (!j->done && removed.contains(j->session)) cancel_jobs.push_back(j);
            for (auto& j : cancel_jobs) finish(j, {{"result", "cancelled"}, {"reason", "session-closed"}});
            for (auto& ws : w.workspaces) {
                std::erase_if(ws.sessions, [&](const auto& item) { return item->id == s->id || item->parent == s->id; });
            }
            if (removed.contains(w.selected)) {
                w.selected.clear();
                for (auto& ws : w.workspaces) if (!ws.sessions.empty()) { w.selected = ws.sessions.front()->id; break; }
            }
            events.publish("session.closed", s->id, {{"name", s->name}}); changed(); return success({{"id", s->id}});
        }
        if (cmd == "session.status") {
            auto state = args.at("status").get<std::string>();
            if (state != "idle" && state != "active" && state != "blocked" && state != "completed") return failure("invalid status");
            auto color = args.value("color", std::string{});
            if (!color.empty() && !std::regex_match(color, std::regex("#[0-9a-fA-F]{6}"))) return failure("invalid status color");
            s->status = state; s->color = color; events.publish("status", s->id, {{"name", s->name}, {"status", state}});
            changed(); return success({{"id", s->id}});
        }
        if (cmd == "session.split") {
            auto axis = args.value("axis", s->axis);
            if (axis != "vertical" && axis != "horizontal") return failure("axis must be vertical or horizontal");
            const bool visible = toggle(args, s->split_visible);
            if (visible && !s->split) s->split = spawn(s->id, "right", s->cwd);
            s->split_visible = visible; s->axis = axis; s->split_focused = visible;
            events.publish("pane.split", s->id, {{"shown", visible}}); changed(); return success({{"id", s->id}});
        }
        if (cmd == "session.split.close") {
            if (s->overlays.contains("right")) finish(jobs.at(s->overlays.at("right")), {{"result", "cancelled"}, {"reason", "pane-closed"}});
            s->split.reset(); s->split_visible = s->split_focused = false; changed(); return success({{"id", s->id}});
        }
        if (cmd == "session.scratch") {
            bool visible = toggle(args, s->scratch_visible);
            if (visible && (!s->scratch || args.contains("command"))) s->scratch = spawn(s->id, "scratch", s->cwd, args.value("command", std::string{}));
            s->scratch_visible = visible; events.publish("pane.scratch", s->id, {{"shown", visible}}); changed(); return success({{"id", s->id}});
        }
        if (cmd == "session.focus") {
            auto name = args.value("pane", std::string("other"));
            if (name == "other") s->split_focused = !s->split_focused && s->split_visible;
            else s->split_focused = pane(s, args) == s->split;
            changed(); return success({{"id", s->id}});
        }
        if (cmd == "session.resize") { s->ratio = std::clamp(args.at("splitRatio").get<double>(), .05, .95); changed(); return success({{"id", s->id}, {"splitRatio", s->ratio}}); }
        if (cmd == "session.overlay.open") {
            check_job_capacity(); const auto command = args.at("command").get<std::string>();
            if (command.empty()) return failure("overlay command must not be empty");
            const auto key = args.value("pane", std::string{});
            if (!key.empty() && key != "left" && key != "right") return failure("overlay pane must be left or right");
            if (key == "right" && !s->split) return failure("split pane does not exist");
            if (s->overlays.contains(key)) return failure("overlay already open");
            auto j = std::make_shared<Job>(); j->kind = "overlay"; j->session = s->id; j->window = w.id; j->pane = key;
            j->percent = args.value("sizePercent", 100);
            if (j->percent < 1 || j->percent > 100 || (!key.empty() && args.contains("sizePercent"))) return failure("invalid overlay size");
            j->process = spawn(s->id, "overlay", args.value("cwd", s->cwd), command);
            jobs[j->id] = j; s->overlays[key] = j->id; changed();
            return success({{"id", s->id}, {"jobID", j->id}, {"paneID", j->process->id}});
        }
        if (cmd == "session.overlay.close") {
            auto key = args.value("pane", std::string{}); auto it = s->overlays.find(key);
            if (it != s->overlays.end()) finish(jobs.at(it->second), {{"result", "cancelled"}});
            return success({{"id", s->id}});
        }
        if (cmd == "session.type" || cmd == "session.text") {
            auto p = pane(s, args, target);
            if (cmd == "session.text") {
                auto text = p->terminal.dump_text(args.value("all", false) || args.contains("lines"));
                if (args.contains("lines")) {
                    int count = args.at("lines"); if (count < 1) return failure("lines must be positive");
                    auto end = text.size(); if (end && text.back() == '\n') --end;
                    auto start = end;
                    for (int i = 0; i < count && start > 0; ++i) { auto pos = text.rfind('\n', start - 1); if (pos == std::string::npos) { start = 0; break; } start = pos; }
                    if (start) text.erase(0, start + 1);
                }
                return success({{"id", s->id}, {"pane", p->role}, {"text", text}});
            }
            if (args.value("select", false)) { w.selected = s->id; selected_window = w.id; changed(); }
            auto text = args.at("text").get<std::string>(); std::replace(text.begin(), text.end(), '\n', '\r');
            if (p->exited || !p->terminal.write_input(text)) return failure("pane unavailable");
            return success({{"id", s->id}, {"pane", p->role}});
        }
        return failure("unsupported command: " + cmd);
    }
    void tick() {
        std::lock_guard lock(mutex);
        std::erase_if(clients, [](const auto& entry) { return Clock::now() - entry.second.seen > std::chrono::seconds(10); });
        std::vector<std::shared_ptr<Job>> ended;
        for (auto& [id, j] : jobs) if (!j->done && ((j->process && j->process->exited) || (j->kind != "overlay" && !has_gui(j->window)))) ended.push_back(j);
        for (auto& j : ended) {
            if (j->process) finish(j, {{"result", "exited"}, {"exitCode", j->process->code.load()}});
            else finish(j, {{"result", "cancelled"}, {"reason", "presentation-lost"}});
        }
        for (auto& w : windows) for (auto& ws : w.workspaces) for (auto& s : ws.sessions) {
            for (auto p : {s->primary, s->split, s->scratch}) if (p && p->exited && !p->reported) {
                p->reported = true; changed();
                if (p == s->primary) events.publish("session.closed", s->id, {{"name", s->name}});
            }
        }
        save_layout();
    }
};
MuxState::MuxState(MuxOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
MuxState::~MuxState() = default;
void MuxState::start() { impl_->start(); }
ControlReply MuxState::dispatch(const Json& request) { return impl_->dispatch(request); }
void MuxState::tick() { impl_->tick(); }
bool MuxState::should_stop() const { std::lock_guard lock(impl_->mutex); return impl_->stopping; }
}
