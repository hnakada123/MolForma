// SPDX-License-Identifier: GPL-2.0-or-later
#include "nwchem/run_process.h"
#include "nwchem/execution_detail.h"
#include "nwchem/run_record.h"
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLockFile>
#include <QSysInfo>
#ifdef Q_OS_UNIX
#include <cerrno>
#include <csignal>
#include <unistd.h>
#endif
#ifdef Q_OS_MACOS
#include <libproc.h>
#include <sys/sysctl.h>
#endif

namespace mf {
namespace {
#ifdef Q_OS_WIN
// Defined last in this file, away from the macros of windows.h.
bool windowsProcessRunning(qint64 pid);
quint64 windowsProcessCreation(qint64 pid);
void windowsTerminateTree(qint64 pid);
#endif
QString bootId() {
#ifdef Q_OS_LINUX
    QFile f("/proc/sys/kernel/random/boot_id");
    return f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.read(64)).trimmed() : QString();
#elif defined(Q_OS_MACOS)
    char buf[128]{};
    size_t len = sizeof(buf) - 1;
    return ::sysctlbyname("kern.bootsessionuuid", buf, &len, nullptr, 0) == 0
               ? QString::fromLatin1(buf).trimmed()
               : QString();
#else
    return {};
#endif
}
// Process start timestamp (Linux: jiffies from /proc/<pid>/stat; macOS: proc_pidinfo start time;
// Windows: 64-bit FILETIME creation timestamp), or empty if unavailable.
QString processStart(qint64 pid) {
    if (pid <= 0)
        return {};
#ifdef Q_OS_LINUX
    QFile f(QString("/proc/%1/stat").arg(pid));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    const auto stat = QString::fromLatin1(f.read(4096));
    return stat.mid(stat.lastIndexOf(')') + 2).split(' ').value(19);
#elif defined(Q_OS_MACOS)
    proc_bsdinfo info{};
    if (::proc_pidinfo(int(pid), PROC_PIDTBSDINFO, 0, &info, int(sizeof(info))) != int(sizeof(info)))
        return {};
    return QString("%1.%2").arg(info.pbi_start_tvsec).arg(info.pbi_start_tvusec, 6, 10, QChar('0'));
#elif defined(Q_OS_WIN)
    const auto created = windowsProcessCreation(pid);
    return created ? QString::number(created) : QString();
#else
    Q_UNUSED(pid);
    return {};
#endif
}
#ifdef Q_OS_LINUX
bool processZombie(qint64 pid) {
    QFile f(QString("/proc/%1/stat").arg(pid));
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const auto stat = QString::fromLatin1(f.read(4096));
    const auto state = stat.mid(stat.lastIndexOf(')') + 2).split(' ').value(0);
    return state == "Z" || state == "X" || state == "x";
}
#endif
} // namespace
namespace execution_detail {
// The file that asks the supervisor of a job to stop it.
QString stopRequest(const QString &directory) {
    return jobFile(directory, JobFile::stopRequest);
}
// Ends the process group of a run (Unix), or the whole tree of its first process (Windows).
void signalGroup(qint64 group, bool force) {
    if (group <= 0)
        return;
#ifdef Q_OS_UNIX
    ::kill(-pid_t(group), force ? SIGKILL : SIGTERM);
#elif defined(Q_OS_WIN)
    // No process groups and no signal a console program would heed: the forced stop ends the whole
    // tree (cmd, wsl.exe, mpiexec and NWChem), not only the program MolForma started.
    if (force)
        windowsTerminateTree(group);
#else
    Q_UNUSED(force);
#endif
}
bool supervisorLockActive(const QString &directory) {
    const auto lockPath = jobFile(directory, JobFile::supervisorLock);
    if (QFileInfo(lockPath).isSymLink())
        return true;
    QLockFile lock(lockPath);
    lock.setStaleLockTime(0);
    if (lock.tryLock(0))
        return false; // Acquired and released on return: no active supervisor.
    return lock.error() == QLockFile::LockFailedError;
}
} // namespace execution_detail
using namespace execution_detail;
bool runSupervised(const QJsonObject &manifest) {
    const auto supervisor = manifest["supervisor"].toObject();
    return supervisor["pid"].toInteger() > 0 &&
           supervisor["host"].toString() == QSysInfo::machineHostName() && !executionProcessGone(supervisor);
}
bool executionRunGone(const QJsonObject &manifest) {
    const auto supervisor = manifest["supervisor"].toObject();
    if (supervisor.isEmpty())
        return executionProcessGone(manifest);
    return executionProcessGone(supervisor) && (!manifest.contains("pid") || executionProcessGone(manifest));
}
bool requestRunStop(const QString &directory) {
    if (QFileInfo(jobFile(directory, JobFile::record)).isSymLink())
        return false;
    QJsonObject manifest;
    try {
        manifest = readRunRecord(directory, RecordCheck::Json);
    } catch (const std::exception &) {
        return false;
    }
    if (!runStateActive(RunRecord(manifest).state()) || !runSupervised(manifest))
        return false;
    const auto path = stopRequest(directory);
    if (QFileInfo(path).isSymLink())
        return false;
    QFile request(path);
    return request.open(QIODevice::WriteOnly);
}
QJsonObject executionProcessIdentity(qint64 pid) {
    QJsonObject identity{{"host", QSysInfo::machineHostName()}, {"pid", pid}};
    if (const auto boot = bootId(); !boot.isEmpty())
        identity["boot_id"] = boot;
    if (const auto start = processStart(pid); !start.isEmpty())
        identity["pid_start"] = start;
    return identity;
}
bool executionProcessGone(const QJsonObject &m) {
#ifdef Q_OS_UNIX
    if (m["host"].toString().isEmpty() || m["host"].toString() != QSysInfo::machineHostName())
        return false;
    const auto boot = bootId();
    if (!boot.isEmpty() && !m["boot_id"].toString().isEmpty() && m["boot_id"].toString() != boot)
        return true;
    const qint64 pid = m["pid"].toInteger();
    if (pid <= 0)
        return false;
    if (::kill(pid_t(pid), 0) == -1 && errno == ESRCH)
        return true;
#ifdef Q_OS_LINUX
    if (processZombie(pid))
        return true;
#endif
    const auto start = processStart(pid);
    return !start.isEmpty() && !m["pid_start"].toString().isEmpty() && start != m["pid_start"].toString();
#elif defined(Q_OS_WIN)
    if (m["host"].toString().isEmpty() || m["host"].toString() != QSysInfo::machineHostName())
        return false;
    const qint64 pid = m["pid"].toInteger();
    if (pid <= 0)
        return false;
    if (!windowsProcessRunning(pid))
        return true;
    const auto start = processStart(pid);
    return !start.isEmpty() && !m["pid_start"].toString().isEmpty() && start != m["pid_start"].toString();
#else
    Q_UNUSED(m);
    return false;
#endif
}
} // namespace mf
#ifdef Q_OS_WIN
#define NOMINMAX
#include <windows.h>

