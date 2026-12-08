// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "mcp/server.h"
#include "ui/mcp_command_queue.h"
#include "ui/mcp_ui_introspection.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>

namespace mf {
class MainWindow;
// Native, in-process UI access composition adapter. Handles are scoped to this adapter, never addresses.
class McpGui : public QObject {
  public:
    explicit McpGui(MainWindow &window, McpPolicy policy = {});
    ~McpGui() override;
    McpEditor editor();
    QJsonArray tools() const;
    QJsonObject call(const QString &name, const QJsonObject &args);
    void closeActiveModals();

  private:
    MainWindow &window;
    McpPolicy policy;
    McpWidgetRegistry registry;
    McpCommandQueue queue;
    bool lastCalculationActive = false;
    QJsonObject state() const;
    QJsonObject results(const QJsonObject &args) const;
    QJsonObject execute(const QString &name, const QJsonObject &args);
};
} // namespace mf
