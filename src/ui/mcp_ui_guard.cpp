// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/mcp_ui_guard.h"
#include "foundation/error.h"
#include "mcp/tools.h"
#include "nwchem/nwchem_execution.h"
#include <QAction>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QObject>
#include <QPlainTextEdit>
#include <QSaveFile>
#include <QTextEdit>

namespace mf {
bool belongsTo(const QObject *object, const QObject *root) {
    for (auto *p = object; p; p = p->parent())
        if (p == root)
            return true;
    return false;
}

bool isProtectedObject(const QObject *object) {
    for (auto *o = object; o; o = o->parent())
        if (o->property("mcpProtected").toBool())
            return true;
    return false;
}

QString blockedReason(const QObject *object, const QString &tool, const McpPolicy &policy) {
    for (auto *o = object; o; o = o->parent()) {
        if (o->property("mcpProtected").toBool())
            return "This dialog must be answered by the user in MolForma; MCP cannot operate it.";
        if (!policy.allowExecutionSettings && o->property("mcpExecutionSetting").toBool())
            return "The NWChem executable, launcher and environment are set by the user in MolForma and "
                   "cannot be changed over MCP (start the server with --mcp-allow-execution-settings to "
                   "permit it).";
        if (policy.restricted()) {
            if (o->property("mcpPath").toBool()) {
                if (qobject_cast<const QPlainTextEdit *>(o) || qobject_cast<const QTextEdit *>(o))
                    return "With --mcp-allow-dir, this job is outside the allowed directories and cannot be "
                           "edited over MCP.";
                if (qobject_cast<const QAction *>(o) && o->objectName().isEmpty())
                    return "With --mcp-allow-dir, open files with open_file or ui_file_dialog using an "
                           "allowed path.";
                return "With --mcp-allow-dir, choose this location with history_action scan and a path.";
            }
            if (tool != "ui_file_dialog" && qobject_cast<const QFileDialog *>(o))
                return "With --mcp-allow-dir, answer file dialogs with ui_file_dialog so the path is "
                       "checked.";
        }
    }
    return {};
}

void checkGuiToolPaths(const QString &name, const QJsonObject &args, const McpPolicy &policy) {
    if (!policy.restricted())
        return;
    // Cancelling a file dialog never opens or writes any path.
    if (name == "ui_file_dialog" && !args["accept"].toBool())
        return;
    if (name == "results_action" && args["action"] == "combine_cubes") {
        if (args.contains("terms"))
            for (const auto &term : cubeTerms(args["terms"]))
                policy.checkPath(term.path);
    }
    if (args.contains("path") && (name == "ui_file_dialog" || name == "capture_screenshot" ||
                                  name == "results_action" || name == "history_action"))
        policy.checkPath(args["path"].toString());
}

void writeGuiOutput(const QString &path, const QByteArray &bytes, bool overwrite) {
    if (path.trimmed().isEmpty())
        fail("Specify a file path.");
    const QString resolved = absolutePath(path, QDir::currentPath());
    if (overwrite) {
        QSaveFile file(resolved);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
            fail(file.errorString());
    } else {
        QFile file(resolved);
        if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            fail(file.errorString());
        if (file.write(bytes) != bytes.size() || !file.flush()) {
            const auto error = file.errorString();
            file.remove();
            fail(error);
        }
    }
}
} // namespace mf
