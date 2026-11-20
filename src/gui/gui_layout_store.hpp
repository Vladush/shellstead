#pragma once

#include <QString>
#include <QVariantMap>
#include <string_view>

namespace shellstead {

QString default_gui_layout_path(std::string_view socket_path, std::string_view token_file = {});
QVariantMap sanitize_gui_layout(const QVariantMap& raw);
QVariantMap load_gui_layout(const QString& path);
bool save_gui_layout(const QString& path, const QVariantMap& state);

} // namespace shellstead
