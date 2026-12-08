// SPDX-License-Identifier: GPL-2.0-or-later
#include "nwchem/remote_supervisor.h"
#include "foundation/files.h"
#include "foundation/i18n.h"
#include "nwchem/execution_detail.h"
#include "nwchem/execution_environment.h"
#include "nwchem/remote_host.h"
#include "nwchem/remote_run.h"
#include "nwchem/remote_scheduler.h"
#include "nwchem/remote_shell.h"
#include "nwchem/run_process.h"
#include "nwchem/run_record.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonArray>
#include <QLockFile>
#include <QProcess>
#include <QRegularExpression>
#include <QSysInfo>
#include <QTimer>
#include <functional>
#include <memory>
#ifdef Q_OS_UNIX
#include <csignal>
#endif

namespace mf {
using namespace execution_detail;
namespace {
// Files of a job folder that stay on this computer: the record, the project, the user's note and what
// asks the supervisor to stop. The output and errors come back from the destination.
const QStringList localFiles{JobFile::record,         JobFile::project, JobFile::memo,   JobFile::stopRequest,
                             JobFile::supervisorLock, JobFile::output,  JobFile::errors, ".retrieved"};
// What the copy that comes back does not replace: the record and inputs of this computer.
const QStringList keptFiles{JobFile::record,         JobFile::project, JobFile::memo,  JobFile::stopRequest,
                            JobFile::supervisorLock, JobFile::input,   JobFile::script};
#ifdef Q_OS_UNIX
volatile std::sig_atomic_t remoteSignalled = 0;
void remoteSignal(int) {
    remoteSignalled = 1;
}
#else
constexpr int remoteSignalled = 0;
#endif

// At most this much of the output comes with one look; the rest comes back with the job folder.
constexpr qint64 logChunk = 4 * 1024 * 1024;

bool replaceRetrievedEntry(const QFileInfo &source, const QString &destination) {
    const QFileInfo existing(destination);
    if (existing.isDir() && !existing.isSymLink()) {
        if (!QDir(destination).removeRecursively())
            return false;
    } else if (existing.exists() || existing.isSymLink())
        QFile::remove(destination);
    if (QDir().rename(source.absoluteFilePath(), destination))
        return true;
    // Fallback for regular files that cannot be unlinked/renamed (e.g. open on Windows or cross-volume).
    if (!source.isFile() || source.isSymLink())
        return false;
    QFile in(source.absoluteFilePath()), out(destination);
    if (!in.open(QIODevice::ReadOnly) || !out.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    char buffer[65536];
    for (;;) {
        const qint64 n = in.read(buffer, sizeof buffer);
        if (n < 0)
            return false;
        if (n == 0)
            break;
        if (out.write(buffer, n) != n)
            return false;
    }
    return in.error() == QFile::NoError && out.flush() && out.error() == QFile::NoError;
}

// Event-driven state machine supervising one remote run (no blocking msleep loops).
class RemoteSupervisor {
  public:
    RemoteSupervisor(QString job, QJsonObject record, const ExecutionEnvironment &environment)
        : directory(std::move(job)), manifest(std::move(record)) {
        connection.host = RemoteHost::fromJson(remote()["host"].toObject());
        registered = environment.remote(connection.host.name);
        adapter = schedulerAdapter(connection.host.scheduler);
    }
    int exec();

  private:
    QString directory;
    QJsonObject manifest;
    Connection connection;
    std::optional<RemoteHost> registered;
    std::unique_ptr<SchedulerAdapter> adapter;
    RunState status = RunState::Starting;
    bool cancelSent = false, timedOut = false;
    int unwritable = 0, cancelFailures = 0, unconfirmed = 0;

    // Event loop and async command state.
    QEventLoop loop;
    QTimer watchTimer, waitTimer, cmdTimeout;
    std::unique_ptr<QProcess> activeProcess;
    Reply activeReply;
    bool cmdRunning = false, cmdCancellable = false, cmdCompleted = false;
    bool waitWatchesStop = true;
    std::function<void(Reply)> cmdCallback;
    std::function<void()> waitCallback;

    QJsonObject remote() const {
        return manifest["remote"].toObject();
    }
    void set(const QString &key, const QJsonValue &value) {
        auto r = remote();
        if (value.isUndefined() || value.isNull())
            r.remove(key);
        else
            r[key] = value;
        manifest["remote"] = r;
    }
    QString path(const QString &name) const {
        return QDir(directory).filePath(name);
    }
    bool stopAsked() const {
        return QFileInfo::exists(path(JobFile::stopRequest));
    }
    qint64 elapsed() const {
        const auto started = RunRecord(manifest).started();
        return started.isValid() ? std::max<qint64>(0, started.secsTo(QDateTime::currentDateTimeUtc())) : 0;
    }
    void save();
    void unreachable(const char *message, const QString &detail) {
        set("message", QString::fromUtf8(message));
        set("detail", detail);
        if (!remote().contains("failing_since"))
            set("failing_since", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
        save();
    }
    void reached() {
        set("message", {});
        set("detail", {});
        set("failing_since", {});
    }
    void finishLoop(int exitCode);
    void end(RunState state, const char *message = nullptr, const QString &detail = {},
             std::optional<int> exitCode = std::nullopt);

    // Async primitives (QProcess + QTimer; zero QThread::msleep).
    void startProcess(const QString &program, const QStringList &arguments, const QByteArray &input,
                      qint64 timeoutMs, bool cancellable, std::function<void(Reply)> onDone);
    void runSsh(const QString &script, qint64 timeoutMs, bool cancellable, std::function<void(Reply)> onDone);
    void runScp(const QStringList &sources, const QString &target, bool cancellable,
                std::function<void(Reply)> onDone);
    void completeCommand();
    void abortActiveProcess(bool cancelled, const QString &reason);
    void waitThen(int seconds, bool watchStop, std::function<void()> next);
    void onWatchTick();

    // State-machine steps.
    void startUpload();
    void startMkdir(int attempt);
    void startUploadCopy(int attempt);
    void startSubmit(int attempt);
    void startPollTick();
    void startCancel();
    void startLook();
    void enterRetrieve(std::optional<int> exitCode, const QString &accounting, bool missing);
    void startRetrieve();
    void finishAfterRetrieve();
};

void RemoteSupervisor::save() {
    manifest["status"] = runStateKey(status);
    manifest["elapsed_seconds"] = elapsed();
    try {
        writeRunRecord(directory, manifest);
        unwritable = 0;
    } catch (const std::exception &) {
        ++unwritable;
    }
}

void RemoteSupervisor::finishLoop(int exitCode) {
    watchTimer.stop();
    waitTimer.stop();
    cmdTimeout.stop();
    waitCallback = {};
    cmdCallback = {};
    if (activeProcess) {
        activeProcess->disconnect();
        if (activeProcess->state() != QProcess::NotRunning) {
            activeProcess->kill();
            activeProcess->waitForFinished(3000);
        }
        activeProcess.reset();
    }
    cmdRunning = false;
    loop.exit(exitCode);
}

void RemoteSupervisor::end(RunState state, const char *message, const QString &detail,
                           std::optional<int> exitCode) {
    status = state;
    set("detail", detail.isEmpty() ? QJsonValue() : QJsonValue(detail));
    set("message", {});
    set("failing_since", {});
    set("phase", "done");
    for (const auto *name : {JobFile::output, JobFile::errors})
        if (!QFileInfo(path(name)).isFile())
            try {
                writeFile(path(name), {});
            } catch (const std::exception &) {
            }
    const bool started = remote().contains("job");
    recordRunEnd(manifest, directory,
                 {.state = state,
                  .exitCode = exitCode ? *exitCode : -1,
                  .normalExit = exitCode.has_value(),
                  .finished = QDateTime::currentDateTimeUtc(),
                  .elapsedSeconds = elapsed(),
                  .error = message ? QString::fromUtf8(message) : QString(),
                  .launchError = !started && message ? translated(QString::fromUtf8(message)) : QString(),
                  .launchSetting = "remote"});
    save();
    QFile::remove(path(JobFile::stopRequest));
    finishLoop(0);
}

void RemoteSupervisor::startProcess(const QString &program, const QStringList &arguments,
                                    const QByteArray &input, qint64 timeoutMs, bool cancellable,
                                    std::function<void(Reply)> onDone) {
    waitTimer.stop();
    waitCallback = {};
    cmdTimeout.stop();
    activeReply = Reply{};
    cmdRunning = true;
    cmdCancellable = cancellable;
    cmdCompleted = false;
    cmdCallback = std::move(onDone);

    activeProcess = std::make_unique<QProcess>();
    auto *p = activeProcess.get();
    p->setProgram(program);
    p->setArguments(arguments);

    QObject::connect(p, &QProcess::readyReadStandardOutput, &loop, [this, p] {
        if (cmdCompleted)
            return;
        activeReply.out += p->readAllStandardOutput();
        if (activeReply.out.size() > maxRemoteReplyBytes) {
            activeReply.out.truncate(maxRemoteReplyBytes);
            abortActiveProcess(
                false, QString("output exceeded %1 MiB limit").arg(maxRemoteReplyBytes / (1024 * 1024)));
        }
    });
    QObject::connect(p, &QProcess::readyReadStandardError, &loop, [this, p] {
        if (cmdCompleted)
            return;
        activeReply.err += p->readAllStandardError();
        if (activeReply.err.size() > maxRemoteReplyBytes)
            activeReply.err = activeReply.err.right(maxRemoteReplyBytes);
    });
    QObject::connect(p, &QProcess::errorOccurred, &loop, [this, p](QProcess::ProcessError err) {
        if (cmdCompleted || err != QProcess::FailedToStart)
            return;
        activeReply.failure = p->errorString();
        completeCommand();
    });
    QObject::connect(p, &QProcess::finished, &loop, [this, p](int code, QProcess::ExitStatus exitStatus) {
        if (cmdCompleted)
            return;
        activeReply.out += p->readAllStandardOutput();
        activeReply.err += p->readAllStandardError();
        if (activeReply.out.size() > maxRemoteReplyBytes) {
            activeReply.out.truncate(maxRemoteReplyBytes);
            activeReply.failure =
                QString("output exceeded %1 MiB limit").arg(maxRemoteReplyBytes / (1024 * 1024));
        } else {
            activeReply.code = exitStatus == QProcess::NormalExit ? code : -1;
            if (exitStatus != QProcess::NormalExit && activeReply.failure.isEmpty())
                activeReply.failure = p->errorString();
        }
        completeCommand();
    });

    if (input.isEmpty()) {
        p->setStandardInputFile(QProcess::nullDevice());
    } else {
        QObject::connect(p, &QProcess::started, &loop, [p, input] {
            p->write(input);
            p->closeWriteChannel();
        });
    }

    if (timeoutMs > 0)
        cmdTimeout.start(int(std::min<qint64>(timeoutMs, INT_MAX)));
    p->start();
}

void RemoteSupervisor::runSsh(const QString &script, qint64 timeoutMs, bool cancellable,
                              std::function<void(Reply)> onDone) {
    startProcess(connection.ssh, sshArguments(connection.host), (localePreamble() + script).toUtf8(),
                 timeoutMs, cancellable, std::move(onDone));
}

void RemoteSupervisor::runScp(const QStringList &sources, const QString &target, bool cancellable,
                              std::function<void(Reply)> onDone) {
    startProcess(connection.scp, scpArguments(connection.host, sources, target), {}, 0, cancellable,
                 std::move(onDone));
}

void RemoteSupervisor::completeCommand() {
    if (cmdCompleted)
        return;
    cmdCompleted = true;
    cmdRunning = false;
    cmdTimeout.stop();
    Reply reply = std::move(activeReply);
    auto cb = std::move(cmdCallback);
    if (activeProcess) {
        activeProcess->disconnect();
        activeProcess.release()->deleteLater();
    }
    if (cb)
        QTimer::singleShot(
            0, &loop, [cb = std::move(cb), reply = std::move(reply)]() mutable { cb(std::move(reply)); });
}

void RemoteSupervisor::abortActiveProcess(bool cancelled, const QString &reason) {
    if (!cmdRunning || cmdCompleted)
        return;
    activeReply.cancelled = cancelled;
    activeReply.failure = reason;
    if (activeProcess) {
        activeProcess->disconnect();
        if (activeProcess->state() != QProcess::NotRunning) {
            activeProcess->kill();
            activeProcess->waitForFinished(3000);
        }
    }
    completeCommand();
}

void RemoteSupervisor::waitThen(int seconds, bool watchStop, std::function<void()> next) {
    if (remoteSignalled) {
        finishLoop(0);
        return;
    }
    if (watchStop && stopAsked()) {
        QTimer::singleShot(0, &loop, std::move(next));
        return;
    }
    waitWatchesStop = watchStop;
    waitCallback = std::move(next);
    waitTimer.start(std::max(0, seconds) * 1000);
}

void RemoteSupervisor::onWatchTick() {
    if (remoteSignalled) {
        finishLoop(0); // Leave remote job running for the next supervisor (resumeRemoteRun).
        return;
    }
    if (!stopAsked())
        return;
    if (waitTimer.isActive() && waitWatchesStop) {
        waitTimer.stop();
        auto next = std::move(waitCallback);
        if (next)
            QTimer::singleShot(0, &loop, std::move(next));
        return;
    }
    if (cmdRunning && cmdCancellable)
        abortActiveProcess(true, QString("cancelled"));
}

void RemoteSupervisor::startUpload() {
    status = RunState::Starting;
    set("phase", "upload");
    save();
    for (const auto *name : {JobFile::output, JobFile::errors})
        if (!QFileInfo::exists(path(name)))
            writeFile(path(name), {});
    const auto job = QFileInfo(directory).fileName();
    if (!QRegularExpression("^[A-Za-z0-9._-]+$").match(job).hasMatch()) {
        end(RunState::Failed, QT_TR_NOOP("ジョブフォルダーの名前に、実行先へ送れない文字があります。"), job);
        return;
    }
    startMkdir(0);
}

void RemoteSupervisor::startMkdir(int attempt) {
    if (stopAsked()) {
        end(RunState::Cancelled);
        return;
    }
    const auto job = QFileInfo(directory).fileName();
    const auto nonce = newNonce();
    const QString script = "root=" + remoteRoot(connection.host.directory) + "\n" +
                           "mkdir -p -- \"$root\" && cd -- \"$root\" && mkdir -p -- " + quote(job) +
                           " && cd -- " + quote(job) + " || exit 1\n" + scriptStart(nonce) + "pwd -P\n" +
                           scriptEnd(nonce);
    runSsh(script, 180000, /*cancellable=*/true, [this, attempt, nonce](Reply reply) {
        if (reply.cancelled) {
            end(RunState::Cancelled);
            return;
        }
        if (const auto text = answer(reply.out, nonce)) {
            const auto target = QString::fromUtf8(*text).trimmed();
            if (!remotePath().match(target).hasMatch()) {
                end(RunState::Failed, QT_TR_NOOP("実行先の作業フォルダーのパスに、使えない文字があります。"),
                    target);
                return;
            }
            set("directory", target);
            reached();
            save();
            startUploadCopy(0);
            return;
        }
        if (reply.code != 255 || attempt >= 2) {
            end(RunState::Failed, QT_TR_NOOP("実行先にジョブフォルダーを作れません。"), reply.detail());
            return;
        }
        unreachable(QT_TR_NOOP("実行先へ接続できません。"), reply.detail());
        waitThen(10, true, [this, next = attempt + 1] { startMkdir(next); });
    });
}

void RemoteSupervisor::startUploadCopy(int attempt) {
    if (stopAsked()) {
        end(RunState::Cancelled);
        return;
    }
    QStringList sources;
    for (const auto &info :
         QDir(directory).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden))
        if (!info.isSymLink() && !localFiles.contains(info.fileName()))
            sources << info.absoluteFilePath();
    const auto target = remote()["directory"].toString();
    runScp(sources, connection.remote(target + '/'), /*cancellable=*/true, [this, attempt](Reply reply) {
        if (reply.cancelled) {
            end(RunState::Cancelled);
            return;
        }
        if (reply.code == 0 && reply.failure.isEmpty()) {
            set("phase", "submit");
            save();
            startSubmit(0);
            return;
        }
        if (attempt >= 2) {
            end(RunState::Failed, QT_TR_NOOP("ジョブを実行先へ複写できません。"), reply.detail());
            return;
        }
        unreachable(QT_TR_NOOP("ジョブを実行先へ複写できません。"), reply.detail());
        waitThen(10, true, [this, next = attempt + 1] { startUploadCopy(next); });
    });
}

void RemoteSupervisor::startSubmit(int attempt) {
    if (stopAsked()) {
        end(RunState::Cancelled);
        return;
    }
    const auto nonce = newNonce();
    const QString script = "cd -- " + quote(remote()["directory"].toString()) +
                           " || exit 3\nrm -f exit_code\nchmod u+x job.sh\n" + adapter->submitCommand() +
                           scriptStart(nonce) + "printf '%s\\n' \"$id\"\n" + scriptEnd(nonce);
    runSsh(script, 180000, /*cancellable=*/false, [this, attempt, nonce](Reply reply) {
        if (const auto text = answer(reply.out, nonce)) {
            const auto id = adapter->parseSubmittedId(QString::fromUtf8(*text));
            if (!adapter->validateJobId(id)) {
                end(RunState::Failed, QT_TR_NOOP("スケジューラーの返したジョブIDを読めません。"),
                    id.left(200));
                return;
            }
            set("job", id);
            set("phase", "submitted");
            set("state", adapter->initialState());
            set("submitted_at", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
            reached();
            status = RunState::Running;
            save();
            startPollTick();
            return;
        }
        if (reply.code != 255 || attempt >= 2) {
            end(RunState::Failed, QT_TR_NOOP("ジョブを投入できません。"), reply.detail());
            return;
        }
        unreachable(QT_TR_NOOP("実行先へ接続できません。"), reply.detail());
        waitThen(10, true, [this, next = attempt + 1] { startSubmit(next); });
    });
}

void RemoteSupervisor::startPollTick() {
    if (remoteSignalled) {
        finishLoop(0);
        return;
    }
    if (unwritable > 3) {
        finishLoop(1); // The job folder is gone.
        return;
    }
    const bool userStop = stopAsked();
    if (userStop && cancelSent) {
        end(RunState::Interrupted,
            QT_TR_NOOP("結果を回収しないまま停止しました。実行先のフォルダーに残っています。"),
            remote()["directory"].toString());
        return;
    }
    const int timeout = manifest["timeout_seconds"].toInt();
    const bool shell = adapter->name() == "shell";
    const bool asked = userStop || (shell && timeout > 0 && elapsed() >= timeout);
    if (asked && !cancelSent) {
        timedOut = !userStop;
        status = RunState::Stopping;
        save();
        startCancel();
        return;
    }
    startLook();
}

void RemoteSupervisor::startCancel() {
    const auto id = remote()["job"].toString();
    const auto nonce = newNonce();
    const QString script = scriptStart(nonce) + adapter->cancelCommand(id) + scriptEnd(nonce);
    runSsh(script, 180000, /*cancellable=*/false, [this, nonce](Reply reply) {
        bool ok = false;
        QString detail = reply.detail();
        if (const auto text = answer(reply.out, nonce)) {
            for (const auto &raw : QString::fromUtf8(*text).split('\n', Qt::SkipEmptyParts)) {
                const auto line = raw.trimmed();
                if (!line.startsWith("cancel "))
                    continue;
                const auto rest = line.mid(7).trimmed();
                const int rc = rest.section(' ', 0, 0).toInt();
                const auto out = rest.section(' ', 1).trimmed();
                ok = adapter->cancelSucceeded(rc, out);
                if (!ok && !out.isEmpty())
                    detail = out.left(600);
            }
        }
        if (ok) {
            cancelSent = true;
            set("cancelled", timedOut ? QJsonValue("time_limit") : QJsonValue("stop"));
            save();
            QFile::remove(path(JobFile::stopRequest));
            startLook();
            return;
        }
        unreachable(QT_TR_NOOP("実行先のジョブを停止できません。"), detail);
        if (++cancelFailures >= 3) {
            end(RunState::Interrupted,
                QT_TR_NOOP("実行先のジョブを停止できませんでした。実行先で確認してください。"),
                remote()["detail"].toString());
            return;
        }
        startLook();
    });
}

void RemoteSupervisor::startLook() {
    const auto id = remote()["job"].toString();
    const auto nonce = newNonce();
    const auto quotedId = quote(id);
    const qint64 offset = remote().contains("log_offset")
                              ? qint64(remote()["log_offset"].toDouble())
                              : std::max<qint64>(0, QFileInfo(path(JobFile::output)).size());
    const QString chunkStr = QString::number(logChunk);
    const QString script = scriptStart(nonce) + "if ! cd -- " + quote(remote()["directory"].toString()) +
                           " 2>/dev/null; then printf 'missing\\n%s\\n' " + quote(nonce + "-LOG") + "; " +
                           scriptEnd(nonce).trimmed() + "; exit 0; fi\n" +
                           "if [ -f exit_code ]; then printf 'exit %s\\n' \"$(cat exit_code)\"; fi\n" +
                           adapter->statusCommand(quotedId) + "from=" + QString::number(offset) +
                           "\nskipped=0\ntruncated=0\n"
                           "if [ -f output.out ]; then\n"
                           "  size=$(wc -c < output.out | tr -d ' ')\n"
                           "  if [ \"$size\" -lt \"$from\" ]; then\n"
                           "    truncated=1\n"
                           "    if [ \"$size\" -gt " +
                           chunkStr + " ]; then\n      skipped=$((size - " + chunkStr +
                           "))\n      from=$skipped\n    else\n      from=0\n    fi\n"
                           "  elif [ \"$((size - from))\" -gt " +
                           chunkStr +
                           " ]; then\n"
                           "    skipped=$((size - from - " +
                           chunkStr +
                           "))\n"
                           "    from=$((size - " +
                           chunkStr +
                           "))\n"
                           "  fi\n"
                           "fi\n"
                           "printf 'from %s %s %s\\n' \"$from\" \"$skipped\" \"$truncated\"\n"
                           "printf '%s\\n' " +
                           quote(nonce + "-LOG") +
                           "\n"
                           "if [ -f output.out ]; then tail -c +$((from + 1)) output.out | head -c " +
                           chunkStr + "; fi\n" + scriptEnd(nonce);

    runSsh(script, 180000, /*cancellable=*/true, [this, nonce, offset](Reply reply) {
        if (reply.cancelled) {
            startPollTick();
            return;
        }
        const auto text = answer(reply.out, nonce);
        if (!text) {
            unreachable(QT_TR_NOOP("実行先の状態を確認できません。"), reply.detail());
            waitThen(unconfirmed ? 5 : connection.host.interval, cancelSent || cancelFailures == 0,
                     [this] { startPollTick(); });
            return;
        }
        const auto split = text->indexOf((nonce + "-LOG\n").toLatin1());
        if (split < 0) {
            unreachable(QT_TR_NOOP("実行先の状態を確認できません。"), reply.detail());
            waitThen(unconfirmed ? 5 : connection.host.interval, cancelSent || cancelFailures == 0,
                     [this] { startPollTick(); });
            return;
        }
        const QByteArray logChunkData = text->mid(split + nonce.size() + 5);
        bool missing = false, truncated = false;
        qint64 from = offset, skipped = 0;
        std::optional<int> exitCode;
        QStringList schedulerLines;
        for (const auto &raw : QString::fromUtf8(text->left(split)).split('\n', Qt::SkipEmptyParts)) {
            const auto line = raw.trimmed();
            const auto word = line.section(' ', 0, 0), rest = line.section(' ', 1).trimmed();
            if (word == "missing")
                missing = true;
            else if (word == "from") {
                const auto parts = rest.split(' ', Qt::SkipEmptyParts);
                from = std::max<qint64>(0, parts.value(0).toLongLong());
                skipped = std::max<qint64>(0, parts.value(1).toLongLong());
                truncated = parts.value(2).toInt() != 0;
            } else if (word == "exit") {
                bool ok = false;
                const int code = rest.toInt(&ok);
                if (ok)
                    exitCode = code;
            } else {
                schedulerLines << line;
            }
        }
        const auto schedStatus = adapter->parseStatus(schedulerLines);
        if (!exitCode && schedStatus.exitCode)
            exitCode = schedStatus.exitCode;
        const bool ended = missing || exitCode.has_value() || schedStatus.gone;
        reached();

        // Stream log into local output.out WITHOUT injecting synthetic skip notices; record any
        // skipped bytes cleanly in run.json (remote.log_skipped_bytes).
        if (truncated || !logChunkData.isEmpty() || skipped > 0) {
            QFile log(path(JobFile::output));
            const auto mode = truncated ? (QIODevice::WriteOnly | QIODevice::Truncate)
                                        : (QIODevice::WriteOnly | QIODevice::Append);
            if (!QFileInfo(path(JobFile::output)).isSymLink() && log.open(mode) && !logChunkData.isEmpty())
                log.write(logChunkData);
            const qint64 prevSkipped = truncated ? 0 : qint64(remote()["log_skipped_bytes"].toDouble());
            if (prevSkipped + skipped > 0)
                set("log_skipped_bytes", double(prevSkipped + skipped));
            else if (truncated)
                set("log_skipped_bytes", {});
            set("log_offset", double(from + logChunkData.size()));
        }
        set("state", schedStatus.state);
        set("scheduler_state",
            schedStatus.scheduler.isEmpty() ? QJsonValue() : QJsonValue(schedStatus.scheduler));
        set("checked_at", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
        save();

        // A job that left no exit code is taken for ended at the second look only: the file may reach a
        // login node later than the job ends on its compute node.
        if (ended && (exitCode || missing || ++unconfirmed >= 2)) {
            enterRetrieve(exitCode, schedStatus.accounting, missing);
            return;
        }
        if (!ended)
            unconfirmed = 0;
        waitThen(unconfirmed ? 5 : connection.host.interval, cancelSent || cancelFailures == 0,
                 [this] { startPollTick(); });
    });
}

void RemoteSupervisor::enterRetrieve(std::optional<int> exitCode, const QString &accounting, bool missing) {
    set("phase", "retrieve");
    set("state", "ended");
    set("exit", exitCode ? QJsonValue(*exitCode) : QJsonValue());
    set("accounting", accounting.isEmpty() ? QJsonValue() : QJsonValue(accounting));
    set("missing", missing ? QJsonValue(true) : QJsonValue());
    save();
    startRetrieve();
}

void RemoteSupervisor::startRetrieve() {
    if (remote()["missing"].toBool()) {
        finishAfterRetrieve();
        return;
    }
    if (stopAsked()) {
        end(RunState::Interrupted,
            QT_TR_NOOP("結果を回収しないまま停止しました。実行先のフォルダーに残っています。"),
            remote()["directory"].toString());
        return;
    }
    const auto target = path(".retrieved");
    QDir(target).removeRecursively();
    runScp({connection.remote(remote()["directory"].toString())}, target, /*cancellable=*/true,
           [this, target](Reply reply) {
               if (reply.cancelled && stopAsked()) {
                   QDir(target).removeRecursively();
                   end(RunState::Interrupted,
                       QT_TR_NOOP("結果を回収しないまま停止しました。実行先のフォルダーに残っています。"),
                       remote()["directory"].toString());
                   return;
               }
               if (reply.code != 0 || !reply.failure.isEmpty() || !QFileInfo(target).isDir()) {
                   QDir(target).removeRecursively();
                   if (!reply.cancelled)
                       unreachable(QT_TR_NOOP("結果を実行先から回収できません。"), reply.detail());
                   waitThen(connection.host.interval, true, [this] { startRetrieve(); });
                   return;
               }
               for (const auto &info : QDir(target).entryInfoList(QDir::Files | QDir::Dirs |
                                                                  QDir::NoDotAndDotDot | QDir::Hidden)) {
                   const auto name = info.fileName();
                   if (info.isSymLink() || keptFiles.contains(name) || name == ".retrieved")
                       continue;
                   if (!replaceRetrievedEntry(info, path(name))) {
                       QDir(target).removeRecursively();
                       unreachable(QT_TR_NOOP("回収したファイルを保存できません。"), name);
                       waitThen(connection.host.interval, true, [this] { startRetrieve(); });
                       return;
                   }
               }
               QDir(target).removeRecursively();
               set("log_skipped_bytes", {});
               reached();
               finishAfterRetrieve();
           });
}

void RemoteSupervisor::finishAfterRetrieve() {
    std::optional<int> code;
    if (remote()["exit"].isDouble())
        code = remote()["exit"].toInt();
    const auto accounting = remote()["accounting"].toString();
    const bool missing = remote()["missing"].toBool();
    if (code) {
        end(*code == 0 ? RunState::Finished : RunState::Failed, nullptr, {}, code);
        return;
    }
    if (timedOut || accounting.startsWith("TIMEOUT")) {
        end(RunState::TimedOut);
        return;
    }
    if (cancelSent || accounting.startsWith("CANCELLED")) {
        end(RunState::Cancelled);
        return;
    }
    if (missing) {
        end(RunState::Interrupted, QT_TR_NOOP("実行先のジョブフォルダーがなくなりました。"),
            remote()["directory"].toString());
        return;
    }
    end(RunState::Interrupted,
        QT_TR_NOOP(
            "実行先でジョブが終わりましたが、終了コードの記録がありません（スケジューラーによる停止など）。"),
        accounting.isEmpty() ? remote()["scheduler_state"].toString() : accounting);
}

int RemoteSupervisor::exec() {
    // Only a destination of this user's Preferences, where it still leads: a record does not choose
    // where to connect.
    if (!registered || registered->host != connection.host.host || registered->port != connection.host.port) {
        end(RunState::Failed,
            QT_TR_NOOP("実行先が環境設定にないか、接続先が変わっています。「3 "
                       "実行設定」で実行先を確認してください。"),
            connection.host.name);
        return 0;
    }
    if (connection.ssh.isEmpty() || connection.scp.isEmpty()) {
        end(RunState::Failed, QT_TR_NOOP("このPCに ssh と scp が見つかりません。"));
        return 0;
    }
    manifest["supervisor"] = executionProcessIdentity(QCoreApplication::applicationPid());
    status = RunRecord(manifest).state();
    cancelSent = remote().contains("cancelled");
    timedOut = remote()["cancelled"].toString() == "time_limit";

    watchTimer.setInterval(250);
    waitTimer.setSingleShot(true);
    cmdTimeout.setSingleShot(true);
    QObject::connect(&watchTimer, &QTimer::timeout, &loop, [this] { onWatchTick(); });
    QObject::connect(&waitTimer, &QTimer::timeout, &loop, [this] {
        auto next = std::move(waitCallback);
        if (next)
            next();
    });
    QObject::connect(&cmdTimeout, &QTimer::timeout, &loop, [this] {
        abortActiveProcess(false, QString("no answer in %1 s").arg(cmdTimeout.interval() / 1000));
    });

    const auto phase = remote()["phase"].toString();
    if (phase.isEmpty() || phase == "prepared" || phase == "upload") {
        QTimer::singleShot(0, &loop, [this] { startUpload(); });
    } else if (phase == "submit") {
        end(RunState::Interrupted, QT_TR_NOOP("ジョブの投入中に見張り役のプロセスが終了したため、投入"
                                              "されたか分かりません。実行先で確認してください。"));
        return 0;
    } else {
        const auto id = remote()["job"].toString();
        if (!adapter->validateJobId(id) || !remotePath().match(remote()["directory"].toString()).hasMatch()) {
            end(RunState::Failed, QT_TR_NOOP("実行記録にある実行先のジョブを読めません。"), id.left(200));
            return 0;
        }
        save();
        if (phase == "submitted")
            QTimer::singleShot(0, &loop, [this] { startPollTick(); });
        else
            QTimer::singleShot(0, &loop, [this] { startRetrieve(); });
    }
    watchTimer.start();
    return loop.exec();
}
} // namespace

int remoteJobMain(const QString &directory, QJsonObject manifest) {
    const auto state = RunRecord(manifest).state();
    const auto phase = manifest["remote"].toObject()["phase"].toString();
    QByteArray input;
    try {
        input = readFile(jobFile(directory, JobFile::input));
    } catch (const std::exception &) {
        return 2;
    }
    const bool fresh =
        state == RunState::Starting && (phase.isEmpty() || phase == "prepared") &&
        manifest["input_sha256"].toString() ==
            QString::fromLatin1(QCryptographicHash::hash(input, QCryptographicHash::Sha256).toHex());
    const bool resumed =
        runStateActive(state) && QStringList{"upload", "submit", "submitted", "retrieve"}.contains(phase);
    const auto keeper = manifest["supervisor"].toObject();
    if ((!fresh && !resumed) ||
        (!keeper.isEmpty() &&
         (keeper["host"].toString() != QSysInfo::machineHostName() || !executionProcessGone(keeper))))
        return 2;
    // Note: supervisor.lock is already held by runJobMain() for the lifetime of this process.
#ifdef Q_OS_UNIX
    // Logging out or shutting down ends only this supervisor: the job goes on there, and the next
    // supervisor takes it up. Only a stop request (stop.request) cancels it.
    for (const int signal : {SIGTERM, SIGINT, SIGHUP})
        std::signal(signal, remoteSignal);
#endif
    RemoteSupervisor supervisor(directory, std::move(manifest), executionEnvironment());
    return supervisor.exec();
}

bool resumeRemoteRun(const QString &directory, const QString &program, qint64 *pid) {
    const auto job = QDir::cleanPath(QFileInfo(directory).absoluteFilePath());
    const auto lockPath = jobFile(job, JobFile::supervisorLock);
    if (QFileInfo(lockPath).isSymLink())
        return false;
    QLockFile lock(lockPath);
    lock.setStaleLockTime(0);
    if (!lock.tryLock(0))
        return false; // Another supervisor is still active on this job folder.
    QJsonObject manifest;
    try {
        manifest = readRunRecord(job, RecordCheck::Json);
    } catch (const std::exception &) {
        return false;
    }
    if (!RunRecord(manifest).hasFormat() || !remoteRun(manifest) ||
        !runStateActive(RunRecord(manifest).state()))
        return false;
    const auto keeper = manifest["supervisor"].toObject();
    if (!keeper.isEmpty() &&
        (keeper["host"].toString() != QSysInfo::machineHostName() || !executionProcessGone(keeper)))
        return false;
    // Until the new supervisor writes its own identity, the record names none that has ended.
    manifest.remove("supervisor");
    try {
        writeRunRecord(job, manifest);
    } catch (const std::exception &) {
        return false;
    }
    // Release supervisor.lock before spawning the replacement supervisor so it can acquire it cleanly.
    lock.unlock();
    QProcess starter;
    starter.setProgram(program);
    starter.setArguments({"--run-job", job});
    starter.setWorkingDirectory(job);
    starter.setStandardInputFile(QProcess::nullDevice());
    starter.setStandardOutputFile(QProcess::nullDevice());
    starter.setStandardErrorFile(QProcess::nullDevice());
    qint64 started = 0;
    if (!starter.startDetached(&started))
        return false;
    if (pid)
        *pid = started;
    return true;
}
} // namespace mf