#include <tlhelp32.h> // After windows.h.
namespace mf {
namespace {
bool windowsProcessRunning(qint64 pid) {
    const auto handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!handle)
        return GetLastError() == ERROR_ACCESS_DENIED; // Exists, but belongs to someone else.
    DWORD code = 0;
    const bool running = GetExitCodeProcess(handle, &code) && code == STILL_ACTIVE;
    CloseHandle(handle);
    return running;
}
// Creation time of a process, or 0 when it cannot be opened.
quint64 windowsProcessCreation(qint64 pid) {
    if (pid <= 0)
        return 0;
    const auto handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!handle)
        return 0;
    FILETIME created{}, exited{}, kernel{}, user{};
    const bool ok = GetProcessTimes(handle, &created, &exited, &kernel, &user);
    CloseHandle(handle);
    return ok ? (quint64(created.dwHighDateTime) << 32) | created.dwLowDateTime : 0;
}
void windowsTerminateTree(qint64 pid) {
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return;
    QMultiHash<DWORD, DWORD> children;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (bool more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry))
        if (entry.th32ProcessID != entry.th32ParentProcessID)
            children.insert(entry.th32ParentProcessID, entry.th32ProcessID);
    CloseHandle(snapshot);
    // A parent id may have been recycled: only processes started after the run belong to its tree.
    const auto started = windowsProcessCreation(pid);
    QList<DWORD> tree{DWORD(pid)};
    for (qsizetype i = 0; i < tree.size(); ++i)
        for (const auto child : children.values(tree[i]))
            if (!tree.contains(child) && windowsProcessCreation(qint64(child)) >= started)
                tree << child;
    // Parents first, so that none of them starts a replacement for an ended child.
    for (const auto id : tree)
        if (const auto handle = OpenProcess(PROCESS_TERMINATE, FALSE, id)) {
            TerminateProcess(handle, 1);
            CloseHandle(handle);
        }
}
} // namespace
} // namespace mf
#endif
