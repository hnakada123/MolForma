// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/mcp_command_queue.h"
#include "foundation/error.h"
#include "mcp/json_schema.h"
#include "ui/mcp_ui_guard.h"
#include <QAbstractButton>
#include <QApplication>
#include <QCoreApplication>
#include <QDialog>
#include <QEventLoop>
#include <QJsonArray>
#include <QMessageBox>
#include <QPointer>
#include <QScopedValueRollback>
#include <QTextDocumentFragment>
#include <QTimer>
#include <QWidget>
#include <algorithm>

namespace mf {
using namespace mcp_detail;
namespace {
McpWorkKind workKindFor(const QString &tool, const QString &action) {
    if (tool == "chemistry" && action != "cancel")
        return McpWorkKind::Chemistry;
    if (tool == "calculation" && action == "start")
        return McpWorkKind::Calculation;
    if (tool == "results_action" && (action == "open_file" || action == "open_directory" ||
                                     action == "reload" || action == "combine_cubes"))
        return McpWorkKind::Results;
    if (tool == "history_action" && action == "scan")
        return McpWorkKind::History;
    return McpWorkKind::None;
}

QString workSection(McpWorkKind kind) {
    switch (kind) {
    case McpWorkKind::Chemistry:
        return "chemistryRunning";
    case McpWorkKind::Calculation:
        return "calculation";
    case McpWorkKind::Results:
        return "results";
    case McpWorkKind::History:
        return "history";
    case McpWorkKind::None:
        return {};
    }
    return {};
}

QString plainButtonText(const QAbstractButton *button) {
    return QString(button->text()).remove('&');
}
} // namespace

McpCommandQueue::McpCommandQueue(QWidget &window, McpWidgetRegistry &registry, const McpPolicy &policy,
                                 McpCommandCallbacks callbacks, QObject *parent)
    : QObject(parent), window(window), registry(registry), policy(policy), callbacks(std::move(callbacks)) {}

QJsonObject McpCommandQueue::enqueue(const QString &name, const QJsonObject &args) {
    int active = 0;
    for (const auto &entry : commands) {
        const auto s = entry.data["state"];
        active += (s == "queued" || s == "running");
    }
    if (active >= 16)
        fail("Too many pending UI commands. Finish dialogs or poll existing commands.");
    QJsonObject captured = args;
    if (args.contains("target")) {
        auto *object = registry.resolve(window, args["target"].toString(), true);
        if (const auto reason = blockedReason(object, name, policy); !reason.isEmpty())
            fail(reason);
        captured["target"] = registry.handle(object);
    }
    const auto id = "command-" + QString::number(++nextCommand);
    const auto base = callbacks.revision();
    const auto action = args["action"].toString();
    Entry entry;
    entry.data = QJsonObject{{"commandId", id}, {"tool", name}, {"state", "queued"}};
    if (args.contains("action"))
        entry.data["action"] = args["action"];
    entry.workKind = workKindFor(name, action);
    commands.insert(id, entry);
    commandOrder.append(id);
    // Never evict an in-flight command while a nested modal event loop is running.
    while (commandOrder.size() > 128) {
        auto it = std::find_if(commandOrder.begin(), commandOrder.end(), [&](const QString &key) {
            const auto s = commands[key].data["state"];
            return s == "done" || s == "failed" || s == "cancelled";
        });
        if (it == commandOrder.end())
            break;
        commands.remove(*it);
        commandOrder.erase(it);
    }
    QTimer::singleShot(0, this, [this, name, captured, id, base] {
        // tasks/cancel may have withdrawn the command before it ran.
        if (!commands.contains(id) || commands[id].data["state"] != "queued")
            return;
        commands[id].data["state"] = "running";
        const auto kind = commands[id].workKind;
        if (kind != McpWorkKind::None) {
            const quint64 gen = ++generations[size_t(kind)];
            commands[id].generation = gen;
            activeWorkCommand[size_t(kind)] = id;
        }
        try {
            if (base != callbacks.revision())
                fail("Document changed before the queued command ran; refresh and retry.");
            QJsonObject result;
            QScopedValueRollback<bool> executing(inExecute, true);
            callbacks.runInRemoteScope([&] { result = callbacks.execute(name, captured); });
            if (!commands.contains(id))
                return;
            auto &entry = commands[id];
            if (!entry.workError.isEmpty()) {
                entry.data["state"] = "failed";
                entry.data["error"] = entry.workError;
                entry.frozenTaskResult = QJsonObject{{"state", "failed"}, {"error", entry.workError}};
            } else {
                entry.data["result"] = result;
                entry.data["state"] = "done";
            }
        } catch (const std::exception &e) {
            if (!commands.contains(id))
                return;
            auto &entry = commands[id];
            entry.data["state"] = "failed";
            entry.data["error"] = QString::fromUtf8(e.what());
            entry.frozenTaskResult = QJsonObject{{"state", "failed"}, {"error", entry.data["error"]}};
        }
    });
    return commands[id].data;
}

QJsonObject McpCommandQueue::command(const QString &commandId) const {
    const auto it = commands.constFind(commandId);
    if (it == commands.constEnd())
        fail("Unknown or expired commandId.");
    return it.value().data;
}

// A task follows its command and then the background work it starts, correlated by a monotonic work
// generation so an older finished task never reverts to running or cancels a newer job.
std::optional<QJsonObject> McpCommandQueue::task(const QString &commandId) {
    auto it = commands.find(commandId);
    if (it == commands.end())
        return std::nullopt;
    auto &entry = it.value();
    if (entry.frozenTaskResult)
        return *entry.frozenTaskResult;
    const auto &command = entry.data;
    const auto state = command["state"].toString();
    const auto tool = command["tool"].toString();
    const auto action = command["action"].toString();
    if (state == "queued" || state == "running")
        return QJsonObject{{"state", state}, {"message", tool + " is " + state + " in the GUI."}};
    if (state == "cancelled") {
        entry.frozenTaskResult =
            QJsonObject{{"state", "cancelled"}, {"message", tool + " was cancelled before it ran."}};
        return *entry.frozenTaskResult;
    }
    if (state == "failed") {
        entry.frozenTaskResult = QJsonObject{{"state", "failed"}, {"error", command["error"]}};
        return *entry.frozenTaskResult;
    }
    const auto kind = entry.workKind;
    const bool currentGen = kind != McpWorkKind::None && entry.generation == generations[size_t(kind)];
    if (currentGen && callbacks.isBusy(kind))
        return QJsonObject{{"state", "running"},
                           {"message", tool + " " + action + " is running in the background."}};
    if (kind == McpWorkKind::Chemistry && !entry.workError.isEmpty()) {
        auto *modal = QApplication::activeModalWidget();
        if (modal && belongsTo(modal, &window) && !isProtectedObject(modal))
            return QJsonObject{
                {"state", "running"},
                {"message", tool + " " + action + " failed; waiting for dialog confirmation."}};
        entry.frozenTaskResult = QJsonObject{{"state", "failed"}, {"error", entry.workError}};
        return *entry.frozenTaskResult;
    }
    const auto app = callbacks.state();
    auto result = command;
    if (const auto section = workSection(kind); !section.isEmpty())
        result["app"] = QJsonObject{{section, app[section]}, {"status", app["status"]}};
    entry.frozenTaskResult = QJsonObject{{"state", "done"}, {"result", result}};
    return *entry.frozenTaskResult;
}

bool McpCommandQueue::cancel(const QString &commandId) {
    auto it = commands.find(commandId);
    if (it == commands.end())
        return false;
    auto &entry = it.value();
    if (entry.frozenTaskResult)
        return false;
    const auto state = entry.data["state"].toString();
    if (state == "queued") {
        entry.data["state"] = "cancelled";
        entry.frozenTaskResult =
            QJsonObject{{"state", "cancelled"},
                        {"message", entry.data["tool"].toString() + " was cancelled before it ran."}};
        return true;
    }
    // A GUI call that is still running, for example inside a dialog, cannot be interrupted.
    if (state != "done")
        return false;
    const auto kind = entry.workKind;
    if (kind == McpWorkKind::None || entry.generation != generations[size_t(kind)])
        return false;
    if (!callbacks.isBusy(kind))
        return false;
    bool cancelled = false;
    callbacks.runInRemoteScope([&] { cancelled = callbacks.cancelWork(kind); });
    return cancelled;
}

QJsonObject McpCommandQueue::prompt() {
    auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    if (!box || !belongsTo(box, &window) || !blockedReason(box, {}, policy).isEmpty())
        return {};
    QJsonArray choices;
    for (auto *button : box->buttons())
        choices.append(plainButtonText(button));
    QString message = box->windowTitle();
    for (const auto &text : {box->text(), box->informativeText()})
        if (!text.isEmpty())
            message += (message.isEmpty() ? "" : "\n") +
                       (box->textFormat() != Qt::PlainText && Qt::mightBeRichText(text)
                            ? QTextDocumentFragment::fromHtml(text).toPlainText()
                            : text);
    // Handles are never reused, so each dialog gets a key that is unique for the task's lifetime.
    return {{"key", "dialog-" + registry.handle(box)}, {"message", message}, {"choices", choices}};
}

void McpCommandQueue::answer(const QString &key, const QString &choice) {
    QPointer box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    if (!box || prompt()["key"] != key)
        return;
    // Click after this RPC returns, so the dialog's nested event loop does not run inside it.
    // Bind timer lifetime to this queue (never to box) so destroying the queue cancels the callback.
    QTimer::singleShot(0, this, [this, box, choice] {
        if (!box || !box->isVisible())
            return;
        callbacks.runInRemoteScope([&] {
            for (auto *button : box->buttons())
                if (!choice.isEmpty() && plainButtonText(button) == choice) {
                    button->click();
                    return;
                }
            if (choice.isEmpty() && box->escapeButton()) {
                box->escapeButton()->click();
                return;
            }
            if (choice.isEmpty())
                box->reject();
        });
    });
}

void McpCommandQueue::notifyExternalWorkStarted(McpWorkKind kind) {
    if (inExecute || kind == McpWorkKind::None)
        return;
    ++generations[size_t(kind)];
    activeWorkCommand[size_t(kind)].clear();
}

void McpCommandQueue::notifyChemistryFailed(const QString &error) {
    const auto &id = activeWorkCommand[size_t(McpWorkKind::Chemistry)];
    if (id.isEmpty() || !commands.contains(id))
        return;
    auto &entry = commands[id];
    if (entry.workKind == McpWorkKind::Chemistry &&
        entry.generation == generations[size_t(McpWorkKind::Chemistry)] && !entry.frozenTaskResult)
        entry.workError = error;
}

void McpCommandQueue::closeActiveModals() {
    for (int guard = 0; guard < 16; ++guard) {
        QPointer<QWidget> modal = QApplication::activeModalWidget();
        if (!modal || !belongsTo(modal, &window))
            break;
        if (auto *dialog = qobject_cast<QDialog *>(modal.data())) {
            dialog->reject();
            if (modal && dialog->isVisible())
                dialog->done(QDialog::Rejected);
        } else
            modal->close();
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 50);
    }
}

QJsonObject mcpCommandSchema() {
    return object({{"commandId", type("string")},
                   {"tool", type("string")},
                   {"action", type("string")},
                   {"state", choice({"queued", "running", "done", "failed", "cancelled"})},
                   {"error", type("string")}},
                  {"commandId", "tool", "state"});
}
} // namespace mf
