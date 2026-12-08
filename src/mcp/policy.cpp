// SPDX-License-Identifier: GPL-2.0-or-later
#include "mcp/policy.h"
#include "nwchem/nwchem_advanced.h"
#include "nwchem/nwchem_execution.h"
#include <QDir>
#include <QFileInfo>

namespace mf {
namespace {
bool isAbsoluteOrHomePath(const QString &value) {
    return QDir::isAbsolutePath(value) || value == "~" || value.startsWith("~/") || value.startsWith("~\\");
}
// Missing trailing components are kept, so a file that is about to be written resolves too.
QString resolvedPath(const QString &path, const QString &base) {
    if (path.trimmed().isEmpty())
        fail("Specify a path.");
    // ".." after a symbolic link leads to the parent of the link's target, not of the link: removed as
    // text, it would make the checked path differ from the one the file system opens.
    if (QDir::fromNativeSeparators(path).split('/').contains(".."))
        fail("Paths containing \"..\" are refused while --mcp-allow-dir restricts MCP paths: " + path);
    // Expand "~" exactly as execution does, so the checked path is the one that is used.
    QString current = absolutePath(path, base.isEmpty() ? QDir::currentPath() : base);
    QStringList missing;
    for (;;) {
        const QFileInfo info(current);
        if (info.exists())
            break;
        if (info.isSymLink())
            fail("Symbolic link without a target: " + current);
        const auto parent = info.absolutePath();
        if (parent == current)
            break;
        missing.prepend(info.fileName());
        current = parent;
    }
    auto resolved = QFileInfo(current).canonicalFilePath();
    if (resolved.isEmpty())
        resolved = current;
    for (const auto &part : missing)
        resolved += '/' + part;
    return QDir::cleanPath(resolved);
}
} // namespace
QJsonObject protectedExecution(const Document &document) {
    const auto s = executionSettings(document);
    const auto n = nwchemSettings(document);
    return {{"executable", s["executable"]},   {"launcher", s["launcher"]},
            {"environment", s["environment"]}, {"remote", s["remote"]},
            {"extra_input", n["extra_input"]}, {"extra_tasks", n["extra_tasks"]}};
}
bool isProtectedExecutionKey(const QString &key) {
    return key == "executable" || key == "launcher" || key == "environment" || key == "remote";
}
bool isProtectedNwchemKey(const QString &key) {
    return key == "extra_input" || key == "extra_tasks";
}
void McpPolicy::allowDirectory(const QString &path) {
    const QFileInfo info(path);
    if (!info.isDir())
        fail("Allowed MCP directory does not exist: " + path);
    const auto canonical = info.canonicalFilePath();
    if (canonical.isEmpty())
        fail("Allowed MCP directory cannot be resolved: " + path);
    directories.append(canonical);
}
void McpPolicy::checkPath(const QString &path, const QString &base) const {
    if (!restricted())
        return;
    const auto resolved = resolvedPath(path, base);
    for (const auto &root : directories)
        if (resolved == root || resolved.startsWith(root.endsWith('/') ? root : root + '/'))
            return;
    fail("Path is outside the directories allowed for MCP (--mcp-allow-dir): " + resolved);
}
void McpPolicy::checkRun(const Document &document, const QString &base) const {
    if (!restricted())
        return;
    const auto s = executionSettings(document);
    checkPath(s["job_root"].toString(), base);
    const auto reference = s["reference_directory"].toString();
    if (!reference.isEmpty())
        checkPath(reference, base);
    const auto advanced = nwchemAdvanced(document);
    const auto input = advanced["vectors_input"].toString();
    if (advanced["vectors_guess"] == "file" && !input.isEmpty())
        checkPath(input, reference.isEmpty() ? base : absolutePath(reference, base));
    // The job a restart copies its database from.
    if (const auto job = nwchemRestart(nwchemSettings(document)).job; !job.isEmpty())
        checkPath(job);
    // Relative locations stay inside the job folder, which is under job_root; absolute and ~ paths escape.
    for (const auto *key : {"scratch_dir", "permanent_dir", "vectors_output"})
        if (const auto value = advanced[key].toString(); isAbsoluteOrHomePath(value))
            checkPath(value, base);
}
QJsonObject McpPolicy::toJson() const {
    return {{"allowExecutionSettings", allowExecutionSettings},
            {"keepRuns", keepRuns},
            {"allowedDirectories",
             restricted() ? QJsonValue(QJsonArray::fromStringList(directories)) : QJsonValue()}};
}
} // namespace mf
