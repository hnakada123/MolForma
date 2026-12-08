// SPDX-License-Identifier: GPL-2.0-or-later
#include "nwchem/nwchem_run.h"
#include "foundation/error.h"
#include "foundation/i18n.h"
#include "nwchem/execution_detail.h"
#include "nwchem/execution_environment.h"
#include "nwchem/history.h"
#include "nwchem/remote_run.h"
#include "nwchem/remote_supervisor.h"
#include "nwchem/run_process.h"
#include "nwchem/run_record.h"
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QThread>
#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

namespace mf {
using namespace execution_detail;
NwchemRun::NwchemRun(QObject *parent) : QObject(parent) {
#ifdef Q_OS_UNIX
    direct.process.setChildProcessModifier([] {
        if (::setsid() == -1)
            ::_exit(126);
    });
#endif
    direct.tickTimer.setInterval(250);
    direct.killTimer.setSingleShot(true);
    direct.killTimer.setInterval(2000);
    watched.pollTimer.setInterval(250);

    connect(&direct.killTimer, &QTimer::timeout, this, [this] { signalDirect(true); });
    connect(&direct.tickTimer, &QTimer::timeout, this, [this] {
        if (status != RunState::Stopping && current.timeoutSeconds &&
            elapsedSeconds() >= current.timeoutSeconds) {
            direct.timedOut = true;
            stop();
        }
        emit changed();
    });
    connect(&watched.pollTimer, &QTimer::timeout, this, [this] { pollSupervised(); });
    connect(&direct.process, &QProcess::started, this, [this] {
        direct.groupId = direct.process.processId();
        const auto identity = executionProcessIdentity(direct.groupId);
        for (auto it = identity.begin(); it != identity.end(); ++it)
            current.manifest[it.key()] = it.value();
        if (status == RunState::Stopping) {
            signalDirect(false);
            direct.killTimer.start();
        } else
            status = RunState::Running;
        record();
        emit changed();
    });
    connect(&direct.process, &QProcess::finished, this,
            [this](int code, QProcess::ExitStatus state) { finishDirect(code, state); });
    connect(&direct.process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            finishDirect(-1, QProcess::CrashExit, direct.process.errorString());
    });
}
NwchemRun::~NwchemRun() {
    shutdown();
}
qint64 NwchemRun::elapsedSeconds() const {
    if (!active())
        return duration;
    // A run that another session or supervisor started has its started_at in the record.
    if (const auto started = RunRecord(current.manifest).started(); started.isValid())
        return std::max<qint64>(0, started.secsTo(QDateTime::currentDateTimeUtc()));
    return direct.elapsed.isValid() ? direct.elapsed.elapsed() / 1000 : 0;
}
void NwchemRun::start(const Document &d, const QString &base) {
    if (active())
        fail(tr("計算は既に実行中です。"));
    // The Preferences as they are when the run begins: checked and saved with this one state of them.
    startPrepared(saveExecutionBundle(d, base, true, executionEnvironment()));
}
void NwchemRun::startPrepared(const ExecutionPlan &plan) {
    if (active())
        fail(tr("計算は既に実行中です。"));
    current = plan;
    status = RunState::Starting;
    detail.clear();
    direct.timedOut = false;
    direct.groupId = 0;
    watched.active = false;
    watched.supervisorPid = 0;
    watched.unreadable = 0;
    watched.resumed = 0;
    duration = 0;
    direct.elapsed.start();
    if (!supervisor.isEmpty()) {
        startSupervised();
        return;
    }
    startDirect();
}
void NwchemRun::startDirect() {
    // Only a supervisor copies a job to its destination and follows it there.
    if (remoteRun(current.manifest)) {
        record();
        finishDirect(-1, QProcess::CrashExit,
                     tr("リモート実行には、計算を見張るプロセスが必要です（MCPでは --mcp-keep-runs "
                        "で起動してください）。"));
        return;
    }
    auto environment = QProcessEnvironment::systemEnvironment();
    for (auto it = current.environment.begin(); it != current.environment.end(); ++it)
        environment.insert(it.key(), it.value());
    direct.process.setProgram(current.program);
    direct.process.setArguments(current.arguments);
    direct.process.setWorkingDirectory(current.directory);
    direct.process.setProcessEnvironment(environment);
    direct.process.setStandardInputFile(QProcess::nullDevice());
    direct.process.setStandardOutputFile(jobFile(current.directory, JobFile::output));
    direct.process.setStandardErrorFile(jobFile(current.directory, JobFile::errors));
    // Preserve started_at when launched by a supervisor that already stamped it.
    if (!RunRecord(current.manifest).started().isValid())
        current.manifest["started_at"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    record();
    direct.process.start();
    if (active())
        direct.tickTimer.start();
    emit changed();
}
void NwchemRun::signalDirect(bool force) {
    // A forked child still inherits the application's signal handlers until exec.
    // Defer graceful cancellation to started(); a hung startup can still be killed.
    if (!active() || (!force && direct.process.state() != QProcess::Running))
        return;
    signalGroup(direct.groupId, force);
    if (force)
        direct.process.kill();
    else
        direct.process.terminate();
}
void NwchemRun::startSupervised() {
    current.manifest["started_at"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    QFile::remove(stopRequest(current.directory));
    record();
    // The supervisor must not hold the streams of this process (an MCP client reads them).
    QProcess starter;
    starter.setProgram(supervisor);
    starter.setArguments({"--run-job", current.directory});
    starter.setWorkingDirectory(current.directory);
    starter.setStandardInputFile(QProcess::nullDevice());
    starter.setStandardOutputFile(QProcess::nullDevice());
    starter.setStandardErrorFile(QProcess::nullDevice());
    watched.supervisorPid = 0;
    if (!starter.startDetached(&watched.supervisorPid)) {
        finishDirect(-1, QProcess::CrashExit,
                     tr("計算を実行するプロセスを起動できません: %1").arg(supervisor));
        return;
    }
    watched.active = true;
    watched.unreadable = 0;
    watched.pollTimer.start();
    emit changed();
}
bool NwchemRun::attach(const QString &directory) {
    if (active())
        fail(tr("計算は既に実行中です。"));
    const auto job = QDir::cleanPath(QFileInfo(directory).absoluteFilePath());
    QJsonObject manifest;
    try {
        manifest = readRunRecord(job, RecordCheck::Json);
    } catch (const std::exception &) {
        return false;
    }
    const auto state = RunRecord(manifest).state();
    if (!RunRecord(manifest).hasFormat() || !runStateActive(state))
        return false;
    // A remote run whose supervisor ended (the computer restarted) gets another one, which looks at the
    // job there again.
    qint64 restarted = 0;
    if (!runSupervised(manifest) &&
        (!remoteRun(manifest) || supervisor.isEmpty() || !resumeRemoteRun(job, supervisor, &restarted)))
        return false;
    if (restarted)
        manifest.remove("supervisor");
    current = runRecordPlan(job, manifest);
    status = state;
    detail = RunRecord(manifest).error();
    direct.timedOut = false;
    direct.groupId = 0;
    watched.active = true;
    watched.supervisorPid = restarted;
    watched.unreadable = 0;
    watched.resumed = 0;
    duration = 0;
    watched.pollTimer.start();
    emit changed();
    return true;
}
void NwchemRun::pollSupervised() {
    QJsonObject manifest;
    try {
        manifest = readRunRecord(current.directory, RecordCheck::Json);
    } catch (const std::exception &) {
        manifest = {};
    }
    auto state = RunRecord(manifest).state();
    if (manifest.isEmpty() || state == RunState::Invalid) {
        // The record is replaced in one step, so this is no half-written file: the folder is gone.
        if (++watched.unreadable < 20)
            return;
        manifest = current.manifest;
        state = RunState::Interrupted;
        manifest["error"] = tr("実行記録を読めなくなりました。");
    }
    watched.unreadable = 0;
    // Before the supervisor has written its own identity, the process this object started stands
    // for it: a supervisor that ended at once left a record without any process.
    if (runStateActive(state) && !manifest.contains("supervisor") && watched.supervisorPid > 0 &&
        executionProcessGone(executionProcessIdentity(watched.supervisorPid)) &&
        !supervisorLockActive(current.directory)) {
        try {
            manifest = readRunRecord(current.directory, RecordCheck::Json);
            if (runStateActive(RunRecord(manifest).state()) && !manifest.contains("supervisor")) {
                manifest["supervisor"] = executionProcessIdentity(watched.supervisorPid);
                writeRunRecord(current.directory, manifest);
            }
        } catch (const std::exception &) {
        }
        state = RunRecord(manifest).state();
    }
    if (runStateActive(state) && remoteRun(manifest) && executionRunGone(manifest) &&
        !supervisorLockActive(current.directory)) {
        // The supervisor of a remote run ended (it was killed, the computer restarted) while the job may
        // go on there: another supervisor takes it up. After a few in a row, the history offers it.
        qint64 restarted = 0;
        if (!supervisor.isEmpty() && watched.resumed < 3 &&
            resumeRemoteRun(current.directory, supervisor, &restarted)) {
            ++watched.resumed;
            watched.supervisorPid = restarted;
            manifest.remove("supervisor");
            current.manifest = manifest;
            emit changed();
            return;
        }
        duration = elapsedSeconds();
        watched.pollTimer.stop();
        watched.active = false;
        current.manifest = manifest;
        status = RunState::Interrupted;
        detail = QT_TR_NOOP("リモートの計算を見張るプロセスが終了しました。「履歴」で再接続できます。");
        emit changed();
        return;
    }
    if (runStateActive(state) && !remoteRun(manifest) && executionRunGone(manifest) &&
        !supervisorLockActive(current.directory)) {
        // The supervisor ended without recording the end, and NWChem is not running either.
        // supervisor.lock is verified free (and acquired inside repairHistoryEntry) so we never race
        // with a supervisor writing its final run.json.
        try {
            repairHistoryEntry(current.directory);
        } catch (const std::exception &) {
        }
        try {
            manifest = readRunRecord(current.directory, RecordCheck::Json);
        } catch (const std::exception &) {
        }
        state = RunRecord(manifest).state();
        if (state == RunState::Invalid)
            state = RunState::Interrupted;
    }
    // The stop this object asked for shows before the supervisor has recorded it.
    const auto shown = status == RunState::Stopping && runStateActive(state) ? RunState::Stopping : state;
    current.manifest = manifest;
    status = shown;
    detail = RunRecord(manifest).error();
    if (!runStateActive(state)) {
        watched.pollTimer.stop();
        watched.active = false;
        duration = qint64(manifest["elapsed_seconds"].toDouble());
        QFile::remove(stopRequest(current.directory));
    }
    emit changed(); // Also for the time that passed.
}
void NwchemRun::stopSupervised() {
    // The supervisor finds the request when it next looks, even one that has only just been started.
    const auto reqPath = stopRequest(current.directory);
    bool asked = false;
    if (!QFileInfo(reqPath).isSymLink()) {
        QFile request(reqPath);
        asked = request.open(QIODevice::WriteOnly);
    }
    const auto keeper = current.manifest["supervisor"].toObject();
    const bool gone = keeper.isEmpty()
                          ? watched.supervisorPid > 0 &&
                                executionProcessGone(executionProcessIdentity(watched.supervisorPid))
                          : executionProcessGone(keeper);
    // No supervisor to ask: the processes it left are ended here.
    if (!asked || gone)
        signalGroup(current.manifest["pid"].toInteger(), true);
    emit changed();
}
void NwchemRun::stop() {
    if (status != RunState::Starting && status != RunState::Running)
        return;
    status = RunState::Stopping;
    if (watched.active) {
        stopSupervised();
        return;
    }
    signalDirect(false);
    direct.killTimer.start();
    record();
    emit changed();
}
void NwchemRun::release() {
    if (!watched.active)
        return;
    watched.pollTimer.stop();
    watched.active = false;
    status = RunState::Idle;
}
void NwchemRun::finishDirect(int code, QProcess::ExitStatus exitStatus, const QString &error) {
    if (!active())
        return;
    // Clean up surviving children in our private process group before allowing a new run.
    signalDirect(true);
    duration = elapsedSeconds();
    direct.groupId = 0;
    direct.tickTimer.stop();
    direct.killTimer.stop();
    status = direct.timedOut                                                       ? RunState::TimedOut
             : status == RunState::Stopping                                        ? RunState::Cancelled
             : !error.isEmpty() || exitStatus != QProcess::NormalExit || code != 0 ? RunState::Failed
                                                                                   : RunState::Finished;
    detail = error;
    recordRunEnd(current.manifest, current.directory,
                 {.state = status,
                  .exitCode = code,
                  .normalExit = exitStatus == QProcess::NormalExit,
                  .finished = QDateTime::currentDateTimeUtc(),
                  .elapsedSeconds = duration,
                  .error = error,
                  .launchError = error});
    record();
    emit changed();
}
void NwchemRun::record() {
    current.manifest["status"] = runStateKey(status);
    current.manifest["elapsed_seconds"] = elapsedSeconds();
    current.manifest["error"] = detail;
    try {
        writeRunRecord(current.directory, current.manifest);
    } catch (const std::exception &e) {
        detail = QString::fromUtf8(e.what());
    }
}
void NwchemRun::shutdown() {
    if (!active())
        return;
    stop();
    if (watched.active) {
        // The supervisor asks NWChem to end, then ends it after two seconds.
        QElapsedTimer waited;
        waited.start();
        while (watched.active && waited.elapsed() < 8000) {
            QThread::msleep(100);
            pollSupervised();
        }
        return;
    }
    if (!direct.process.waitForFinished(2000)) {
        signalDirect(true);
        direct.process.waitForFinished(2000);
    }
}
} // namespace mf
