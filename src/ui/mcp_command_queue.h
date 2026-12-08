// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "mcp/policy.h"
#include "ui/mcp_ui_introspection.h"
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>
#include <array>
#include <functional>
#include <optional>
class QWidget;
namespace mf {
enum class McpWorkKind { None = 0, Chemistry, Calculation, Results, History };

struct McpCommandCallbacks {
    std::function<quint64()> revision;
    std::function<QJsonObject()> state;
    std::function<void(const std::function<void()> &)> runInRemoteScope;
    std::function<QJsonObject(const QString &name, const QJsonObject &args)> execute;
    std::function<bool(McpWorkKind)> isBusy;
    std::function<bool(McpWorkKind)> cancelWork;
};

// Queued GUI command execution, MCP Task generation-correlated polling/cancellation, modal prompt
// elicitation and clean EOF modal unwinding.
class McpCommandQueue : public QObject {
    Q_OBJECT
  public:
    McpCommandQueue(QWidget &window, McpWidgetRegistry &registry, const McpPolicy &policy,
                    McpCommandCallbacks callbacks, QObject *parent = nullptr);
    QJsonObject enqueue(const QString &name, const QJsonObject &args);
    QJsonObject command(const QString &commandId) const;
    std::optional<QJsonObject> task(const QString &commandId);
    bool cancel(const QString &commandId);
    QJsonObject prompt();
    void answer(const QString &key, const QString &choice);
    void notifyExternalWorkStarted(McpWorkKind kind);
    void notifyChemistryFailed(const QString &error);
    void closeActiveModals();

  private:
    struct Entry {
        QJsonObject data;
        McpWorkKind workKind = McpWorkKind::None;
        quint64 generation = 0;
        QString workError;
        std::optional<QJsonObject> frozenTaskResult;
    };
    QWidget &window;
    McpWidgetRegistry &registry;
    const McpPolicy &policy;
    McpCommandCallbacks callbacks;
    QMap<QString, Entry> commands;
    QStringList commandOrder;
    quint64 nextCommand = 0;
    std::array<quint64, 5> generations{};
    std::array<QString, 5> activeWorkCommand{};
    bool inExecute = false;
};

QJsonObject mcpCommandSchema();
} // namespace mf
