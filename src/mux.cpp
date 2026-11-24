#include "shellstead/mux.hpp"
#include "shellstead/layout.hpp"
#include "shellstead/layout_store.hpp"
#include "shellstead/overlay_file_reader.hpp"
#include "shellstead/overlay_text.hpp"
#include "shellstead/pane_operations.hpp"
#include "shellstead/creation_queue.hpp"
#include "shellstead/retirement.hpp"
#include "shellstead/protocol_schema.hpp"
#include "shellstead/pty_session.hpp"
#include <algorithm>
#include <charconv>
#include <limits>
#include <optional>
#include <regex>
#include <sstream>
#include <utility>
#include <cctype>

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
std::uint64_t parse_sequence(std::string_view s) {
    std::uint64_t result = 0;
    if (!parse_uint(s, result)) throw std::runtime_error("invalid sequence");
    return result;
}
std::string plain_name(const Json& args, const char* key, const std::string& fallback) {
    auto value = args.value(key, fallback);
    if (value.empty() || value.size() > 256 || contains_nul(value) || value.find_first_of("\r\n\t") != std::string::npos)
        throw std::runtime_error(std::string(key) + " must be nonempty, single-line text (max 256 bytes)");
    return value;
}
std::string persisted_text(std::string value, std::string_view field) {
    if (contains_nul(value)) throw std::runtime_error(std::string(field) + " must not contain NUL bytes");
    if (value.size() > max_persisted_string_length) throw std::runtime_error(std::string(field) + " exceeds maximum length");
    return value;
}
}
struct Preprocessed {
    Json config;
    std::string verified_image_path;
    bool complete = false;
};
struct MuxState::Impl {
    struct Pane {
        struct ExitState { std::atomic<bool> exited{false}; std::atomic<int> code{0}; };
        std::string id = uuid(), role, cwd, command, status = "idle", color;
        PtySession terminal;
        std::shared_ptr<ExitState> exit_state = std::make_shared<ExitState>();
        std::atomic<bool>& exited = exit_state->exited;
        std::atomic<int>& code = exit_state->code;
        bool reported = false;
        std::shared_ptr<std::promise<void>> retirement = std::make_shared<std::promise<void>>();
        std::shared_future<void> retired = retirement->get_future().share();
    };
    struct Session {
        std::string id = uuid(), name, cwd, status = "idle", color, parent;
        std::shared_ptr<Pane> primary, split, scratch;
        bool split_visible = false, scratch_visible = false, split_focused = false;
        std::string axis = "vertical";
        double ratio = .5;
        bool flagged = false;
        std::string tint, context, info, hud;
        bool hud_open = false;
        std::map<std::string, std::string> overlays; // pane key -> job id
    };
    struct Workspace {
        std::string id = uuid(), name;
        std::vector<std::shared_ptr<Session>> sessions;
        bool flagged = false, collapsed = false;
        std::string tint, context, info, filter;
    };
    struct Window {
        std::string id = uuid(), name = "shellstead", selected, active_workspace;
        Json ui = {{"fontSize", 14}, {"theme", "dark"}, {"dashboard", false}};
        Json geometry = Json::object();
        std::uint64_t activation = 0;
        std::uint64_t creation_generation = 0;
        std::uint64_t ui_generation = 0;
        std::vector<Workspace> workspaces;
    };
    struct Creation {
        std::string id = uuid(), window, workspace, parent, recent_id;
        std::string target_session, role;
        std::uint64_t generation = 0;
        std::size_t sessions = 0;
        bool new_window = false, light = false;
        bool committed = false; // model mutex
        std::vector<std::string> session_ids;
        std::atomic<bool> cancelled{false};
        std::shared_ptr<void> permit;
        std::shared_ptr<std::promise<void>> completion = std::make_shared<std::promise<void>>();
        std::shared_future<void> retired = completion->get_future().share();
    };
    struct PendingRequest {
        Json request;
        std::shared_ptr<Creation> creation;
        std::atomic<bool> cancelled{false};
        std::optional<ControlReply> reply;
        std::promise<Json> completion;
    };
    struct Job {
        std::string id = uuid(), kind, session, window, pane;
        Json args, result = {{"result", "pending"}};
        bool done = false, waiting = false, finishing = false, opening_process = false;
        Json pending_result;
        std::shared_future<void> retired;
        int percent = 100;
        std::string format = "command", content, file;
        Clock::time_point refreshed = Clock::now();
        std::uint64_t read_generation = 0;
        OverlayFileReader::Ticket read_ticket;
        std::shared_ptr<std::promise<Json>> opening_file;
        std::shared_ptr<Pane> process;
        std::promise<Json> promise;
        std::shared_future<Json> future = promise.get_future().share();
    };
    struct Waiter {
        std::string id = uuid(), session, pane_id, status;
        Clock::time_point deadline = Clock::time_point::max();
        std::promise<Json> promise;
        std::shared_future<Json> future = promise.get_future().share();
    };
    std::map<std::string, std::shared_ptr<Waiter>> waiters;
    std::map<std::string, std::deque<Json>> inboxes;
    std::deque<Json> notifications;
    std::deque<Json> recent;
    bool tree_dirty = false;
    struct Client {
        std::string window, platform;
        bool webengine = false;
        Clock::time_point seen = Clock::now();
        std::uint64_t metadata_revision = 0; // last full snapshot offered to this lease
    };
    MuxOptions options;
    LayoutStore layout_store;
    RetirementQueue retirement;
    OverlayFileReader file_reader;
    PaneOperations pane_operations;
    CreationQueue creation_queue;
    CreationQueue file_operations{8, 2};
    std::map<std::string, std::shared_ptr<Creation>> creations;
    std::vector<std::shared_ptr<PendingRequest>> pending_requests;
    std::vector<std::shared_future<void>>* dispatch_retirements = nullptr;
    Json last_layout;
    bool initialized = false;
    mutable std::mutex mutex;
    EventRingBuffer events;
    std::vector<Window> windows;
    std::map<std::string, std::shared_ptr<Job>> jobs;
    std::deque<std::string> completed;
    std::map<std::string, Client> clients;
    std::shared_ptr<Pane> quick;
    std::string quick_window;
    bool quick_visible = false, stopping = false, layout_dirty = false;
    std::uint64_t revision = 1, dispatch_count = 0, tick_count = 0, creation_commit_count = 0;
    double lock_wait_total_ms = 0, lock_wait_max_ms = 0, dispatch_hold_max_ms = 0, tick_hold_max_ms = 0, creation_commit_hold_max_ms = 0;
    std::string selected_window;
    struct CreationCommitSample {
        Impl* state = nullptr;
        Clock::time_point began = Clock::now();
        explicit CreationCommitSample(Impl& value) : state(&value) { ++state->creation_commit_count; }
        ~CreationCommitSample() { state->creation_commit_hold_max_ms = std::max(state->creation_commit_hold_max_ms,
            std::chrono::duration<double, std::milli>(Clock::now() - began).count()); }
        CreationCommitSample(const CreationCommitSample&) = delete;
        CreationCommitSample& operator=(const CreationCommitSample&) = delete;
        CreationCommitSample(CreationCommitSample&&) = delete;
        CreationCommitSample& operator=(CreationCommitSample&&) = delete;
    };
    explicit Impl(MuxOptions value) : options(std::move(value)), layout_store(options.layout_file),
        file_reader(options.before_overlay_read) {}
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;
    ~Impl() {
        { std::scoped_lock lock(mutex); stopping = true;
          for (const auto& [id, creation] : creations) creation->cancelled = true; }
        creation_queue.shutdown(); // settle hidden candidates before releasing model owners
        file_operations.shutdown();
        auto cancellations = cancel_pending_requests();
        for (auto& cancel : cancellations) cancel();
        pane_operations.shutdown(); // release every operation lease before retiring owners
        for (auto& [id, waiter] : waiters) waiter->promise.set_value(failure("daemon stopped"));
        waiters.clear();
        std::vector<std::shared_ptr<Job>> pending;
        for (auto& [id, job] : jobs) if (!job->done) pending.push_back(job);
        for (auto& job : pending) finish(job, {{"result", "cancelled"}, {"reason", "daemon-stopped"}});
        file_reader.shutdown();
        // All PTYs belong to this process; destroying the GUI cannot reach these owners.
        windows.clear(); quick.reset();
        retirement.shutdown();
        for (auto& job : pending) if (job->finishing) complete_job(job);
        jobs.clear();
    }
    void changed() { ++revision; tree_dirty = true; }
    void persisted_changed() { ++revision; layout_dirty = true; tree_dirty = true; }
    void detaching(const std::shared_ptr<Pane>& p) const {
        if (p && dispatch_retirements) dispatch_retirements->push_back(p->retired);
    }
    template<class Predicate> void cancel_creations(Predicate matches) {
        for (const auto& [id, creation] : creations) if (matches(*creation)) {
            creation->cancelled = true;
            if (dispatch_retirements) dispatch_retirements->push_back(creation->retired);
        }
    }
    // Called with the model lock, or after all dispatch/creation workers joined.
    std::vector<std::function<void()>> cancel_pending_requests() {
        std::vector<std::function<void()>> cancellations;
        for (auto& pending : pending_requests) {
            if (pending->reply && pending->reply->cancel) cancellations.push_back(std::move(pending->reply->cancel));
            pending->completion.set_value(failure("daemon stopped"));
        }
        pending_requests.clear(); return cancellations;
    }
    void advance_pending_requests(std::vector<std::function<void()>>& cancellations) {
        for (auto it = pending_requests.begin(); it != pending_requests.end();) {
            auto pending = *it;
            bool done = false;
            if (pending->cancelled) {
                if (pending->reply && pending->reply->cancel) cancellations.push_back(std::move(pending->reply->cancel));
                pending->completion.set_value(failure("request cancelled")); done = true;
            } else {
                if (!pending->reply && (pending->creation->committed ||
                        pending->creation->retired.wait_for(std::chrono::seconds(0)) == std::future_status::ready))
                    pending->reply = pending->creation->committed ? dispatch_fenced(pending->request) : ControlReply(failure("session creation failed or cancelled"));
                if (pending->reply) {
                    auto& reply = *pending->reply;
                    if (!reply.completion.valid()) { pending->completion.set_value(std::move(reply.response)); done = true; }
                    else if (reply.completion.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                        pending->completion.set_value(reply.completion.get()); done = true;
                    }
                }
            }
            if (done) it = pending_requests.erase(it); else ++it;
        }
    }
    ControlReply operate(std::vector<std::shared_ptr<Pane>> owners, const std::string& name,
                         std::function<Json()> work, bool read_only = true) {
        if (stopping) throw std::runtime_error("pane operations are stopping");
        std::vector<std::string> keys;
        for (const auto& p : owners) keys.push_back(p->id);
        return pane_operations.submit(std::move(keys), [owners = std::move(owners), name,
            hook = options.before_pane_operation, work = std::move(work)] {
            if (hook) for (const auto& p : owners) hook(p->id, name);
            return work();
        }, read_only);
    }
    void select(Window& w, const std::shared_ptr<Session>& s, bool focus_window = true) {
        const bool different = w.selected != s->id || (focus_window && selected_window != w.id);
        w.selected = s->id; if (focus_window) { selected_window = w.id; ++w.activation; }
        for (const auto& ws : w.workspaces) for (const auto& candidate : ws.sessions)
            if (candidate == s) w.active_workspace = ws.id;
        if (different) {
            events.publish("session.selected", s->id, {{"window", w.id}});
            persisted_changed();
        } else {
            changed();
        }
    }
    void close_session(Window& w, const std::shared_ptr<Session>& s) {
        auto capture = [](const std::shared_ptr<Session>& item) -> Json {
            return {{"id", uuid()}, {"name", item->name}, {"cwd", item->cwd}, {"command", item->primary->command},
                {"split", bool(item->split)}, {"axis", item->axis}, {"ratio", item->ratio}, {"scratch", bool(item->scratch)},
                {"splitCommand", item->split ? item->split->command : ""}, {"scratchCommand", item->scratch ? item->scratch->command : ""},
                {"flagged", item->flagged}, {"tint", item->tint}, {"context", item->context}, {"info", item->info}};
        };
        Json saved = capture(s); saved["companions"] = Json::array();
        for (const auto& ws : w.workspaces) for (const auto& child : ws.sessions)
            if (child->parent == s->id) saved["companions"].push_back(capture(child));
        recent.push_front(saved); while (recent.size() > 64) recent.pop_back();
        const auto parent_id = s->parent;
        std::string owner_ws_id;
        std::size_t owner_index = 0;
        for (const auto& ws : w.workspaces) {
            for (std::size_t i = 0; i < ws.sessions.size(); ++i) {
                if (ws.sessions[i]->id == s->id) { owner_ws_id = ws.id; owner_index = i; break; }
            }
            if (!owner_ws_id.empty()) break;
        }
        std::set<std::string> removed{s->id};
        for (const auto& ws : w.workspaces) for (const auto& child : ws.sessions)
            if (child->parent == s->id) removed.insert(child->id);
        cancel_creations([&](const auto& creation) {
            return removed.contains(creation.parent) || removed.contains(creation.target_session);
        });
        std::vector<std::shared_ptr<Job>> cancel_jobs;
        for (auto& [id, j] : jobs) if (!j->done && removed.contains(j->session)) cancel_jobs.push_back(j);
        for (auto& j : cancel_jobs) finish(j, {{"result", "cancelled"}, {"reason", "session-closed"}});
        for (auto& ws : w.workspaces) {
            for (const auto& item : ws.sessions) if (removed.contains(item->id)) {
                for (const auto& pane : {item->primary, item->split, item->scratch}) if (pane) { detaching(pane); inboxes.erase(pane->id); }
                events.publish("session.closed", item->id, {{"name", item->name}});
            }
            std::erase_if(ws.sessions, [&](const auto& item) { return removed.contains(item->id); });
        }
        if (removed.contains(w.selected)) {
            w.selected.clear();
            std::shared_ptr<Session> fallback;
            for (auto& ws : w.workspaces) {
                if (ws.id != owner_ws_id || ws.sessions.empty()) continue;
                if (!parent_id.empty()) {
                    std::size_t best_distance = std::numeric_limits<std::size_t>::max();
                    for (std::size_t i = 0; i < ws.sessions.size(); ++i) {
                        if (ws.sessions[i]->parent != parent_id) continue;
                        const std::size_t dist = i >= owner_index ? (i - owner_index) : (owner_index - i);
                        if (dist < best_distance) { best_distance = dist; fallback = ws.sessions[i]; }
                    }
                    if (!fallback) {
                        for (const auto& item : ws.sessions) if (item->id == parent_id) { fallback = item; break; }
                    }
                }
                if (!fallback) fallback = ws.sessions[std::min(owner_index, ws.sessions.size() - 1)];
                break;
            }
            if (!fallback) {
                for (auto& ws : w.workspaces) if (!ws.sessions.empty()) { fallback = ws.sessions.front(); break; }
            }
            if (fallback) select(w, fallback, false);
        }
        persisted_changed();
        check_waiters();
    }
    void cancel_waiter(const std::string& id) {
        std::scoped_lock lock(mutex);
        auto it = waiters.find(id);
        if (it != waiters.end()) { it->second->promise.set_value(failure("wait cancelled")); waiters.erase(it); }
    }
    void check_waiters() {
        for (auto it = waiters.begin(); it != waiters.end();) {
            auto waiter = it->second; std::shared_ptr<Session> found;
            for (const auto& w : windows) for (const auto& ws : w.workspaces) for (const auto& s : ws.sessions)
                if (s->id == waiter->session) found = s;
            std::shared_ptr<Pane> found_pane;
            if (found && !waiter->pane_id.empty()) {
                for (const auto& candidate : {found->primary, found->split, found->scratch})
                    if (candidate && candidate->id == waiter->pane_id) found_pane = candidate;
                if (!found_pane) {
                    for (const auto& [key, jid] : found->overlays) {
                        if (auto ji = jobs.find(jid); ji != jobs.end() && ji->second->process && ji->second->process->id == waiter->pane_id)
                            found_pane = ji->second->process;
                    }
                }
            }
            const bool closed = !found || (!waiter->pane_id.empty() && !found_pane);
            const std::string current = !waiter->pane_id.empty() ? (found_pane ? found_pane->status : std::string{})
                                                                 : (found ? found->status : std::string{});
            if (closed || current == waiter->status || Clock::now() >= waiter->deadline) {
                waiter->promise.set_value(closed ? failure(!found ? "session closed" : "pane closed") : current == waiter->status
                    ? success({{"id", found->id}, {"status", current}}) : failure("session wait timed out"));
                it = waiters.erase(it);
            } else ++it;
        }
    }
    Window& window(const Json& args) {
        auto target = args.value("window", std::string("active"));
        if (target == "active") target = selected_window;
        Window* found = nullptr;
        for (auto& w : windows) if (!target.empty() && (w.id.starts_with(target) || w.name == target)) {
            if (found) throw std::runtime_error("ambiguous window");
            found = &w;
        }
        if (!found) throw std::runtime_error("window not found");
        return *found;
    }
    std::shared_ptr<Session> session(Window& w, std::string target) {
        if (target == "active") target = w.selected;
        if (auto colon = target.find(':'); colon != std::string::npos) target.resize(colon);
        std::shared_ptr<Session> found;
        for (auto& ws : w.workspaces) for (auto& s : ws.sessions)
            if (!target.empty() && s->id.starts_with(target)) { if (found) throw std::runtime_error("ambiguous session"); found = s; }
        if (!found) throw std::runtime_error("session not found");
        return found;
    }
    Workspace& workspace(Window& w, const std::string& target) {
        if (target == "active" || target.empty()) {
            for (auto& ws : w.workspaces) if (ws.id == w.active_workspace) return ws;
            for (auto& ws : w.workspaces) for (auto& s : ws.sessions) if (s->id == w.selected) return ws;
            return w.workspaces.front();
        }
        Workspace* found = nullptr;
        for (auto& ws : w.workspaces) if (ws.id.starts_with(target) || ws.name == target) {
            if (found) throw std::runtime_error("ambiguous workspace");
            found = &ws;
        }
        if (!found) throw std::runtime_error("workspace not found");
        return *found;
    }
    std::shared_ptr<Pane> spawn_pane(const std::string& sid, const std::string& role, const std::string& cwd,
            const std::string& command, bool light, std::vector<std::shared_future<void>>& staged) {
        if (contains_nul(cwd)) throw std::runtime_error("working directory must not contain NUL bytes");
        if (cwd.size() > max_persisted_string_length) throw std::runtime_error("working directory exceeds maximum length");
        if (contains_nul(command) || command.size() > max_persisted_string_length)
            throw std::runtime_error("command must not contain NUL bytes or exceed maximum length");
        std::error_code ec;
        if (!std::filesystem::is_directory(fs_path(cwd), ec)) throw std::runtime_error("working directory does not exist");
        auto permit = retirement.reserve();
        auto owned = std::make_shared<Pane>();
        auto pane = std::shared_ptr<Pane>(owned.get(), [this, owned, permit](Pane*) mutable {
            auto completion = owned->retirement;
            retirement.retire([owned = std::move(owned), permit]() mutable { owned.reset(); }, std::move(completion));
        });
        staged.push_back(pane->retired);
        pane->role = role; pane->cwd = cwd; pane->command = command;
        auto argv = options.shell;
        if (!command.empty()) {
#ifdef _WIN32
            auto shell = environment_value("COMSPEC"); argv = {shell.empty() ? "cmd.exe" : shell, "/D", "/S", "/C", command};
#else
            argv = {"/bin/sh", "-c", command};
#endif
        }
        SpawnOptions opts{argv, cwd, {{"SHELLSTEAD_SOCKET", options.child_endpoint}, {"SHELLSTEAD_SESSION_ID", sid},
            {"SHELLSTEAD_PANE_ID", pane->id}, {"SHELLSTEAD_PANE", role}, {"SHELLSTEAD_ENABLED", "1"}, {"SHELLSTEAD_STATE_DIR", fs_string(fs_path(options.socket).parent_path())},
            {"TERM", "xterm-256color"}, {"COLORTERM", "truecolor"}}, 100, 30};
        if (!options.token_file.empty()) opts.environment["SHELLSTEAD_TOKEN_FILE"] = options.token_file;
        // The callback must never acquire the last Pane owner and destroy/join
        // its own PTY reader/waiter thread during concurrent session closure.
        pane->terminal.set_theme(light);
        if (options.before_spawn) options.before_spawn();
        pane->terminal.spawn(opts, [state = pane->exit_state](int code) {
            state->code = code; state->exited = true;
        });
        return pane;
    }
    // Startup and the remaining runtime pane paths still use the synchronous
    // wrapper. Creation workers use spawn_pane with only immutable input.
    std::shared_ptr<Pane> spawn(const std::string& sid, const std::string& role, const std::string& cwd,
                                const std::string& command = {}, std::optional<bool> explicit_light = std::nullopt) {
        bool light = explicit_light.value_or(false);
        if (!explicit_light.has_value()) {
            for (const auto& win : windows) for (const auto& ws : win.workspaces) for (const auto& s : ws.sessions)
                if (s->id == sid) light = win.ui.at("theme") == "light";
        }
        std::vector<std::shared_future<void>> staged;
        try { return spawn_pane(sid, role, cwd, command, light, staged); }
        catch (...) {
            if (dispatch_retirements) dispatch_retirements->insert(dispatch_retirements->end(), staged.begin(), staged.end());
            throw;
        }
    }
    ControlReply launch_sessions(Window* destination_window, Workspace* destination_workspace,
            Json launches, bool run_commands = true, bool select_root = false,
            std::string recent_id = {}, std::string window_name = "shellstead") {
        if (stopping) throw std::runtime_error("process creation is stopping");
        std::size_t session_count = launches.size(), window_count = windows.size() + (destination_window ? 0 : 1);
        for (const auto& win : windows) for (const auto& ws : win.workspaces) session_count += ws.sessions.size();
        for (const auto& [id, creation] : creations) {
            session_count += creation->sessions; window_count += creation->new_window;
            if (!recent_id.empty() && creation->recent_id == recent_id) throw std::runtime_error("recent session is already opening");
        }
        if (session_count > 128) throw std::runtime_error("session limit reached (128)");
        if (window_count > 8) throw std::runtime_error("window limit reached");
        for (auto& launch : launches) {
            launch["name"] = plain_name(launch, "name", "shell");
            if (!launch.contains("cwd")) launch["cwd"] = options.cwd;
            launch["cwd"] = persisted_text(launch.at("cwd").get<std::string>(), "cwd");
            for (const char* key : {"command", "splitCommand", "scratchCommand", "context", "info"}) {
                if (launch.contains(key)) launch[key] = persisted_text(launch.at(key).get<std::string>(), key);
            }
            if (!launch.contains("id")) launch["id"] = uuid();
        }
        auto creation = std::make_shared<Creation>();
        creation->sessions = launches.size(); creation->new_window = !destination_window;
        creation->window = destination_window ? destination_window->id : uuid();
        creation->workspace = destination_workspace ? destination_workspace->id : uuid();
        creation->generation = destination_window ? destination_window->creation_generation : 0;
        creation->light = destination_window && destination_window->ui.at("theme") == "light";
        creation->parent = launches.front().value("parent", std::string{});
        for (const auto& launch : launches) creation->session_ids.push_back(launch.at("id"));
        creation->recent_id = std::move(recent_id);
        creation->permit = retirement.reserve();
        creations.emplace(creation->id, creation);
        try {
            auto future = creation_queue.submit([this, creation, launches = std::move(launches), run_commands,
                    select_root, window_name = std::move(window_name)] {
                std::vector<std::shared_ptr<Session>> staged;
                std::vector<std::shared_future<void>> retired;
                std::vector<std::function<void()>> cancellations;
                Json response;
                bool committed = false;
                try {
                    { std::scoped_lock lock(mutex);
                      if (stopping || creation->cancelled) throw std::runtime_error("process creation cancelled"); }
                    for (const auto& launch : launches) {
                        if (creation->cancelled) throw std::runtime_error("process creation cancelled");
                        auto s = std::make_shared<Session>(); staged.push_back(s);
                        s->id = launch.at("id"); s->name = launch.at("name"); s->cwd = launch.at("cwd");
                        s->parent = launch.value("parent", std::string{});
                        auto create = [&](const char* role, const char* command_key) {
                            if (creation->cancelled) throw std::runtime_error("process creation cancelled");
                            const auto command = launch.value(command_key, std::string{});
                            auto p = spawn_pane(s->id, role, s->cwd, run_commands ? command : "", creation->light, retired);
                            p->command = command; return p;
                        };
                        s->primary = create("left", "command");
                        if (launch.value("split", false)) {
                            s->split = create("right", "splitCommand"); s->split_visible = true;
                            s->axis = launch.value("axis", "vertical"); s->ratio = launch.value("ratio", .5);
                        }
                        if (launch.value("scratch", false)) s->scratch = create("scratch", "scratchCommand");
                        s->flagged = launch.value("flagged", false); s->tint = launch.value("tint", "");
                        s->context = launch.value("context", ""); s->info = launch.value("info", "");
                    }
                    {
                        std::scoped_lock lock(mutex);
                        CreationCommitSample sample{*this};
                        if (stopping || creation->cancelled) throw std::runtime_error("process creation cancelled");
                        auto recent_entry = recent.end();
                        if (!creation->recent_id.empty()) {
                            recent_entry = std::find_if(recent.begin(), recent.end(), [&](const auto& item) { return item.at("id") == creation->recent_id; });
                            if (recent_entry == recent.end()) throw std::runtime_error("recent session no longer exists");
                        }
                        Window candidate;
                        Window* win = nullptr;
                        Workspace* ws = nullptr;
                        if (creation->new_window) {
                            candidate.id = creation->window; candidate.name = window_name;
                            candidate.workspaces.push_back({creation->workspace, "default", {}, false, false, {}, {}, {}, {}});
                            win = &candidate; ws = &candidate.workspaces.front();
                        } else {
                            for (auto& item : windows) if (item.id == creation->window) win = &item;
                            if (!win || win->creation_generation != creation->generation) throw std::runtime_error("creation destination changed");
                            for (auto& item : win->workspaces) if (item.id == creation->workspace) ws = &item;
                            if (!ws) throw std::runtime_error("creation workspace no longer exists");
                            if (!creation->parent.empty() && std::none_of(ws->sessions.begin(), ws->sessions.end(),
                                    [&](const auto& s) { return s->id == creation->parent; })) throw std::runtime_error("creation parent moved or closed");
                        }
                        response = success({{"id", creation->new_window ? creation->window : staged.front()->id}});
                        ws->sessions.reserve(ws->sessions.size() + staged.size());
                        for (std::size_t i = 0; i < staged.size(); ++i) {
                            const auto& s = staged[i]; ws->sessions.push_back(s);
                            if (!launches[i].value("noSelect", false)) select(*win, s, false);
                            events.publish("session.created", s->id, {{"name", s->name}});
                        }
                        if (select_root) select(*win, staged.front());
                        if (creation->new_window) windows.push_back(std::move(candidate));
                        if (recent_entry != recent.end()) recent.erase(recent_entry);
                        persisted_changed(); committed = creation->committed = true;
                        creations.erase(creation->id);
                        // Replay requests sent by the staged shell before another
                        // caller can overtake its startup status/message updates.
                        advance_pending_requests(cancellations);
                    }
                } catch (const std::exception& error) { response = failure(error.what()); }
                  catch (...) { response = failure("process creation failed"); }
                staged.clear(); // final candidate owners retire outside the model lock
                for (auto& cancel : cancellations) cancel();
                if (!committed) {
                    for (auto& owner : retired) owner.wait();
                    std::scoped_lock lock(mutex); creations.erase(creation->id);
                }
                // A reservation has its own retirement event even if no pane was
                // spawned. Close fences therefore work before worker execution,
                // after a failed spawn and while rollback cleanup is in flight.
                retirement.retire([permit = std::move(creation->permit)] {}, creation->completion);
                return response;
            });
            return ControlReply(std::move(future), [creation] { creation->cancelled = true; });
        } catch (...) {
            creations.erase(creation->id);
            retirement.retire([permit = std::move(creation->permit)] {}, creation->completion);
            throw;
        }
    }
    ControlReply preprocess_file(Window& w, const std::string& cmd, Json request, const Json& args, const std::string& target) {
        if (stopping) return failure("file operations are stopping");
        const bool config = cmd == "config.reload";
        auto reservation = std::make_shared<Creation>();
        reservation->role = config ? "config" : "image";
        reservation->window = w.id;
        reservation->generation = config ? w.ui_generation : w.creation_generation;
        if (!config) {
            check_job_capacity();
            auto s = session(w, target);
            reservation->target_session = s->id; reservation->parent = args.value("pane", std::string{});
            if (s->overlays.contains(reservation->parent)) return failure("overlay already open");
            for (const auto& [id, creation] : creations)
                if (creation->role == "image" && creation->target_session == s->id && creation->parent == reservation->parent)
                    return failure("overlay is already opening");
            for (const auto& ws : w.workspaces) for (const auto& item : ws.sessions) if (item == s) reservation->workspace = ws.id;
            request["target"] = s->id;
        }
        request["args"]["window"] = w.id;
        const auto path = fs_path(args.at(config ? "path" : "image").get<std::string>());
        reservation->permit = retirement.reserve(); creations.emplace(reservation->id, reservation);
        try {
            auto future = file_operations.submit([this, reservation, config, cmd, path, request = std::move(request)] {
                Json response;
                try {
                    if (reservation->cancelled) throw std::runtime_error("file operation cancelled");
                    if (options.before_file_operation) options.before_file_operation(path, cmd);
                    if (reservation->cancelled) throw std::runtime_error("file operation cancelled");
                    Preprocessed prep; prep.complete = true;
                    if (config) {
                        prep.config = Json::parse(read_regular_text(path, 64UZ * 1024UZ), [](int depth, Json::parse_event_t, Json&) {
                            if (depth > 16) throw std::runtime_error("configuration nesting limit exceeded");
                            return true;
                        });
                        const Json schema = {{"type", "object"}, {"additionalProperties", false}, {"properties", {
                            {"fontSize", {{"type", "integer"}, {"minimum", 6}, {"maximum", 72}}},
                            {"theme", {{"type", "string"}, {"enum", {"dark", "light"}}}}}}};
                        if (!schema_matches(prep.config, schema)) throw std::runtime_error("invalid UI configuration");
                    } else {
                        std::error_code ec;
                        auto absolute = std::filesystem::absolute(path, ec);
                        if (ec || !std::filesystem::is_regular_file(absolute, ec)) throw std::runtime_error("image file not found");
                        prep.verified_image_path = fs_string(absolute);
                    }
                    ControlReply reply{Json{}};
                    {
                        std::scoped_lock lock(mutex);
                        CreationCommitSample sample{*this};
                        if (stopping || reservation->cancelled) throw std::runtime_error("file operation cancelled");
                        Window* win = nullptr;
                        for (auto& item : windows) if (item.id == reservation->window) win = &item;
                        if (!win || (config ? win->ui_generation : win->creation_generation) != reservation->generation)
                            throw std::runtime_error("file operation destination changed");
                        if (!config) {
                            bool present = false;
                            for (const auto& ws : win->workspaces) if (ws.id == reservation->workspace)
                                for (const auto& s : ws.sessions) if (s->id == reservation->target_session) present = true;
                            if (!present) throw std::runtime_error("image overlay destination moved or closed");
                        }
                        // Release the reserved image slot/job count atomically with
                        // final dispatch. Its identity is already pinned above.
                        creations.erase(reservation->id);
                        reply = dispatch_fenced(request, prep);
                    }
                    if (reply.completion.valid()) response = reply.completion.get();
                    else response = std::move(reply.response);
                } catch (const std::exception& error) { response = failure(error.what()); }
                  catch (...) { response = failure("file operation failed"); }
                { std::scoped_lock lock(mutex); creations.erase(reservation->id); }
                retirement.retire([permit = std::move(reservation->permit)] {}, reservation->completion);
                return response;
            });
            return ControlReply(std::move(future), [reservation] { reservation->cancelled = true; });
        } catch (...) {
            creations.erase(reservation->id);
            retirement.retire([permit = std::move(reservation->permit)] {}, reservation->completion);
            throw;
        }
    }
    std::shared_ptr<Pane> pane(const std::shared_ptr<Session>& s, const Json& args, const std::string& target = {}) {
        std::string role = s->scratch_visible ? "scratch" : (s->split_focused && s->split_visible ? "right" : "left");
        if (auto colon = target.find(':'); colon != std::string::npos) role = target.substr(colon + 1);
        role = args.value("pane", role);
        if (args.contains("paneID")) {
            const auto id = args.at("paneID").get<std::string>();
            for (const auto& p : {s->primary, s->split, s->scratch}) if (p && p->id == id) return p;
            for (auto& [key, jobid] : s->overlays) { auto& j = jobs.at(jobid); if (j->process && j->process->id == id) return j->process; }
            throw std::runtime_error("pane not found");
        }
        if (role == "primary" || role == "top") role = "left";
        if (role == "split" || role == "bottom") role = "right";
        auto p = role == "left" ? s->primary : role == "right" ? s->split : role == "scratch" ? s->scratch : nullptr;
        if (!p) throw std::runtime_error("pane not found");
        return p;
    }
    std::shared_ptr<Pane> pane_id(const std::string& id) {
        if (quick && quick->id == id) return quick;
        for (auto& w : windows) for (auto& ws : w.workspaces) for (auto& s : ws.sessions)
            for (const auto& p : {s->primary, s->split, s->scratch}) if (p && p->id == id) return p;
        for (auto& [key, j] : jobs) if (j->process && j->process->id == id) return j->process;
        throw std::runtime_error("pane not found");
    }
    void refresh_status(const std::shared_ptr<Session>& s, bool publish = true) {
        const auto previous = s->status;
        auto rank = [](const std::string& value) { return value == "blocked" ? 3 : value == "active" ? 2 : value == "completed" ? 1 : 0; };
        auto best = s->primary;
        for (const auto& candidate : {s->split, s->scratch}) if (candidate && rank(candidate->status) > rank(best->status)) best = candidate;
        s->status = best->status; s->color = best->color;
        if (publish && previous != s->status) events.publish("status", s->id, {{"name", s->name}, {"status", s->status}});
    }
    Json session_json(const std::shared_ptr<Session>& s, const Window& w) {
        Json surfaces = Json::array();
        for (const auto& p : {s->primary, s->split, s->scratch}) if (p) {
            bool visible = p == s->scratch ? s->scratch_visible : !s->scratch_visible && (p == s->primary || s->split_visible);
            surfaces.push_back({{"id", s->id + ":" + p->role}, {"paneID", p->id}, {"kind", p->role == "left" ? "primary" : p->role},
                {"role", p->role}, {"status", p->status}, {"statusColor", p->color},
                {"active", visible && (p == s->scratch || (p == s->split) == s->split_focused)}, {"visible", visible},
                // Publish exit metadata with tick's model revision, never directly
                // from the process callback between two equal-revision snapshots.
                {"exited", p->reported}, {"exitCode", p->reported ? p->code.load() : 0}});
        }
        Json overlays = Json::array();
        for (auto& [key, jid] : s->overlays) {
            auto& j = jobs.at(jid);
            if (j->opening_file || j->opening_process) continue; // publish only complete initial content/processes
            if (!j->process && j->kind == "overlay" && j->format == "command") continue;
            overlays.push_back({{"id", jid}, {"pane", key}, {"paneID", j->process ? j->process->id : ""}, {"sizePercent", j->percent},
                {"format", j->format}, {"content", j->content}});
        }
        Json node = {{"id", s->id}, {"name", s->name}, {"cwd", s->cwd}, {"active", s->id == w.selected},
            {"status", s->status}, {"statusColor", s->color}, {"flagged", s->flagged},
            {"tint", s->tint}, {"context", s->context}, {"info", s->info}, {"hud", {{"open", s->hud_open}, {"text", s->hud}}}, {"split", s->split_visible},
            {"splitAxis", s->axis}, {"splitRatio", s->ratio}, {"splitFocused", s->split_focused},
            {"scratch", s->scratch_visible}, {"overlay", !overlays.empty()}, {"overlays", overlays}, {"surfaces", surfaces}};
        if (!s->parent.empty()) node["parentID"] = s->parent;
        return node;
    }
    Json tree(Window& w) {
        Json spaces = Json::array();
        for (auto& ws : w.workspaces) {
            Json sessions = Json::array(); bool active = ws.id == w.active_workspace;
            for (auto& s : ws.sessions) {
                if (s->id == w.selected) active = true;
                if (!s->parent.empty()) continue;
                auto node = session_json(s, w); node["companions"] = Json::array();
                for (auto& child : ws.sessions) if (child->parent == s->id) node["companions"].push_back(session_json(child, w));
                sessions.push_back(std::move(node));
            }
            spaces.push_back({{"id", ws.id}, {"name", ws.name}, {"active", active}, {"flagged", ws.flagged}, {"tint", ws.tint}, {"context", ws.context}, {"info", ws.info},
                {"collapsed", ws.collapsed}, {"filter", ws.filter}, {"sessions", sessions}});
        }
        return {{"workspaces", spaces}};
    }
    std::shared_ptr<Job> job(const std::string& target, const std::string& expected = {}) {
        std::shared_ptr<Job> found;
        for (const auto& [id, candidate] : jobs) if (!target.empty() && id.starts_with(target)) {
            if (found) throw std::runtime_error("ambiguous job");
            found = candidate;
        }
        if (!found) throw std::runtime_error("job not found");
        if (!expected.empty() && found->kind != expected) throw std::runtime_error("job kind does not match command");
        return found;
    }
    bool window_move_available(const std::string& window_id = {}) const {
        if (!environment_value("WAYLAND_DISPLAY").empty() || environment_value("QT_QPA_PLATFORM").starts_with("wayland")) return false;
        for (const auto& [id, client] : clients) if ((window_id.empty() || client.window == window_id) && client.platform.starts_with("wayland")) return false;
        return true;
    }
    Json job_response(const std::shared_ptr<Job>& j) { return success({{"id", j->id}, {j->kind, j->result}}); }
    void complete_job(const std::shared_ptr<Job>& j) {
        if (j->done) return;
        j->done = true; j->finishing = false; j->result = std::move(j->pending_result);
        j->content.clear(); j->content.shrink_to_fit(); j->args = Json{};
        j->promise.set_value(job_response(j)); completed.push_back(j->id); changed();
        while (completed.size() > 64) { jobs.erase(completed.front()); completed.pop_front(); }
    }
    void complete_retired_jobs() {
        std::vector<std::shared_ptr<Job>> ready;
        for (auto& [id, job] : jobs) if (job->finishing && job->retired.valid() &&
            job->retired.wait_for(std::chrono::seconds(0)) == std::future_status::ready) ready.push_back(job);
        for (auto& job : ready) complete_job(job);
    }
    void finish(const std::shared_ptr<Job>& j, Json result) {
        if (j->done) return;
        if (j->finishing) {
            if (j->retired.valid() && dispatch_retirements) dispatch_retirements->push_back(j->retired);
            return;
        }
        j->finishing = true; j->pending_result = std::move(result);
        if (j->read_ticket) { j->read_ticket->store(true); j->read_ticket.reset(); }
        ++j->read_generation;
        if (j->opening_file) {
            j->opening_file->set_value(failure("overlay open cancelled")); j->opening_file.reset();
        }
        if (j->kind == "overlay") {
            for (auto& w : windows) for (auto& ws : w.workspaces) for (auto& s : ws.sessions) if (s->id == j->session) {
                auto it = s->overlays.find(j->pane); if (it != s->overlays.end() && it->second == j->id) s->overlays.erase(it);
            }
            for (const auto& [cid, c] : creations) {
                if (c->target_session == j->session && c->role == "overlay" && c->parent == j->pane) {
                    c->cancelled = true;
                    j->retired = c->retired;
                    if (dispatch_retirements) dispatch_retirements->push_back(c->retired);
                }
            }
            if (j->process) {
                detaching(j->process);
                inboxes.erase(j->process->id);
                j->retired = j->process->retired;
                j->process.reset(); // final release queues cleanup; never joins here
            }
            changed();
        }
        // Keep polling/blocking job results pending until the actual owner has
        // been destroyed. Tick commits completion; disconnect only enqueues it.
        if (!j->retired.valid() || j->retired.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            complete_job(j);
    }
    void cancel(const std::string& id, const std::string& reason) {
        std::scoped_lock lock(mutex); auto found = jobs.find(id);
        if (found != jobs.end()) finish(found->second, {{"result", "cancelled"}, {"reason", reason}});
    }
    bool has_gui(const std::string& window_id) {
        for (const auto& [id, c] : clients) if (c.window == window_id && Clock::now() - c.seen < std::chrono::seconds(10)) return true;
        return false;
    }
    bool webengine_available(const std::string& window_id = {}) const {
        const auto now = Clock::now();
        for (const auto& [id, c] : clients) {
            if (now - c.seen < std::chrono::seconds(10) && c.webengine &&
                (window_id.empty() || c.window == window_id)) {
                return true;
            }
        }
        return false;
    }
    bool refresh_file(const std::shared_ptr<Job>& job) {
        if (stopping || job->read_ticket) return false;
        std::optional<int> tail;
        if (job->args.contains("tail")) tail = job->args.at("tail").get<int>();
        auto ticket = file_reader.submit(job->id, job->read_generation + 1, fs_path(job->file), tail);
        if (!ticket) return false;
        ++job->read_generation; job->read_ticket = std::move(ticket); return true;
    }
    void apply_file_completions() {
        for (auto& result : file_reader.take_completed()) {
            auto found = jobs.find(result.job);
            if (found == jobs.end()) continue;
            auto j = found->second;
            if (j->done || j->finishing || result.ticket->load() || j->read_ticket != result.ticket ||
                j->read_generation != result.generation) continue;
            j->read_ticket.reset(); j->refreshed = Clock::now();
            // Revalidate the reservation, not a captured vector/reference. A
            // closed/replaced overlay must never be resurrected by a late read.
            bool reserved = false;
            for (const auto& w : windows) for (const auto& ws : w.workspaces) for (const auto& s : ws.sessions)
                if (s->id == j->session) {
                    auto slot = s->overlays.find(j->pane);
                    reserved = slot != s->overlays.end() && slot->second == j->id;
                }
            if (stopping || !reserved || !has_gui(j->window)) {
                finish(j, {{"result", "cancelled"}, {"reason", "presentation-lost"}}); continue;
            }
            auto opening = std::move(j->opening_file);
            if (opening && !result.error.empty()) {
                opening->set_value(failure(result.error));
                finish(j, {{"result", "cancelled"}, {"reason", "file-read-failed"}}); continue;
            }
            auto content = result.error.empty() ? std::move(result.content) : std::move(result.error);
            if (opening || j->content != content) { j->content = std::move(content); changed(); }
            if (opening) opening->set_value(success({{"id", j->session}, {"jobID", j->id}, {"paneID", ""}}));
        }
    }
    void check_job_capacity() {
        auto count = std::count_if(jobs.begin(), jobs.end(), [](const auto& pair) { return !pair.second->done; });
        for (const auto& [id, creation] : creations) if (creation->role == "image") ++count;
        if (count >= 4) throw std::runtime_error("interactive job limit reached (4)");
    }
    struct PaneCommitResult {
        Json response;
        std::optional<ControlReply> deferred;
        std::shared_ptr<Pane> retired_pane;
    };
    template <class Commit>
    ControlReply submit_pane_creation(
        std::shared_ptr<Creation> creation,
        std::string spawn_session_id,
        std::string spawn_role,
        std::string cwd,
        std::string command,
        Commit&& commit) {
        creation->permit = retirement.reserve();
        creations.emplace(creation->id, creation);
        try {
            auto future = creation_queue.submit(
                [this, creation,
                 spawn_session_id = std::move(spawn_session_id),
                 spawn_role = std::move(spawn_role),
                 cwd = std::move(cwd),
                 command = std::move(command),
                 commit = std::forward<Commit>(commit)]() mutable {
                std::vector<std::shared_future<void>> retired;
                std::shared_ptr<Pane> p;
                std::shared_ptr<Pane> swapped;
                Json response;
                bool committed = false;
                try {
                    {
                        std::scoped_lock lock(mutex);
                        if (stopping || creation->cancelled) throw std::runtime_error("process creation cancelled");
                    }
                    p = spawn_pane(spawn_session_id, spawn_role, cwd, command, creation->light, retired);
                    std::optional<ControlReply> deferred;
                    {
                        std::scoped_lock lock(mutex);
                        CreationCommitSample sample{*this};
                        if (stopping || creation->cancelled) throw std::runtime_error("process creation cancelled");
                        Window* win = nullptr;
                        for (auto& item : windows) if (item.id == creation->window) win = &item;
                        if (!win || win->creation_generation != creation->generation)
                            throw std::runtime_error("creation destination changed");
                        std::shared_ptr<Session> dest_s;
                        if (!creation->target_session.empty()) {
                            for (auto& ws : win->workspaces)
                                for (auto& item : ws.sessions)
                                    if (item->id == creation->target_session) dest_s = item;
                            if (!dest_s) throw std::runtime_error("creation session no longer exists");
                        }
                        auto result = commit(*win, dest_s, p, *creation);
                        swapped = std::move(result.retired_pane);
                        deferred = std::move(result.deferred);
                        response = std::move(result.response);
                        committed = creation->committed = true;
                        if (!swapped) creations.erase(creation->id);
                    }
                    if (deferred) {
                        if (deferred->completion.valid()) response = deferred->completion.get();
                        else response = std::move(deferred->response);
                    }
                } catch (const std::exception& error) { response = failure(error.what()); }
                  catch (...) { response = failure("process creation failed"); }
                p.reset();
                if (swapped) {
                    auto old_retired = swapped->retired;
                    swapped.reset();
                    old_retired.wait();
                    std::scoped_lock lock(mutex);
                    creations.erase(creation->id);
                }
                if (!committed) {
                    for (auto& owner : retired) owner.wait();
                    std::scoped_lock lock(mutex);
                    creations.erase(creation->id);
                }
                retirement.retire([permit = std::move(creation->permit)] {}, creation->completion);
                return response;
            });
            return ControlReply(std::move(future), [creation] { creation->cancelled = true; });
        } catch (...) {
            creations.erase(creation->id);
            retirement.retire([permit = std::move(creation->permit)] {}, creation->completion);
            throw;
        }
    }
    Json layout_snapshot() const {
        Json saved = {{"version", 1}, {"restoreMode", options.restore_mode}, {"windows", Json::array()}};
        for (std::size_t wi = 0; wi < windows.size(); ++wi) {
            const auto& w = windows.at(wi);
            if (w.id == selected_window) saved.emplace("selectedWindow", wi);
            Json win = {{"name", w.name},
                        {"ui", {{"fontSize", w.ui.at("fontSize")}, {"theme", w.ui.at("theme")}}},
                        {"workspaces", Json::array()}};
            if (!w.selected.empty()) win.emplace("selected", w.selected);
            for (const auto& ws : w.workspaces) {
                Json space = {{"name", ws.name}, {"sessions", Json::array()}};
                if (ws.flagged) space["flagged"] = true;
                if (ws.collapsed) space["collapsed"] = true;
                if (!ws.tint.empty()) space["tint"] = ws.tint;
                if (!ws.context.empty()) space["context"] = ws.context;
                if (!ws.info.empty()) space["info"] = ws.info;
                for (const auto& s : ws.sessions) {
                    Json item = {{"id", s->id}, {"parent", s->parent},
                        {"name", s->name}, {"cwd", s->cwd}, {"command", s->primary->command}, {"split", bool(s->split)},
                        {"splitVisible", s->split_visible}, {"splitCommand", s->split ? s->split->command : ""},
                        {"axis", s->axis}, {"ratio", s->ratio}, {"scratch", bool(s->scratch)},
                        {"scratchCommand", s->scratch ? s->scratch->command : ""}};
                    if (s->flagged) item["flagged"] = true;
                    if (!s->tint.empty()) item["tint"] = s->tint;
                    if (!s->context.empty()) item["context"] = s->context;
                    if (!s->info.empty()) item["info"] = s->info;
                    space["sessions"].push_back(std::move(item));
                }
                win["workspaces"].push_back(std::move(space));
            }
            saved["windows"].push_back(std::move(win));
        }
        return saved;
    }
    void save_layout() {
        if (!initialized || options.layout_file.empty() || !layout_dirty) return;
        auto saved = layout_snapshot();
        // Transient tree revisions (status, focus, overlays) do not advance the
        // persistence generation. The writer owns dirty/retry state thereafter.
        if (saved != last_layout) { layout_store.submit(saved); last_layout = std::move(saved); }
        layout_dirty = false;
    }
    void start() {
        // Read/validate everything before starting processes. Candidate owners
        // stay local until every spawn succeeds; unwinding cannot save them.
        Json saved;
        auto mode = options.restore_mode;
        std::error_code ec;
        if (!options.layout_file.empty() && std::filesystem::exists(fs_path(options.layout_file), ec)) {
            saved = read_layout(fs_path(options.layout_file));
            if (!options.restore_mode_explicit) mode = saved.value("restoreMode", mode);
        }
        if (ec) throw std::runtime_error("cannot inspect layout file: " + ec.message());
        if (mode != "layout" && mode != "commands") throw std::runtime_error("invalid restore mode");
        bool needs_default_cwd = saved.is_null() || saved.at("windows").empty();
        if (!saved.is_null()) for (const auto& win : saved.at("windows"))
            for (const auto& ws : win.at("workspaces")) for (const auto& s : ws.at("sessions"))
                needs_default_cwd = needs_default_cwd || !s.contains("cwd");
        if (needs_default_cwd && (contains_nul(options.cwd) || !std::filesystem::is_directory(fs_path(options.cwd), ec)))
            throw std::runtime_error("default working directory does not exist");
        std::vector<Window> candidate;
        if (!saved.is_null()) for (const auto& saved_w : saved.at("windows")) {
            candidate.emplace_back(); auto& w = candidate.back(); w.name = saved_w.value("name", "shellstead");
            if (const auto ui_it = saved_w.find("ui"); ui_it != saved_w.end() && ui_it->is_object()) {
                if (ui_it->contains("fontSize")) w.ui.at("fontSize") = ui_it->at("fontSize");
                if (ui_it->contains("theme")) w.ui.at("theme") = ui_it->at("theme");
            }
            const bool light = w.ui.at("theme") == "light";
            std::map<std::string, std::pair<std::string, std::string>> window_sessions;
            for (const auto& saved_ws : saved_w.at("workspaces")) {
                w.workspaces.push_back({uuid(), saved_ws.at("name"), {},
                    saved_ws.value("flagged", false), saved_ws.value("collapsed", false),
                    saved_ws.value("tint", ""), saved_ws.value("context", ""), saved_ws.value("info", ""), {}});
                auto& ws = w.workspaces.back();
                std::map<std::string, std::string> ids;
                for (const auto& saved_s : saved_ws.at("sessions")) {
                    auto s = std::make_shared<Session>();
                    s->name = saved_s.value("name", "shell"); s->cwd = saved_s.value("cwd", options.cwd);
                    s->flagged = saved_s.value("flagged", false);
                    s->tint = saved_s.value("tint", "");
                    s->context = saved_s.value("context", "");
                    s->info = saved_s.value("info", "");
                    s->primary = spawn(s->id, "left", s->cwd, mode == "commands" ? saved_s.value("command", "") : "", light);
                    s->primary->command = saved_s.value("command", "");
                    if (saved_s.value("split", false)) {
                        s->split = spawn(s->id, "right", s->cwd, mode == "commands" ? saved_s.value("splitCommand", "") : "", light);
                        s->split_visible = saved_s.value("splitVisible", true);
                        s->axis = saved_s.value("axis", "vertical"); s->ratio = saved_s.value("ratio", .5);
                        s->split->command = saved_s.value("splitCommand", "");
                    }
                    if (saved_s.value("scratch", false)) {
                        s->scratch = spawn(s->id, "scratch", s->cwd, mode == "commands" ? saved_s.value("scratchCommand", "") : "", light);
                        s->scratch->command = saved_s.value("scratchCommand", "");
                    }
                    const auto saved_id = saved_s.at("id").get<std::string>();
                    ids.emplace(saved_id, s->id);
                    window_sessions.emplace(saved_id, std::pair<std::string, std::string>{s->id, ws.id});
                    ws.sessions.push_back(s);
                    if (!saved_s.value("noSelect", false)) { w.selected = s->id; w.active_workspace = ws.id; }
                }
                for (std::size_t i = 0; i < ws.sessions.size(); ++i) {
                    const auto parent = saved_ws.at("sessions").at(i).value("parent", std::string{});
                    if (!parent.empty()) ws.sessions.at(i)->parent = ids.at(parent);
                }
            }
            if (const auto sel = saved_w.value("selected", std::string{}); !sel.empty()) {
                if (const auto found = window_sessions.find(sel); found != window_sessions.end()) {
                    w.selected = found->second.first;
                    w.active_workspace = found->second.second;
                }
            }
            if (w.workspaces.empty()) w.workspaces.push_back({uuid(), "default", {}, false, false, {}, {}, {}, {}});
            if (w.active_workspace.empty()) w.active_workspace = w.workspaces.front().id;
        }
        if (candidate.empty()) {
            candidate.emplace_back(); auto& w = candidate.back();
            w.workspaces.push_back({uuid(), "default", {}, false, false, {}, {}, {}, {}});
            auto s = std::make_shared<Session>(); s->name = "shell"; s->cwd = options.cwd;
            s->primary = spawn(s->id, "left", s->cwd);
            w.workspaces.front().sessions.push_back(s); w.selected = s->id; w.active_workspace = w.workspaces.front().id;
        }
        std::size_t selected_window_index = 0;
        if (!saved.is_null()) {
            if (const auto sw = saved.find("selectedWindow"); sw != saved.end() && sw->is_number_integer()) {
                const auto index = sw->get<std::int64_t>();
                if (index >= 0 && static_cast<std::size_t>(index) < candidate.size())
                    selected_window_index = static_cast<std::size_t>(index);
            }
        }
        std::scoped_lock lock(mutex);
        windows = std::move(candidate); options.restore_mode = mode;
        selected_window = windows.at(selected_window_index).id; initialized = true;
        events.publish("app.launched", "");
        for (const auto& w : windows) for (const auto& ws : w.workspaces) for (const auto& s : ws.sessions)
            events.publish("session.created", s->id, {{"name", s->name}});
        persisted_changed(); save_layout();
    }
    Json shutdown() {
        std::vector<std::function<void()>> cancellations;
        std::map<std::string, std::shared_ptr<Waiter>> pending_waiters;
        {
            std::scoped_lock lock(mutex);
            if (initialized) save_layout();
            stopping = true;
            for (const auto& [id, creation] : creations) creation->cancelled = true;
            cancellations = cancel_pending_requests();
            pending_waiters.swap(waiters);
            std::vector<std::shared_ptr<Job>> file_jobs;
            for (auto& [id, job] : jobs) if (!job->done && (job->opening_file || job->read_ticket || !job->file.empty())) file_jobs.push_back(job);
            for (auto& job : file_jobs) finish(job, {{"result", "cancelled"}, {"reason", "daemon-stopped"}});
        }
        for (auto& [id, waiter] : pending_waiters) waiter->promise.set_value(failure("daemon stopped"));
        for (auto& cancel : cancellations) cancel();
        // No model lock across filesystem work or the worker join. The worker
        // attempts pending data once, including an immediate final retry.
        layout_store.shutdown();
        file_reader.shutdown();
        creation_queue.shutdown();
        file_operations.shutdown();
        pane_operations.shutdown();
        return layout_store.status();
    }

    ControlReply dispatch(const Json& request) {
        auto validation = validate_request(request);
        if (!validation.ok) {
            Json err = failure(validation.error);
            err["code"] = validation.code ? validation.code : -32602;
            return err;
        }
        const auto requested = Clock::now();
        std::unique_lock lock(mutex);
        const auto acquired = Clock::now();
        const auto waited = std::chrono::duration<double, std::milli>(acquired - requested).count();
        ++dispatch_count; lock_wait_total_ms += waited; lock_wait_max_ms = std::max(lock_wait_max_ms, waited);
        struct HoldSample {
            Impl* state = nullptr; Clock::time_point began;
            HoldSample(Impl* s, Clock::time_point start) noexcept : state(s), began(start) {}
            ~HoldSample() { state->dispatch_hold_max_ms = std::max(state->dispatch_hold_max_ms,
                std::chrono::duration<double, std::milli>(Clock::now() - began).count()); }
            HoldSample(const HoldSample&) = delete;
            HoldSample& operator=(const HoldSample&) = delete;
            HoldSample(HoldSample&&) = delete;
            HoldSample& operator=(HoldSample&&) = delete;
        } sample{this, acquired};
        return dispatch_fenced(request, Preprocessed{}, &validation);
    }
    ControlReply dispatch_fenced(const Json& request, const Preprocessed& prep = {},
                                 const ValidationResult* prevalidated = nullptr) {
        std::vector<std::shared_future<void>> detached;
        const auto previous = dispatch_retirements;
        dispatch_retirements = &detached;
        struct ClearRetirements { Impl* state = nullptr; std::vector<std::shared_future<void>>* previous = nullptr;
            ClearRetirements(Impl* s, std::vector<std::shared_future<void>>* prev) noexcept : state(s), previous(prev) {}
            ~ClearRetirements() { state->dispatch_retirements = previous; }
            ClearRetirements(const ClearRetirements&) = delete;
            ClearRetirements& operator=(const ClearRetirements&) = delete;
            ClearRetirements(ClearRetirements&&) = delete;
            ClearRetirements& operator=(ClearRetirements&&) = delete;
        } clear{this, previous};
        auto reply = [&]() -> ControlReply {
            try { return dispatch_locked(request, prep, prevalidated); }
            catch (const std::exception& error) { return failure(error.what()); }
        }();
        // Fence exactly the detached owners, including those still leased by an
        // operation. Unrelated requests never inherit another pane's retirement.
        if (!detached.empty() && !reply.completion.valid())
            return ControlReply(retirement.after(std::move(detached), std::move(reply.response)), {});
        return reply;
    }
    ControlReply dispatch_locked(const Json& request, const Preprocessed& prep = {},
                                 const ValidationResult* prevalidated = nullptr) {
        // A close barrier can resolve between ticks. Reconcile cleanup before
        // the next request observes job results or interactive admission.
        complete_retired_jobs();
        std::optional<ValidationResult> local_validation;
        if (!prevalidated) local_validation.emplace(validate_request(request));
        const auto& validation = prevalidated ? *prevalidated : *local_validation;
        if (!validation.ok) {
            Json err = failure(validation.error);
            err["code"] = validation.code ? validation.code : -32602;
            return err;
        }
        auto cmd = validation.canonical_cmd;
        auto args = request.value("args", Json::object());
        const auto target = request.value("target", std::string("active"));
        if (cmd == "version") {
            auto creation_status = creation_queue.status(); creation_status["pendingRequests"] = pending_requests.size();
            auto capabilities = command_registry().at("capabilities");
            if (webengine_available()) capabilities.push_back("html-overlay");
#ifdef SHELLSTEAD_GUI_CONTROL
            capabilities.push_back("window-resize"); capabilities.push_back("window-fullscreen");
            if (window_move_available()) capabilities.push_back("window-move");
#endif
            return success({{"app", "shellstead"}, {"version", SHELLSTEAD_VERSION}, {"protocol", 1}, {"capabilities", capabilities}, {"pid", current_process_id()}, {"persistence", layout_store.status()}, {"lifecycle", retirement.status()}, {"fileReads", file_reader.status()}, {"fileOperations", file_operations.status()}, {"paneOperations", pane_operations.status()}, {"creations", std::move(creation_status)},
                {"modelLock", {{"dispatchCount", dispatch_count}, {"waitTotalMs", lock_wait_total_ms}, {"waitMaxMs", lock_wait_max_ms}, {"dispatchHoldMaxMs", dispatch_hold_max_ms},
                    {"tickCount", tick_count}, {"tickHoldMaxMs", tick_hold_max_ms},
                    {"creationCommitCount", creation_commit_count}, {"creationCommitHoldMaxMs", creation_commit_hold_max_ms}}}});
        }
        if (cmd == "recent.list") return success({{"sessions", recent}});
        if (cmd == "restore.mode") { options.restore_mode = args.at("mode"); persisted_changed(); return success({{"mode", options.restore_mode}}); }
        if (cmd == "restore.capture" || cmd == "restore.clear") {
            if (options.layout_file.empty()) return failure("layout persistence is not configured");
            auto snapshot = layout_snapshot();
            const bool is_capture = cmd == "restore.capture";
            auto completion = is_capture ? layout_store.submit(snapshot) : layout_store.clear();
            last_layout = is_capture ? std::move(snapshot) : Json{};
            layout_dirty = false;
            return ControlReply(std::move(completion), {});
        }
        if (cmd == "theme.list") return success({{"themes", Json::array({"dark", "light"})}});
        if (cmd == "keymap.list") return success({{"bindings", Json::array({
            {{"action", "new-session"}, {"shortcut", "Ctrl+Shift+T"}}, {{"action", "split"}, {"shortcut", "Ctrl+Shift+D"}},
            {{"action", "split-horizontal"}, {"shortcut", "Ctrl+Shift+E"}}, {{"action", "focus-other"}, {"shortcut", "Ctrl+Shift+O"}},
            {{"action", "scratch"}, {"shortcut", "Ctrl+J"}}, {{"action", "quick"}, {"shortcut", "Ctrl+`"}}, {{"action", "dashboard"}, {"shortcut", "Ctrl+Shift+M"}}})}});
        if (cmd == "shellstead.shutdown") { stopping = true; return success(); }
        if (cmd == "events.read") {
            std::optional<std::pair<std::string, std::uint64_t>> cursor;
            if (args.contains("run") != args.contains("after")) return failure("run and after must be supplied together");
            if (args.contains("run")) {
                std::uint64_t after_seq = args.at("after").is_number()
                    ? args.at("after").get<std::uint64_t>()
                    : parse_sequence(args.at("after").get<std::string>());
                cursor = {args.at("run").get<std::string>(), after_seq};
            }
            std::set<std::string> kinds;
            static const std::set<std::string> allowed = {"status", "notify", "session.created", "session.closed", "session.selected",
                "tree.changed", "pane.split", "pane.scratch", "pane.focused", "app.launched", "message"};
            for (auto& field : args.value("kinds", std::vector<std::string>{})) {
                for (std::size_t begin = 0;;) {
                    auto end = field.find(',', begin); if (end == std::string::npos) end = field.size();
                    auto kind = field.substr(begin, end - begin);
                    auto first = kind.find_first_not_of(" \t\r\n"), last = kind.find_last_not_of(" \t\r\n");
                    kind = first == std::string::npos ? "" : kind.substr(first, last - first + 1);
                    if (!allowed.contains(kind)) return failure("invalid event kind: " + kind);
                    kinds.insert(kind);
                    if (end == field.size()) break;
                    begin = end + 1;
                }
            }
            return events.read(cursor, kinds, args.value("limit", 100));
        }
        if (cmd == "shellstead.wait") {
            auto j = job(target);
            if (j->done) return job_response(j);
            if (j->waiting) return failure("job already has a blocking waiter");
            j->waiting = true;
            return ControlReply(j->future, [this, id = j->id] { cancel(id, "client-disconnected"); });
        }
        if (cmd == "pick.result" || cmd == "ask.result" || cmd == "shellstead.overlay.result") return job_response(job(target, cmd == "pick.result" ? "pick" : cmd == "ask.result" ? "ask" : "overlay"));
        if (cmd == "pick.cancel" || cmd == "ask.cancel" || cmd == "shellstead.cancel") {
            auto j = job(target, cmd == "pick.cancel" ? "pick" : cmd == "ask.cancel" ? "ask" : ""); finish(j, {{"result", "cancelled"}}); return success({{"id", j->id}});
        }
        // Explicit session IDs are globally unique, including hooks from another window.
        if ((cmd.starts_with("session.") || cmd.starts_with("msg.")) && target != "active" && !args.contains("window")) {
            auto prefix = target.substr(0, target.find(':')); std::string found;
            for (auto& win : windows) for (auto& ws : win.workspaces) for (auto& candidate : ws.sessions)
                if (!prefix.empty() && candidate->id.starts_with(prefix)) {
                    if (!found.empty()) return failure("ambiguous session");
                    found = win.id;
                }
            std::shared_ptr<Creation> opening;
            std::string opening_id;
            for (const auto& [id, creation] : creations) for (const auto& sid : creation->session_ids)
                if (!prefix.empty() && sid.starts_with(prefix)) {
                    if (!found.empty() || opening) return failure("ambiguous session");
                    opening = creation; opening_id = sid;
                }
            if (opening) {
                if (stopping) return failure("process creation is stopping");
                if (pending_requests.size() >= 64) return failure("pending session request capacity reached");
                auto pending = std::make_shared<PendingRequest>(); pending->creation = std::move(opening);
                pending->request = request;
                pending->request["target"] = opening_id + target.substr(prefix.size());
                auto future = pending->completion.get_future().share(); pending_requests.push_back(pending);
                return ControlReply(std::move(future), [pending] { pending->cancelled = true; });
            }
            if (!found.empty()) args["window"] = found;
        }
        if (cmd.starts_with("workspace.") && target != "active" && !args.contains("window")) {
            std::string found;
            for (auto& win : windows) for (auto& ws : win.workspaces)
                if (ws.id.starts_with(target) || ws.name == target) {
                    if (!found.empty()) return failure("ambiguous workspace");
                    found = win.id;
                }
            if (!found.empty()) args["window"] = found;
        }
        if (cmd.starts_with("window.") && target != "active" && !args.contains("window")) args["window"] = target;
        auto& w = window(args);
        if (!prep.complete && (cmd == "config.reload" || (cmd == "session.overlay.open" && args.contains("image"))))
            return preprocess_file(w, cmd, request, args, target);
        if (cmd == "shellstead.attach") {
            if (clients.size() >= 128) return failure("too many attached clients");
            const auto id = uuid();
            clients[id] = {w.id, args.value("platform", ""), args.value("webengine", false)};
            return success({{"client", id}, {"window", w.id}, {"protocol", 1}});
        }
        if (cmd == "shellstead.detach") { clients.erase(target); return success(); }
        if (cmd == "shellstead.snapshot") {
            auto client = args.at("client").get<std::string>(); auto found = clients.find(client);
            if (found == clients.end() || found->second.window != w.id) return failure("viewer lease expired; attach again");
            found->second.seen = Clock::now();
            const bool opted_in = args.contains("sinceRevision");
            const auto since = args.value("sinceRevision", std::uint64_t{0});
            const bool metadata = !opted_in || since == 0 || since != revision || since != found->second.metadata_revision;
            Json payload = {{"revision", revision}, {"window", w.id}, {"frames", Json::array()}};
            if (opted_in) payload["metadataIncluded"] = metadata;
            if (metadata) {
                payload.update({{"activation", w.activation}, {"ui", w.ui}, {"geometry", w.geometry}, {"windowName", w.name},
                    {"selectedWindow", selected_window}, {"tree", tree(w)}, {"selected", w.selected},
                    {"quickVisible", quick_visible && quick_window == w.id}, {"quickPane", quick ? quick->id : ""},
                    {"dialogs", Json::array()}, {"windows", Json::array()}, {"notifications", Json::array()}});
                for (auto& win : windows) payload["windows"].push_back({{"id", win.id}, {"name", win.name}});
                for (auto& [id, j] : jobs) if (!j->done && j->kind != "overlay" && j->window == w.id)
                    payload["dialogs"].push_back({{"id", j->id}, {"kind", j->kind}, {"args", j->args}});
                for (const auto& notification : notifications) if (notification.at("window") == w.id) payload["notifications"].push_back(notification);
                found->second.metadata_revision = revision;
            }
            const auto frame_format = args.value("frameFormat", std::string("cells")) == "runs"
                ? PtySession::FrameFormat::Runs : PtySession::FrameFormat::Cells;
            auto frames = args.value("frames", Json::array());
            if (!frames.is_array() || frames.size() > 32) return failure("at most 32 surface frames per snapshot");
            std::vector<std::shared_ptr<Pane>> owners;
            std::vector<std::pair<std::shared_ptr<Pane>, std::uint64_t>> captures;
            for (auto& frame : frames) try {
                auto p = pane_id(frame.at("id")); owners.push_back(p);
                captures.emplace_back(p, frame.value("since", std::uint64_t{0}));
            } catch (const std::exception&) {}
            if (captures.empty()) return success(std::move(payload));
            // Metadata and pane membership belong to this admission revision.
            // VT frames are captured later; the response never republishes model
            // state, and a concurrent close waits for these strong owners.
            return operate(std::move(owners), "frame", [captures = std::move(captures), payload = std::move(payload), frame_format]() mutable {
                for (auto& [p, since] : captures) try {
                    auto data = p->terminal.frame(since, frame_format); data["id"] = p->id; payload["frames"].push_back(std::move(data));
                } catch (const std::exception&) {}
                return success(std::move(payload));
            });
        }
        if (cmd == "shellstead.answer") {
            auto j = job(target);
            if (j->kind != "pick" && j->kind != "ask") return failure("job is not a dialog");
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
        if (cmd == "tree") {
            auto hierarchy = tree(w); hierarchy["windows"] = Json::array();
            for (auto& win : windows) { auto node = tree(win); node["id"] = win.id; node["name"] = win.name;
                node["active"] = win.id == selected_window; hierarchy["windows"].push_back(std::move(node)); }
            hierarchy["window"] = w.id; return success({{"tree", hierarchy}});
        }
        if (cmd.starts_with("font.")) {
            const int prev = w.ui.at("fontSize");
            const int size = cmd == "font.reset" ? 14 : std::clamp(prev + (cmd == "font.inc" ? 1 : -1), 6, 72);
            w.ui.at("fontSize") = size;
            if (size != prev) { ++w.ui_generation; persisted_changed(); }
            else changed();
            return success({{"fontSize", size}});
        }
        auto apply_theme = [&](const Json& ui, Json response) {
            std::vector<std::shared_ptr<Pane>> owners;
            for (const auto& ws : w.workspaces) for (const auto& session : ws.sessions)
                for (const auto& pane : {session->primary, session->split, session->scratch}) if (pane) owners.push_back(pane);
            if (quick && quick_window == w.id) owners.push_back(quick);
            for (const auto& [id, job] : jobs) if (job->window == w.id && job->process) owners.push_back(job->process);
            auto reply = operate(owners, "theme", [owners, light = ui.at("theme") == "light", response = std::move(response)] {
                for (const auto& p : owners) p->terminal.set_theme(light);
                return response;
            }, false);
            const bool layout_ui_changed = w.ui.at("theme") != ui.at("theme") || w.ui.at("fontSize") != ui.at("fontSize");
            if (w.ui.at("theme") != ui.at("theme")) ++w.creation_generation;
            if (w.ui != ui) ++w.ui_generation;
            w.ui = ui;
            if (layout_ui_changed) persisted_changed(); else changed();
            return reply;
        };
        if (cmd == "theme.set") { auto ui = w.ui; ui["theme"] = args.at("name"); return apply_theme(ui, success({{"theme", ui.at("theme")}})); }
        if (cmd == "config.reload") {
            auto ui = w.ui; ui.update(prep.config); return apply_theme(ui, success({{"ui", ui}}));
        }
        if (cmd == "dashboard.control" || (cmd == "keymap.run" && args.at("action") == "dashboard")) {
            w.ui["dashboard"] = toggle(args, w.ui.at("dashboard")); changed(); return success({{"visible", w.ui.at("dashboard")}});
        }
        if (cmd == "keymap.run") {
            const auto action = args.at("action").get<std::string>(); args.erase("action");
            if (action == "new-session") cmd = "session.new";
            if (action == "split") cmd = "session.split";
            if (action == "split-horizontal") { cmd = "session.split"; args["axis"] = "horizontal"; }
            if (action == "focus-other") { cmd = "session.focus"; args["pane"] = "other"; }
            if (action == "scratch") cmd = "session.scratch";
            if (action == "quick") cmd = "quick";
        }
        if (cmd == "recent.open") {
            if (recent.empty()) return failure("no recently closed sessions");
            const auto id = args.value("id", recent.front().at("id").get<std::string>());
            auto it = std::find_if(recent.begin(), recent.end(), [&](const auto& item) { return item.at("id") == id; });
            if (it == recent.end()) return failure("recent session not found");
            auto saved = *it; bool run = args.value("runCommands", false);
            auto& destination = workspace(w, args.value("workspace", "active"));
            const auto parent_id = uuid(); saved["id"] = parent_id; saved["parent"] = "";
            Json launches = Json::array({saved});
            for (auto child : saved.value("companions", Json::array())) {
                child["id"] = uuid(); child["parent"] = parent_id; launches.push_back(std::move(child));
            }
            return launch_sessions(&w, &destination, std::move(launches), run, true, id);
        }
        if (cmd == "window.move" || cmd == "window.resize" || cmd == "window.fullscreen") {
#ifndef SHELLSTEAD_GUI_CONTROL
            return failure("window geometry is unavailable in this build");
#else
            if (cmd == "window.move" && !window_move_available(w.id)) return failure("window positioning is unavailable on Wayland");
            if (!has_gui(w.id)) return failure("window geometry requires an attached GUI");
            for (auto it = args.begin(); it != args.end(); ++it) if (it.key() != "window") w.geometry[it.key()] = it.value();
            changed(); return success({{"id", w.id}, {"geometry", w.geometry}});
#endif
        }
        if (cmd == "notify") {
            if (!has_gui(w.id)) return failure("desktop notifications require an attached GUI");
            Json notification = {{"id", uuid()}, {"window", w.id}, {"title", args.at("title")}, {"message", args.at("message")}};
            notifications.push_back(notification); while (notifications.size() > 64) notifications.pop_front();
            events.publish("notify", "", notification); changed(); return success({{"id", notification.at("id")}});
        }
        if (cmd == "window.rename") { w.name = plain_name(args, "name", "shellstead"); persisted_changed(); return success({{"id", w.id}}); }
        if (cmd == "session.close.batch") {
            std::vector<std::pair<std::string, std::shared_ptr<Session>>> targets;
            for (const auto& id : args.at("targets")) {
                std::shared_ptr<Session> found; std::string wid;
                for (auto& win : windows) for (auto& ws : win.workspaces) for (auto& item : ws.sessions)
                    if (item->id.starts_with(id.get<std::string>())) {
                        if (found) return failure("ambiguous session");
                        found = item;
                        wid = win.id;
                    }
                if (!found) return failure("session not found");
                targets.emplace_back(wid, found);
            }
            Json ids = Json::array(); std::set<std::string> closed;
            for (auto& [wid, item] : targets) if (closed.insert(item->id).second) {
                auto& win = window({{"window", wid}});
                bool present = false; for (const auto& ws : win.workspaces) for (const auto& candidate : ws.sessions) if (candidate == item) present = true;
                if (present) close_session(win, item);
                ids.push_back(item->id);
            }
            return success({{"ids", ids}});
        }
        if (cmd == "window.list") {
            Json list = Json::array();
            for (const auto& win : windows) {
                list.push_back({
                    {"id", win.id},
                    {"name", win.name},
                    {"workspaces", win.workspaces.size()},
                    {"selected", win.id == selected_window}
                });
            }
            return success({{"windows", std::move(list)}, {"selected", selected_window}});
        }
        if (cmd == "window.select") {
            auto win_target = w.id;
            auto it = std::find_if(windows.begin(), windows.end(), [&](const auto& win) { return win.id == win_target || win.id.starts_with(win_target); });
            if (it == windows.end()) return failure("window not found");
            const bool different = selected_window != it->id;
            selected_window = it->id; ++it->activation;
            if (different) persisted_changed(); else changed();
            return success({{"id", it->id}});
        }
        if (cmd == "window.close") {
            if (windows.size() <= 1) return failure("cannot close the last window");
            auto win_target = w.id;
            auto it = std::find_if(windows.begin(), windows.end(), [&](const auto& win) { return win.id == win_target || win.id.starts_with(win_target); });
            if (it == windows.end()) return failure("window not found");
            std::string closed_id = it->id;
            cancel_creations([&](const auto& creation) { return creation.window == closed_id; });
            for (auto& ws : it->workspaces) while (!ws.sessions.empty()) close_session(*it, ws.sessions.front());
            std::vector<std::shared_ptr<Job>> cancel_jobs;
            for (auto& [id, job] : jobs) if (!job->done && job->window == closed_id) cancel_jobs.push_back(job);
            for (auto& job : cancel_jobs) finish(job, {{"result", "cancelled"}, {"reason", "window-closed"}});
            if (quick_window == closed_id) { detaching(quick); if (quick) inboxes.erase(quick->id); quick.reset(); quick_window.clear(); quick_visible = false; }
            windows.erase(it);
            if (selected_window == closed_id) selected_window = windows.front().id;
            persisted_changed();
            return success({{"id", closed_id}});
        }
        if (cmd == "window.new") {
            return launch_sessions(nullptr, nullptr, Json::array({Json::object()}), true, false, {}, plain_name(args, "name", "shellstead"));
        }
        if (cmd == "workspace.list") {
            Json list = Json::array();
            for (const auto& ws : w.workspaces) {
                list.push_back({
                    {"id", ws.id},
                    {"name", ws.name},
                    {"sessions", ws.sessions.size()}
                });
            }
            return success({{"workspaces", std::move(list)}});
        }
        if (cmd == "workspace.select") {
            auto& ws = workspace(w, target);
            const auto prev_selected = w.selected;
            const auto prev_workspace = w.active_workspace;
            w.active_workspace = ws.id;
            if (!ws.sessions.empty()) {
                select(w, ws.sessions.front());
            } else {
                w.selected.clear();
                if (prev_selected != w.selected || prev_workspace != w.active_workspace) persisted_changed();
                else changed();
            }
            return success({{"id", ws.id}});
        }
        if (cmd == "workspace.rename") {
            auto& ws = workspace(w, target);
            ws.name = plain_name(args, "name", "workspace");
            persisted_changed();
            return success({{"id", ws.id}});
        }
        if (cmd == "workspace.close") {
            if (w.workspaces.size() <= 1) return failure("cannot close the last workspace in a window");
            const auto resolved_id = workspace(w, target).id;
            auto it = std::find_if(w.workspaces.begin(), w.workspaces.end(), [&](const auto& ws) { return ws.id == resolved_id; });
            if (it == w.workspaces.end()) return failure("workspace not found");
            std::string closed_id = it->id;
            cancel_creations([&](const auto& creation) { return creation.workspace == closed_id; });
            while (!it->sessions.empty()) close_session(w, it->sessions.front());
            w.workspaces.erase(it);
            if (w.active_workspace == closed_id) w.active_workspace = w.workspaces.front().id;
            if (w.selected.empty() || !std::any_of(w.workspaces.begin(), w.workspaces.end(), [&](const auto& ws) {
                return std::any_of(ws.sessions.begin(), ws.sessions.end(), [&](const auto& s) { return s->id == w.selected; });
            })) {
                w.selected.clear();
                for (const auto& ws : w.workspaces) if (!ws.sessions.empty()) { w.selected = ws.sessions.front()->id; break; }
            }
            persisted_changed();
            return success({{"id", closed_id}});
        }
        if (cmd == "workspace.move") {
            auto& ws = workspace(w, target); const auto id = ws.id;
            auto& destination = window({{"window", args.at("destinationWindow")}});
            if (destination.id == w.id) return success({{"id", id}});
            if (w.workspaces.size() <= 1) return failure("cannot move the last workspace");
            if (destination.workspaces.size() >= 32) return failure("workspace limit reached");
            cancel_creations([&](const auto& creation) { return creation.workspace == id; });
            const auto selected = w.selected;
            bool moving_selected = std::any_of(ws.sessions.begin(), ws.sessions.end(), [&](const auto& item) { return item->id == selected; });
            for (auto& [jid, job] : jobs) for (const auto& item : ws.sessions) if (job->session == item->id) job->window = destination.id;
            auto source_index = static_cast<std::ptrdiff_t>(&ws - w.workspaces.data());
            destination.workspaces.push_back(std::move(ws));
            w.workspaces.erase(w.workspaces.begin() + source_index);
            if (w.active_workspace == id) w.active_workspace = w.workspaces.front().id;
            if (moving_selected) { w.selected.clear(); if (!w.workspaces.front().sessions.empty()) select(w, w.workspaces.front().sessions.front()); }
            persisted_changed(); return success({{"id", id}, {"window", destination.id}});
        }
        if (cmd == "workspace.flag" || cmd == "workspace.tint" || cmd == "workspace.context" || cmd == "workspace.info" ||
            cmd == "workspace.collapse" || cmd == "workspace.expand" || cmd == "workspace.filter") {
            auto& ws = workspace(w, target);
            if (cmd == "workspace.flag") ws.flagged = args.at("value");
            if (cmd == "workspace.tint") ws.tint = args.value("color", "");
            if (cmd == "workspace.context") ws.context = persisted_text(args.at("text").get<std::string>(), "context");
            if (cmd == "workspace.info") ws.info = persisted_text(args.at("text").get<std::string>(), "info");
            if (cmd == "workspace.collapse" || cmd == "workspace.expand") ws.collapsed = cmd == "workspace.collapse";
            if (cmd == "workspace.filter") ws.filter = args.at("query");
            if (cmd == "workspace.filter") changed(); else persisted_changed();
            return success({{"id", ws.id}, {"value", ws.flagged}, {"color", ws.tint}});
        }
        if (cmd == "workspace.new") {
            if (w.workspaces.size() >= 32) return failure("workspace limit reached");
            w.workspaces.push_back({uuid(), plain_name(args, "name", "workspace"), {}, false, false, {}, {}, {}, {}});
            persisted_changed();
            return success({{"id", w.workspaces.back().id}});
        }
        if (cmd == "session.list") {
            Json list = Json::array();
            auto filter_ws = args.value("workspace", std::string{});
            for (const auto& ws : w.workspaces) {
                if (!filter_ws.empty() && ws.id != filter_ws && ws.name != filter_ws) continue;
                for (const auto& candidate : ws.sessions) {
                    list.push_back({
                        {"id", candidate->id},
                        {"name", candidate->name},
                        {"workspace", ws.id},
                        {"status", candidate->status},
                        {"active", candidate->id == w.selected}
                    });
                }
            }
            return success({{"sessions", std::move(list)}});
        }
        if (cmd == "session.new" || cmd == "session.companion.new") {
            std::string parent;
            auto ws_target = args.value("workspace", std::string("active"));
            if (cmd == "session.companion.new") {
                auto s = session(w, target); parent = s->parent.empty() ? s->id : s->parent;
                for (auto& ws : w.workspaces) for (auto& candidate : ws.sessions) if (candidate->id == parent) ws_target = ws.id;
                if (!args.contains("cwd")) args["cwd"] = s->cwd;
            }
            args["parent"] = parent;
            return launch_sessions(&w, &workspace(w, ws_target), Json::array({args}));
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
            auto j = std::make_shared<Job>(); j->kind = pick ? "pick" : "ask"; j->window = w.id; j->session = w.selected; j->args = args;
            jobs[j->id] = j; changed();
            if (args.value("block", false)) {
                j->waiting = true;
                return ControlReply(j->future, [this, id = j->id] { cancel(id, "client-disconnected"); });
            }
            return success({{"id", j->id}});
        }
        if (cmd == "quick") {
            const bool visible = toggle(args, quick_visible);
            if (!visible) {
                cancel_creations([&](const auto& creation) { return creation.role == "quick"; });
                quick_visible = false;
                changed(); return success();
            }
            if (quick) {
                auto p = quick;
                ControlReply reply{Json{}};
                try { reply = operate({p}, "theme", [p, light = w.ui.at("theme") == "light"] { p->terminal.set_theme(light); return success(); }, false); }
                catch (...) { throw; }
                quick_window = w.id; quick_visible = true; changed(); return reply;
            }
            if (stopping) return failure("process creation is stopping");
            for (const auto& [id, creation] : creations) {
                if (creation->role == "quick") return failure("quick terminal is already opening");
            }
            auto creation = std::make_shared<Creation>();
            creation->role = "quick";
            creation->window = w.id;
            creation->generation = w.creation_generation;
            creation->light = w.ui.at("theme") == "light";
            return submit_pane_creation(std::move(creation), uuid(), "quick", options.cwd, "",
                [this](Window& win, const std::shared_ptr<Session>&, const std::shared_ptr<Pane>& p, const Creation& info) -> PaneCommitResult {
                    if (quick) throw std::runtime_error("quick terminal already exists");
                    auto theme_reply = operate({p}, "theme", [p, light = info.light] {
                        p->terminal.set_theme(light); return success();
                    }, false);
                    quick = p;
                    quick_window = win.id;
                    quick_visible = true;
                    changed();
                    return {Json{}, std::move(theme_reply), nullptr};
                });
        }
        if (cmd == "quick.type" || cmd == "quick.text") {
            if (!quick) return failure("quick terminal has not been opened");
            auto p = quick;
            if (cmd == "quick.text") return operate({p}, "text", [p, all = args.value("all", false)] { return success({{"text", p->terminal.dump_text(all)}}); });
            auto text = args.at("text").get<std::string>(); std::replace(text.begin(), text.end(), '\n', '\r');
            return operate({p}, "input", [p, text = std::move(text)] { return p->terminal.write_input(text) ? success() : failure("quick terminal unavailable"); }, false);
        }
        if (cmd == "shellstead.input" || cmd == "shellstead.resize" || cmd == "shellstead.scroll" || cmd == "shellstead.key" || cmd == "shellstead.paste") {
            auto p = pane_id(target);
            if (cmd == "shellstead.resize") {
                const int cols = args.at("cols"), rows = args.at("rows");
                if (cols < 1 || rows < 1 || cols > 512 || rows > 256) return failure("render size must be at most 512x256");
                return operate({p}, "resize", [p, c = static_cast<std::uint16_t>(cols), r = static_cast<std::uint16_t>(rows)] {
                    p->terminal.resize(c, r); return success();
                }, false);
            }
            return operate({p}, "input", [p, cmd, args] {
                if (cmd == "shellstead.scroll") { p->terminal.scroll(args.value("rows", 0)); return success(); }
                if (cmd == "shellstead.key") return !p->exited && p->terminal.key_input(args) ? success() : failure("pane unavailable");
                if (cmd == "shellstead.paste") return !p->exited && p->terminal.paste_input(args.at("text")) ? success() : failure("pane unavailable");
                return !p->exited && p->terminal.write_input(args.at("text").get<std::string>()) ? success() : failure("pane unavailable");
            }, false);
        }
        auto s = session(w, target);
        if (cmd == "session.select" || cmd == "session.go") {
            select(w, s);
            if (cmd == "session.go") { auto p = pane(s, args); s->scratch_visible = p == s->scratch; s->split_focused = p == s->split;
                if (p == s->split) s->split_visible = true;
                events.publish("pane.focused", s->id, {{"pane", p->role}, {"paneID", p->id}}); }
            return success({{"id", s->id}});
        }
        if (cmd == "session.rename") { s->name = plain_name(args, "name", "shellstead"); persisted_changed(); return success({{"id", s->id}}); }
        if (cmd == "session.close") { close_session(w, s); return success({{"id", s->id}}); }
        if (cmd == "session.wait") {
            const auto desired = args.at("status").get<std::string>();
            const bool has_pane = args.contains("pane") || args.contains("paneID") || target.find(':') != std::string::npos;
            auto p = has_pane ? pane(s, args, target) : std::shared_ptr<Pane>{};
            const auto& current = p ? p->status : s->status;
            if (current == desired) return success({{"id", s->id}, {"status", desired}});
            if (waiters.size() >= 64) return failure("session waiter limit reached");
            auto waiter = std::make_shared<Waiter>(); waiter->session = s->id; waiter->status = desired;
            if (p) waiter->pane_id = p->id;
            if (args.contains("timeoutMs")) waiter->deadline = Clock::now() + std::chrono::milliseconds(args.at("timeoutMs").get<int>());
            waiters[waiter->id] = waiter;
            return ControlReply(waiter->future, [this, id = waiter->id] { cancel_waiter(id); });
        }
        if (cmd == "session.search") {
            auto p = pane(s, args, target);
            return operate({p}, "text", [p, sid = s->id, args] {
                std::istringstream stream(p->terminal.dump_text(true));
                auto query = args.at("query").get<std::string>(); const bool sensitive = args.value("caseSensitive", true);
                auto folded = [](std::string value) { for (char& ch : value) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch))); return value; };
                if (!sensitive) query = folded(query);
                std::string line; int number = 0; Json matches = Json::array(); const auto limit = args.value("limit", 100);
                while (std::getline(stream, line)) { ++number;
                    if ((sensitive ? line : folded(line)).find(query) != std::string::npos) matches.push_back({{"line", number}, {"text", line}});
                    if (matches.size() >= static_cast<std::size_t>(limit)) break;
                }
                return success({{"id", sid}, {"paneID", p->id}, {"matches", matches}});
            });
        }
        if (cmd == "session.move") {
            auto& destination = window({{"window", args.value("destinationWindow", w.id)}});
            auto& to = workspace(destination, args.at("workspace"));
            if (!s->parent.empty()) return failure("move the parent session with its companions");
            Workspace* from = nullptr;
            for (auto& ws : w.workspaces) for (auto& item : ws.sessions) if (item == s) from = &ws;
            if (from == &to) return success({{"id", s->id}});
            std::vector<std::shared_ptr<Session>> moving;
            for (auto& item : from->sessions) if (item == s || item->parent == s->id) moving.push_back(item);
            cancel_creations([&](const auto& creation) {
                return creation.parent == s->id || std::any_of(moving.begin(), moving.end(),
                    [&](const auto& item) { return item->id == creation.target_session; });
            });
            for (auto& item : moving) { to.sessions.push_back(item);
                for (auto& [id, job] : jobs) if (job->session == item->id) job->window = destination.id; }
            std::erase_if(from->sessions, [&](const auto& item) { return item == s || item->parent == s->id; });
            const bool moved_selected = std::any_of(moving.begin(), moving.end(), [&](const auto& item) { return item->id == w.selected; });
            if (moved_selected) {
                if (&w == &destination) w.active_workspace = to.id;
                else { w.selected.clear(); for (auto& ws : w.workspaces) if (!ws.sessions.empty()) { select(w, ws.sessions.front(), false); break; } }
            }
            persisted_changed(); return success({{"id", s->id}, {"workspace", to.id}, {"window", destination.id}});
        }
        if (cmd.starts_with("msg.")) {
            Json recipient = args; if (!recipient.contains("pane") && !recipient.contains("paneID")) recipient["pane"] = "left";
            auto p = pane(s, recipient, target); auto& inbox = inboxes[p->id];
            if (cmd == "msg.send") {
                std::size_t count = 0; for (const auto& [id, messages] : inboxes) count += messages.size();
                if (count >= 1024) return failure("message capacity reached; acknowledge messages before sending more");
                Json message = {{"id", uuid()}, {"session", s->id}, {"paneID", p->id}, {"text", args.at("text")},
                    {"fromSession", args.value("fromSession", "")}, {"fromPane", args.value("fromPane", "")}};
                inbox.push_back(message); events.publish("message", s->id, message); return success(message);
            }
            if (cmd == "msg.read") { Json messages = Json::array(); const int limit = args.value("limit", 100);
                for (const auto& message : inbox) { messages.push_back(message); if (messages.size() >= static_cast<std::size_t>(limit)) break; }
                Json reply = {{"messages", messages}, {"paneID", p->id}};
                if (args.value("ack", false)) {
                    if (!messages.empty()) inbox.erase(inbox.begin(), inbox.begin() + static_cast<std::ptrdiff_t>(messages.size()));
                    reply["acknowledged"] = messages.size();
                }
                return success(reply); }
            const auto ids = args.at("ids"); const auto before = inbox.size();
            std::erase_if(inbox, [&](const auto& message) { return std::find(ids.begin(), ids.end(), message.at("id")) != ids.end(); });
            return success({{"acknowledged", before - inbox.size()}});
        }
        if (cmd == "session.flag" || cmd == "session.tint" || cmd == "session.context" || cmd == "session.info") {
            if (cmd == "session.flag") s->flagged = args.at("value");
            if (cmd == "session.tint") s->tint = args.at("color");
            if (cmd == "session.context") s->context = persisted_text(args.at("text").get<std::string>(), "context");
            if (cmd == "session.info") s->info = persisted_text(args.at("text").get<std::string>(), "info");
            persisted_changed(); return success({{"id", s->id}});
        }
        if (cmd.starts_with("session.hud.")) {
            if (cmd == "session.hud.update" && !s->hud_open) return failure("HUD is not open");
            if (cmd == "session.hud.open" && s->hud_open) return failure("HUD is already open");
            s->hud_open = cmd != "session.hud.close"; if (s->hud_open) s->hud = args.at("text");
            changed(); return success({{"id", s->id}});
        }
        if (cmd == "session.status") {
            auto state = args.at("status").get<std::string>();
            if (state != "idle" && state != "active" && state != "blocked" && state != "completed") return failure("invalid status");
            auto color = args.value("color", std::string{});
            auto is_valid_hex = [](std::string_view c) {
                if (c.size() != 7 || c.front() != '#') return false;
                const auto hex = c.substr(1);
                return std::all_of(hex.begin(), hex.end(), [](unsigned char ch) {
                    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
                });
            };
            if (!color.empty() && !is_valid_hex(color)) return failure("invalid status color");
            auto p = (args.contains("pane") || args.contains("paneID") || target.find(':') != std::string::npos) ? pane(s, args, target) : s->primary;
            p->status = state; p->color = color;
            refresh_status(s, false); events.publish("status", s->id, {{"name", s->name}, {"status", state}, {"pane", p->role}, {"paneID", p->id}});
            check_waiters();
            changed(); return success({{"id", s->id}});
        }
        if (cmd == "session.split") {
            auto axis = args.value("axis", s->axis);
            if (axis != "vertical" && axis != "horizontal") return failure("axis must be vertical or horizontal");
            const bool visible = toggle(args, s->split_visible);
            if (!visible) cancel_creations([&](const auto& creation) { return creation.target_session == s->id && creation.role == "split"; });
            if (!visible || s->split) {
                s->split_visible = visible; s->axis = axis; s->split_focused = visible;
                events.publish("pane.split", s->id, {{"shown", visible}});
                auto focused = pane(s, Json::object()); events.publish("pane.focused", s->id, {{"pane", focused->role}, {"paneID", focused->id}});
                persisted_changed(); return success({{"id", s->id}});
            }
            if (stopping) return failure("process creation is stopping");
            for (const auto& [id, creation] : creations) {
                if (creation->target_session == s->id && creation->role == "split")
                    return failure("split pane is already opening");
            }
            auto creation = std::make_shared<Creation>();
            creation->target_session = s->id;
            for (const auto& ws : w.workspaces) for (const auto& item : ws.sessions)
                if (item == s) creation->workspace = ws.id;
            creation->role = "split";
            creation->window = w.id;
            creation->generation = w.creation_generation;
            creation->light = w.ui.at("theme") == "light";
            return submit_pane_creation(std::move(creation), s->id, "right", s->cwd, "",
                [this, axis](Window&, const std::shared_ptr<Session>& dest_s, const std::shared_ptr<Pane>& p, const Creation&) -> PaneCommitResult {
                    if (dest_s->split) throw std::runtime_error("split pane already exists");
                    dest_s->split = p;
                    dest_s->split_visible = true;
                    dest_s->axis = axis;
                    dest_s->split_focused = true;
                    events.publish("pane.split", dest_s->id, {{"shown", true}});
                    auto focused = pane(dest_s, Json::object());
                    events.publish("pane.focused", dest_s->id, {{"pane", focused->role}, {"paneID", focused->id}});
                    persisted_changed();
                    return {success({{"id", dest_s->id}}), std::nullopt, nullptr};
                });
        }
        if (cmd == "session.split.close") {
            cancel_creations([&](const auto& creation) {
                return creation.target_session == s->id && creation.role == "split";
            });
            if (s->overlays.contains("right")) finish(jobs.at(s->overlays.at("right")), {{"result", "cancelled"}, {"reason", "pane-closed"}});
            if (s->split) inboxes.erase(s->split->id);
            detaching(s->split); s->split.reset(); s->split_visible = s->split_focused = false; refresh_status(s); check_waiters();
            events.publish("pane.split", s->id, {{"shown", false}});
            auto focused = pane(s, Json::object()); events.publish("pane.focused", s->id, {{"pane", focused->role}, {"paneID", focused->id}});
            persisted_changed(); return success({{"id", s->id}});
        }
        if (cmd == "session.scratch") {
            bool visible = toggle(args, s->scratch_visible);
            if (!visible) cancel_creations([&](const auto& creation) { return creation.target_session == s->id && creation.role == "scratch"; });
            if (!visible || (s->scratch && !args.contains("command"))) {
                s->scratch_visible = visible; events.publish("pane.scratch", s->id, {{"shown", visible}});
                auto focused = pane(s, Json::object()); events.publish("pane.focused", s->id, {{"pane", focused->role}, {"paneID", focused->id}});
                changed(); return success({{"id", s->id}});
            }
            if (stopping) return failure("process creation is stopping");
            for (const auto& [id, creation] : creations) {
                if (creation->target_session == s->id && creation->role == "scratch")
                    return failure("scratch pane is already opening");
            }
            auto creation = std::make_shared<Creation>();
            creation->target_session = s->id;
            for (const auto& ws : w.workspaces) for (const auto& item : ws.sessions)
                if (item == s) creation->workspace = ws.id;
            creation->role = "scratch";
            creation->window = w.id;
            creation->generation = w.creation_generation;
            creation->light = w.ui.at("theme") == "light";
            const auto command = persisted_text(args.value("command", std::string{}), "command");
            return submit_pane_creation(std::move(creation), s->id, "scratch", s->cwd, command,
                [this](Window&, const std::shared_ptr<Session>& dest_s, const std::shared_ptr<Pane>& p, const Creation&) -> PaneCommitResult {
                    auto old_scratch = dest_s->scratch;
                    detaching(old_scratch);
                    if (old_scratch) inboxes.erase(old_scratch->id);
                    dest_s->scratch = p;
                    dest_s->scratch_visible = true;
                    refresh_status(dest_s);
                    check_waiters();
                    events.publish("pane.scratch", dest_s->id, {{"shown", true}});
                    auto focused = pane(dest_s, Json::object());
                    events.publish("pane.focused", dest_s->id, {{"pane", focused->role}, {"paneID", focused->id}});
                    persisted_changed();
                    return {success({{"id", dest_s->id}}), std::nullopt, std::move(old_scratch)};
                });
        }
        if (cmd == "session.focus") {
            const bool split_was_visible = s->split_visible;
            auto name = args.value("pane", std::string("other"));
            if (!args.contains("paneID") && name == "other") { s->scratch_visible = false; s->split_focused = !s->split_focused && s->split_visible; }
            else { auto p = pane(s, args); s->scratch_visible = p == s->scratch; s->split_focused = p == s->split;
                if (p == s->split) s->split_visible = true; }
            auto p = pane(s, Json::object()); events.publish("pane.focused", s->id, {{"pane", p->role}, {"paneID", p->id}});
            if (split_was_visible != s->split_visible) persisted_changed(); else changed();
            return success({{"id", s->id}});
        }
        if (cmd == "session.resize") { s->ratio = std::clamp(args.at("splitRatio").get<double>(), .05, .95); persisted_changed(); return success({{"id", s->id}, {"splitRatio", s->ratio}}); }
        if (cmd == "session.overlay.open") {
            check_job_capacity();
            const auto key = args.value("pane", std::string{});
            if (!key.empty() && key != "left" && key != "right") return failure("overlay pane must be left or right");
            if (key == "right" && !s->split) return failure("split pane does not exist");
            if (s->overlays.contains(key)) return failure("overlay already open");
            for (const auto& [id, creation] : creations)
                if (creation->role == "image" && creation->target_session == s->id && creation->parent == key)
                    return failure("overlay is already opening");
            auto j = std::make_shared<Job>(); j->kind = "overlay"; j->session = s->id; j->window = w.id; j->pane = key;
            j->percent = args.value("sizePercent", 100);
            if (j->percent < 1 || j->percent > 100 || (!key.empty() && args.contains("sizePercent"))) return failure("invalid overlay size");
            if (args.contains("command")) {
                if (stopping) return failure("process creation is stopping");
                for (const auto& [id, creation] : creations) {
                    if (creation->target_session == s->id && creation->role == "overlay" && creation->parent == key)
                        return failure("overlay is already opening");
                }
                auto creation = std::make_shared<Creation>();
                creation->target_session = s->id;
                for (const auto& ws : w.workspaces) for (const auto& item : ws.sessions)
                    if (item == s) creation->workspace = ws.id;
                creation->parent = key;
                creation->role = "overlay";
                creation->window = w.id;
                creation->generation = w.creation_generation;
                creation->light = w.ui.at("theme") == "light";
                creation->permit = retirement.reserve();
                creations.emplace(creation->id, creation);
                j->opening_process = true;
                jobs[j->id] = j; s->overlays[key] = j->id; changed();
                const auto command = args.at("command").get<std::string>();
                const auto cwd = args.value("cwd", s->cwd);
                const bool block = args.value("block", false);
                if (block) j->waiting = true;
                try {
                    auto future = creation_queue.submit([this, creation, j, sid = s->id, cwd, command] {
                        std::vector<std::shared_future<void>> retired;
                        std::shared_ptr<Pane> p;
                        Json response;
                        bool committed = false;
                        try {
                            {
                                std::scoped_lock lock(mutex);
                                if (stopping || creation->cancelled) throw std::runtime_error("process creation cancelled");
                            }
                            p = spawn_pane(sid, "overlay", cwd, command, creation->light, retired);
                            {
                                std::scoped_lock lock(mutex);
                                CreationCommitSample sample{*this};
                                if (stopping || creation->cancelled) throw std::runtime_error("process creation cancelled");
                                auto job_it = jobs.find(j->id);
                                if (job_it == jobs.end() || j->done || j->finishing) throw std::runtime_error("overlay job was cancelled");
                                Window* win = nullptr;
                                for (auto& item : windows) if (item.id == creation->window) win = &item;
                                if (!win || win->creation_generation != creation->generation) throw std::runtime_error("creation destination changed");
                                j->process = p;
                                j->opening_process = false;
                                changed();
                                committed = creation->committed = true;
                                creations.erase(creation->id);
                                response = success({{"id", sid}, {"jobID", j->id}, {"paneID", p->id}});
                            }
                        } catch (const std::exception& error) {
                            response = failure(error.what());
                            std::scoped_lock lock(mutex);
                            auto job_it = jobs.find(j->id);
                            if (job_it != jobs.end()) finish(j, {{"result", "cancelled"}, {"reason", error.what()}});
                        } catch (...) {
                            response = failure("process creation failed");
                            std::scoped_lock lock(mutex);
                            auto job_it = jobs.find(j->id);
                            if (job_it != jobs.end()) finish(j, {{"result", "cancelled"}, {"reason", "process creation failed"}});
                        }
                        p.reset();
                        if (!committed) {
                            for (auto& owner : retired) owner.wait();
                            std::scoped_lock lock(mutex); creations.erase(creation->id);
                        }
                        retirement.retire([permit = std::move(creation->permit)] {}, creation->completion);
                        return response;
                    });
                    if (block) {
                        return ControlReply(j->future, [this, creation, id = j->id] {
                            creation->cancelled = true;
                            cancel(id, "client-disconnected");
                        });
                    }
                    return ControlReply(std::move(future), [this, creation, id = j->id] {
                        creation->cancelled = true;
                        cancel(id, "client-disconnected");
                    });
                } catch (...) {
                    jobs.erase(j->id); s->overlays.erase(key);
                    creations.erase(creation->id);
                    retirement.retire([permit = std::move(creation->permit)] {}, creation->completion);
                    throw;
                }
            } else {
                if (args.contains("cwd")) return failure("invalid argument: cwd");
                if (args.value("block", false)) return failure("native content overlays do not have process completion; use nonblocking open and close");
                if (!has_gui(w.id)) return failure("native content overlays require an attached GUI");
                for (const auto* format : {"text", "markdown", "image", "html", "url"}) if (args.contains(format)) { j->format = format; j->content = args.at(format); }
                if (args.contains("file")) {
                    j->file = args.at("file"); j->format = args.value("format", "text"); j->args = args;
                    j->opening_file = std::make_shared<std::promise<Json>>();
                    if (!refresh_file(j)) return failure("overlay file reader capacity reached or stopping");
                }
                if (j->format == "image") {
                    j->content = prep.verified_image_path;
                }
                if (j->format == "html" || j->format == "url") {
                    if (!webengine_available(w.id)) {
                        return failure("HTML overlays are unavailable; install the shellstead-webengine plugin or attach a WebEngine-enabled GUI window");
                    }
                    if (j->format == "url" && !j->content.starts_with("https://") && !j->content.starts_with("http://")) return failure("URL overlay requires HTTP or HTTPS");
                }
                jobs[j->id] = j; s->overlays[key] = j->id; changed();
                if (j->opening_file)
                    return ControlReply(j->opening_file->get_future().share(), [this, id = j->id] { cancel(id, "client-disconnected"); });
                return success({{"id", s->id}, {"jobID", j->id}, {"paneID", ""}});
            }
        }
        if (cmd == "session.overlay.close") {
            auto key = args.value("pane", std::string{});
            cancel_creations([&](const auto& creation) {
                return creation.target_session == s->id && (creation.role == "overlay" || creation.role == "image") && creation.parent == key;
            });
            auto it = s->overlays.find(key);
            if (it != s->overlays.end()) finish(jobs.at(it->second), {{"result", "cancelled"}});
            return success({{"id", s->id}});
        }
        if (cmd == "session.reorder") {
            int new_index = args.at("index").get<int>();
            for (auto& ws : w.workspaces) {
                auto it = std::find_if(ws.sessions.begin(), ws.sessions.end(), [&](const auto& item) { return item->id == s->id; });
                if (it != ws.sessions.end()) {
                    if (new_index < 0 || std::cmp_greater_equal(new_index, ws.sessions.size())) return failure("index out of bounds");
                    auto session_ptr = std::move(*it);
                    ws.sessions.erase(it);
                    ws.sessions.insert(ws.sessions.begin() + new_index, std::move(session_ptr));
                    persisted_changed();
                    return success({{"id", s->id}, {"index", new_index}});
                }
            }
            return failure("session not in workspace");
        }
        if (cmd == "session.type" || cmd == "session.text") {
            auto p = pane(s, args, target);
            if (cmd == "session.text") {
                return operate({p}, "text", [p, sid = s->id, args] {
                    auto text = p->terminal.dump_text(args.value("all", false) || args.contains("lines"));
                    if (args.contains("lines")) {
                        int count = args.at("lines"); if (count < 1) return failure("lines must be positive");
                        auto end = text.size(); if (end && text.back() == '\n') --end;
                        auto start = end;
                        for (int i = 0; i < count && start > 0; ++i) { auto pos = text.rfind('\n', start - 1); if (pos == std::string::npos) { start = 0; break; } start = pos; }
                        if (start) text.erase(0, start + 1);
                    }
                    return success({{"id", sid}, {"pane", p->role}, {"paneID", p->id}, {"text", text}});
                });
            }
            auto text = args.at("text").get<std::string>(); std::replace(text.begin(), text.end(), '\n', '\r');
            auto reply = operate({p}, "input", [p, sid = s->id, text = std::move(text)] {
                if (p->exited || !p->terminal.write_input(text)) return failure("pane unavailable");
                return success({{"id", sid}, {"pane", p->role}});
            }, false);
            if (args.value("select", false)) select(w, s);
            return reply;
        }
        return failure("unsupported command: " + cmd);
    }
    void tick() {
        std::vector<std::function<void()>> cancellations;
        std::unique_lock lock(mutex);
        {
            ++tick_count;
            struct HoldSample {
                Impl* state = nullptr; Clock::time_point began = Clock::now();
                explicit HoldSample(Impl* s) noexcept : state(s) {}
                ~HoldSample() { state->tick_hold_max_ms = std::max(state->tick_hold_max_ms,
                    std::chrono::duration<double, std::milli>(Clock::now() - began).count()); }
                HoldSample(const HoldSample&) = delete;
                HoldSample& operator=(const HoldSample&) = delete;
                HoldSample(HoldSample&&) = delete;
                HoldSample& operator=(HoldSample&&) = delete;
            } sample{this};
            std::erase_if(clients, [](const auto& entry) { return Clock::now() - entry.second.seen > std::chrono::seconds(10); });
            apply_file_completions();
            complete_retired_jobs();
            advance_pending_requests(cancellations);
            std::vector<std::shared_ptr<Job>> ended;
            for (auto& [id, j] : jobs) if (!j->done && !j->finishing && ((j->process && j->process->exited) || ((j->kind != "overlay" || j->format != "command") && !has_gui(j->window)))) ended.push_back(j);
            for (auto& j : ended) {
                if (j->process) finish(j, {{"result", "exited"}, {"exitCode", j->process->code.load()}});
                else finish(j, {{"result", "cancelled"}, {"reason", "presentation-lost"}});
            }
            for (auto& [id, job] : jobs) if (!job->done && !job->finishing && !job->opening_file && !job->file.empty() &&
                job->args.value("follow", false) && Clock::now() - job->refreshed > std::chrono::milliseconds(250)) refresh_file(job);
            for (auto& w : windows) for (auto& ws : w.workspaces) for (auto& s : ws.sessions) {
                for (const auto& p : {s->primary, s->split, s->scratch}) if (p && p->exited && !p->reported) {
                    p->reported = true; changed();
                    if (p == s->primary) events.publish("session.closed", s->id, {{"name", s->name}});
                }
            }
            check_waiters();
            if (tree_dirty) { tree_dirty = false; events.publish("tree.changed", "", {{"revision", revision}}); }
            save_layout();
        }
        lock.unlock();
        for (auto& cancel : cancellations) cancel();
    }
};
MuxState::MuxState(MuxOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
MuxState::~MuxState() = default;
void MuxState::start() {
    try { impl_->start(); }
    catch (...) { impl_->retirement.drain(); throw; }
}
Json MuxState::shutdown() { return impl_->shutdown(); }
ControlReply MuxState::dispatch(const Json& request) { return impl_->dispatch(request); }
void MuxState::tick() { impl_->tick(); }
bool MuxState::should_stop() const { std::scoped_lock lock(impl_->mutex); return impl_->stopping; }
}
