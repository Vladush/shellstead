#include "bridge.hpp"
#include "shellstead/ipc.hpp"
#include <QJsonDocument>
#include <QJsonObject>

using shellstead::Json;
namespace {
QVariantMap variant(const Json& j) { return QJsonDocument::fromJson(QByteArray::fromStdString(j.dump())).object().toVariantMap(); }
Json json(const QVariantMap& value) { return Json::parse(QJsonDocument(QJsonObject::fromVariantMap(value)).toJson().toStdString()); }
}
Bridge::Bridge(std::string endpoint, std::string token, std::string window, QObject* parent)
    : QObject(parent), endpoint_(std::move(endpoint)), token_(std::move(token)), window_(std::move(window)),
      worker_([this](std::stop_token stop) { loop(stop); }) {}
Bridge::~Bridge() { worker_.request_stop(); if (worker_.joinable()) worker_.join(); }
void Bridge::command(const QString& name, const QVariantMap& args, const QString& target) {
    std::unique_lock lock(mutex_);
    if (commands_.size() >= 256) { lock.unlock(); failure("Input queue is full"); return; }
    commands_.push_back({{"cmd", name.toStdString()}, {"target", target.toStdString()}, {"args", json(args)}});
}
void Bridge::answer(const QString& id, const QString& choice, const QString& text, bool cancel) {
    command("agterm-x.answer", {{"id", choice}, {"text", text}, {"cancel", cancel}}, id);
}
void Bridge::toggleQuick() { command("quick", {{"mode", "toggle"}}); }
void Bridge::addSurface(const QString& id) { if (!id.isEmpty()) { std::lock_guard lock(mutex_); ++surfaces_[id.toStdString()]; } }
void Bridge::removeSurface(const QString& id) {
    std::lock_guard lock(mutex_); auto found = surfaces_.find(id.toStdString());
    if (found != surfaces_.end() && --found->second == 0) surfaces_.erase(found);
}
void Bridge::failure(const QString& message) { error_ = message; emit connectionChanged(); }
void Bridge::loop(std::stop_token stop) {
    std::string client;
    std::map<std::string, std::uint64_t> revisions;
    auto send = [&](Json request) {
        if (!request.contains("args")) request["args"] = Json::object();
        if (!window_.empty()) request["args"]["window"] = window_;
        if (!token_.empty()) request["token"] = token_;
        auto result = Json::parse(shellstead::rpc(endpoint_, request));
        if (!result.value("ok", false)) throw std::runtime_error(result.value("error", "request failed"));
        return result;
    };
    while (!stop.stop_requested()) {
        const auto began = std::chrono::steady_clock::now();
        try {
            if (client.empty()) {
                auto attached = send({{"cmd", "agterm-x.attach"}}).at("result");
                client = attached.at("client"); window_ = attached.at("window"); revisions.clear();
            }
            std::deque<Json> commands; std::vector<std::string> surfaces;
            { std::lock_guard lock(mutex_); commands.swap(commands_); for (auto& [id, count] : surfaces_) surfaces.push_back(id); }
            for (auto& request : commands) {
                auto name = QString::fromStdString(request.at("cmd"));
                if (request.at("cmd") == "agterm-x.answer") request["args"]["client"] = client;
                try {
                    auto response = variant(send(request));
                    QMetaObject::invokeMethod(this, [this, name, response] { emit commandFinished(name, response); }, Qt::QueuedConnection);
                } catch (const std::exception& error) {
                    const auto message = QString::fromUtf8(error.what());
                    QMetaObject::invokeMethod(this, [this, message] { failure(message); }, Qt::QueuedConnection);
                }
            }
            std::erase_if(revisions, [&](const auto& entry) { return std::find(surfaces.begin(), surfaces.end(), entry.first) == surfaces.end(); });
            Json frames = Json::array();
            for (auto& id : surfaces) { if (frames.size() == 32) break; frames.push_back({{"id", id}, {"since", revisions[id]}}); }
            auto response = send({{"cmd", "agterm-x.snapshot"}, {"args", {{"client", client}, {"frames", frames}}}}).at("result");
            for (auto& frame : response.at("frames")) revisions[frame.at("id")] = frame.at("revision");
            QMetaObject::invokeMethod(this, [this, response = std::move(response)]() mutable { apply(std::move(response)); }, Qt::QueuedConnection);
        } catch (const std::exception& error) {
            client.clear(); const auto message = QString::fromUtf8(error.what());
            QMetaObject::invokeMethod(this, [this, message] { connected_ = false; stateRevision_ = 0; failure(message); }, Qt::QueuedConnection);
            for (int i = 0; i < 20 && !stop.stop_requested(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        // 120 Hz capture target; presentation remains synchronized to the display refresh rate.
        std::this_thread::sleep_until(began + std::chrono::microseconds(8333));
    }
    if (!client.empty()) { try { send({{"cmd", "agterm-x.detach"}, {"target", client}}); } catch (...) {} }
}
void Bridge::apply(Json data) {
    if (!connected_) { connected_ = true; error_.clear(); emit connectionChanged(); }
    if (data.at("revision").get<std::uint64_t>() != stateRevision_) {
        stateRevision_ = data.at("revision"); const auto value = variant(data);
        workspaces_ = value.value("tree").toMap().value("workspaces").toList();
        dialogs_ = value.value("dialogs").toList(); quickPane_ = value.value("quickPane").toString(); quickVisible_ = value.value("quickVisible").toBool();
        selected_.clear(); dashboard_.clear();
        for (auto& space : workspaces_) for (auto& session : space.toMap().value("sessions").toList()) {
            auto node = session.toMap();
            if (dashboard_.size() < 9) dashboard_.push_back(node);
            if (node.value("active").toBool()) selected_ = node;
            for (auto& companion : node.value("companions").toList()) if (companion.toMap().value("active").toBool()) selected_ = companion.toMap();
        }
        emit stateChanged();
    }
    for (auto& frame : data.at("frames")) {
        const auto id = QString::fromStdString(frame.at("id")); auto delta = variant(frame);
        auto full = cache_.value(id); auto lines = full.value("lines").toList();
        const int rows = delta.value("rows").toInt();
        if (delta.value("full").toBool() || lines.size() != rows) { lines.clear(); for (int y = 0; y < rows; ++y) lines.append(QVariantMap{{"y", y}, {"cells", QVariantList{}}}); }
        for (auto& line : delta.value("lines").toList()) { auto y = line.toMap().value("y").toInt(); if (y >= 0 && y < lines.size()) lines[y] = line; }
        full = delta; full["lines"] = lines; full["full"] = true; cache_[id] = std::move(full);
        emit frameReceived(id, delta);
    }
}
