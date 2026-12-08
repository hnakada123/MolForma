// SPDX-License-Identifier: GPL-2.0-or-later
#include "nwchem/history.h"
#include "foundation/files.h"
#include "foundation/i18n.h"
#include "nwchem/execution_settings.h"
#include "nwchem/nwchem.h"
#include "nwchem/nwchem_config.h"
#include "nwchem/run_process.h"
#include "nwchem/run_record.h"
#include "results/nwchem_log.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QRegularExpression>
#include <cmath>

namespace mf {
namespace {
constexpr qint64 textLimit = 128 * 1024, projectLimit = 8 * 1024 * 1024;
QString digest(const QByteArray &b) {
    return QString::fromLatin1(QCryptographicHash::hash(b, QCryptographicHash::Sha256).toHex());
}
// The record of a job as the history takes it: checked whole.
QJsonObject manifest(const QString &directory) {
    return readRunRecord(directory, RecordCheck::Complete);
}
// error: why the file does not match its recorded digest.
void checkDigest(const QByteArray &data, const QJsonObject &m, const QString &key, const QString &error) {
    if (!m.contains(key) && key == "project_sha256")
        return; // Compatibility with original v1 bundles.
    if (m[key].toString() != digest(data))
        fail(error);
}
QString inputMismatch() {
    return tr("入力が保存時のSHA-256と一致しません。");
}
QString projectMismatch() {
    return tr("プロジェクトが保存時のSHA-256と一致しません。");
}
} // namespace
QString historyRoot(const Document &d, const QString &base) {
    return absolutePath(executionSettings(d)["job_root"].toString(), base);
}
QString historyChoice(const QString &key, const QString &value) {
    for (const auto &c : nwchemChoices(key))
        if (c.value == value)
            return c.label;
    return value;
}
QString historyStatus(RunState state, bool owned, bool orphaned) {
    if (runStateActive(state) && !owned)
        return orphaned ? tr("中断・プロセスなし（記録: %1）").arg(runStateKey(state))
                        : tr("稼働未確認（記録: %1）").arg(runStateKey(state));
    switch (state) {
    case RunState::Prepared:
        return tr("入力保存済み");
    case RunState::Finished:
        return tr("終了（コード0）");
    case RunState::Failed:
        return tr("実行失敗");
    case RunState::Cancelled:
        return tr("停止済み");
    case RunState::Invalid:
        return tr("記録を読めません");
    case RunState::Interrupted:
        return tr("中断（記録を修復）");
    default:
        return runStateName(state);
    }
}
QString historyEnergyMethod(const QString &method, const QString &source) {
    const QString bsse = "・BSSE補正"; // i18n-exempt (legacy v1 run.json format)
    if (method.endsWith(bsse))
        return tr("%1・BSSE補正").arg(method.chopped(bsse.size()));
    if (source == "bsse_corrected" && !method.isEmpty())
        return tr("%1・BSSE補正").arg(method);
    return method;
}
HistoryEntry readHistoryEntry(const QString &directory) {
    HistoryEntry e;
    e.directory = QDir::cleanPath(QFileInfo(directory).absoluteFilePath());
    e.name = QFileInfo(e.directory).fileName();
    QJsonObject calculation;
    std::optional<Document> loadedProject;
    auto projectDocument = [&]() -> const Document * {
        if (!loadedProject) {
            try {
                loadedProject = Document::fromProject(
                    parseJson(readJobFile(e.directory, JobFile::project, projectLimit)));
            } catch (const std::exception &) {
                return nullptr;
            }
        }
        return &*loadedProject;
    };
    try {
        e.manifest = manifest(e.directory);
        const RunRecord rec(e.manifest);
        e.status = rec.state();
        e.created = QDateTime::fromString(e.manifest["created_at"].toString(), Qt::ISODateWithMs);
        if (!e.created.isValid())
            e.warnings << tr("作成日時を読めません。");
        double seconds = e.manifest["elapsed_seconds"].toDouble(-1);
        if (std::isfinite(seconds) && seconds >= 0 && seconds < 1e12)
            e.seconds = qint64(seconds);
        e.valid = true;
        e.orphaned = runStateActive(e.status) && executionRunGone(e.manifest);
        calculation = e.manifest["calculation"].toObject();
        if (calculation.isEmpty()) {
            const auto project = parseJson(readJobFile(e.directory, JobFile::project, projectLimit));
            calculation = nwchemConfigFromJson(project["document"].toObject()["nwchem"].toObject()).raw;
        } else {
            calculation = nwchemConfigFromJson(calculation).raw;
        }
        // The calculation name; under the default name, a title of the user's tells the jobs apart.
        const auto name = calculation["start"].toString(), title = calculation["title"].toString().trimmed();
        const auto defaults = nwchemDefaults();
        if (!title.isEmpty() && title != defaults["title"].toString() &&
            (name.isEmpty() || name == defaults["start"].toString()))
            e.name = title;
        else if (!name.isEmpty())
            e.name = name;
        const auto method = calculation["method"].toString();
        e.method = historyChoice("method", method);
        if (method == "dft")
            e.method += " / " + nwchemFunctionalLabel(calculation);
        e.basis = nwchemBasisLabel(calculation);
        e.level = (method == "dft"  ? nwchemFunctionalLabel(calculation)
                   : method == "hf" ? QString("HF")
                                    : e.method) +
                  " / " + e.basis;
        e.task = historyChoice("task", calculation["task"].toString());
        // Composition tells jobs with the same calculation name apart (older records: from the project).
        e.formula = e.manifest["formula"].toString();
        if (e.formula.isEmpty())
            e.formula =
                Document::fromProject(parseJson(readJobFile(e.directory, JobFile::project, projectLimit)))
                    .formula();
        e.charge = rec.charge();
        e.multiplicity = rec.multiplicity();
        if (auto sig = rec.signature()) {
            e.signature = std::move(*sig);
            if (!e.charge)
                e.charge = e.signature->charge;
            if (!e.multiplicity)
                e.multiplicity = e.signature->multiplicity;
        } else if (const auto *doc = projectDocument()) {
            e.signature = calculationSignature(*doc);
            e.charge = doc->charge();
            e.multiplicity = doc->multiplicity();
        } else if (!calculation.isEmpty()) {
            e.signature = calculationSignatureFromSettings(calculation, e.formula, e.charge, e.multiplicity,
                                                           false, false);
        }
    } catch (const std::exception &error) {
        e.warnings << QString::fromUtf8(error.what());
    }
    try {
        e.memo = historyMemo(e.directory);
    } catch (const std::exception &error) {
        e.warnings << QString::fromUtf8(error.what());
    }
    if (const auto summary = RunRecord(e.manifest).summary(); summary.energy) {
        e.energy = summary.energy;
        e.energyMethod = summary.energyMethod;
        e.energySource = summary.energySource;
    } else if (QFileInfo::exists(jobFile(e.directory, JobFile::output))) {
        // Older records and unfinished runs: the last energy in the end of the log (whole lines only).
        try {
            auto lines = readJobFile(e.directory, JobFile::output, textLimit, true).split('\n');
            lines.removeLast();
            NwchemLog log;
            for (const auto &line : std::as_const(lines))
                log.addBytes(line);
            if (std::isfinite(log.energy())) {
                e.energy = log.energy();
                e.energyMethod = log.energyMethod();
            }
        } catch (const std::exception &error) {
            e.warnings << QString::fromUtf8(error.what());
        }
    }
    if (e.signature)
        e.signature->energyKind = canonicalEnergyKind(e.energyMethod, e.energySource);
    return e;
}
QJsonObject nwchemLogSummary(const QString &path, std::optional<double> *wallSeconds) {
    const QFileInfo info(path);
    if (info.isSymLink() || !info.isFile())
        fail(tr("通常のファイルを指定してください: %1").arg(info.fileName()));
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        fail(info.fileName() + ": " + f.errorString());
    NwchemEnergySummary energy;
    // Lines of at most 64 KiB, as readLine(64 * 1024) gives them, read into one buffer.
    QByteArray buffer(64 * 1024 + 1, Qt::Uninitialized);
    while (!f.atEnd()) {
        const qint64 size = f.readLine(buffer.data(), buffer.size());
        if (size < 0)
            break;
        const QByteArrayView line(buffer.constData(), size);
        if (NwchemEnergySummary::relevant(line))
            energy.add(QString::fromLatin1(line).trimmed());
    }
    if (f.error() != QFile::NoError)
        fail(info.fileName() + ": " + f.errorString());
    if (wallSeconds)
        *wallSeconds = energy.wallSeconds();
    QJsonObject summary{{"normal_termination", energy.normalTermination()}};
    if (const auto e = energy.energy()) {
        summary["energy"] = e->hartree;
        // Language-neutral energy method and source; display layers translate BSSE via historyEnergyMethod().
        summary["energy_method"] = e->method;
        summary["energy_source"] = resultEnergySourceName(e->source);
    }
    return summary;
}
void repairHistoryEntry(const QString &directory) {
    const auto lockPath = jobFile(directory, JobFile::supervisorLock);
    if (QFileInfo(lockPath).isSymLink())
        fail(
            tr("実行中の可能性がある記録は修復できません（このPCで記録され、プロセスが終了したものだけ）。"));
    QLockFile lock(lockPath);
    lock.setStaleLockTime(0);
    if (!lock.tryLock(0))
        fail(
            tr("実行中の可能性がある記録は修復できません（このPCで記録され、プロセスが終了したものだけ）。"));
    auto m = manifest(directory);
    if (!runStateActive(RunRecord(m).state()) || !executionRunGone(m))
        fail(
            tr("実行中の可能性がある記録は修復できません（このPCで記録され、プロセスが終了したものだけ）。"));
    m["repaired_at"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    RunEnd end{.state = RunState::Interrupted, .diagnose = false};
    // Stored in Japanese whatever the language; the history shows it through translated().
    if (RunRecord(m).error().isEmpty())
        end.error = QT_TR_NOOP("記録の更新前にMolFormaが終了し、計算のプロセスもありませんでした。");
    // No one saw this run end: neither its time nor what its log says of a failure is recorded.
    recordRunEnd(m, directory, end);
    writeRunRecord(directory, m);
}
QString historyMemo(const QString &directory) {
    if (!QFileInfo::exists(jobFile(directory, JobFile::memo)))
        return {};
    return QString::fromUtf8(readJobFile(directory, JobFile::memo, 4096)).trimmed();
}
void setHistoryMemo(const QString &directory, const QString &text) {
    if (text.size() > 1000)
        fail(tr("メモは1000文字以内で入力してください。"));
    const auto m = manifest(directory); // Only MolForma job folders.
    Q_UNUSED(m);
    const auto path = jobFile(directory, JobFile::memo);
    if (QFileInfo(path).isSymLink())
        fail(tr("メモのファイルがシンボリックリンクです。"));
    if (text.trimmed().isEmpty()) {
        QFile::remove(path);
        return;
    }
    writeFile(path, text.trimmed().toUtf8() + '\n');
}
HistoryMolecule historyMolecule(const QString &directory) {
    const auto d = Document::fromProject(parseJson(readJobFile(directory, JobFile::project, projectLimit)));
    return {d.atomCount(), d.charge(), d.multiplicity()};
}
int historyJobCount(const QString &root, int limit) {
    if (!QFileInfo(root).isDir() || !QFileInfo(root).isReadable())
        return -1;
    QDirIterator it(root, QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    int count = 0, examined = 0;
    while (it.hasNext() && count < limit && examined++ < historyFolderLimit)
        count += QFileInfo::exists(jobFile(it.next(), JobFile::record));
    return count;
}
QString historyText(const QString &directory, const QString &name, bool tail) {
    if (!QStringList{JobFile::input, JobFile::output, JobFile::errors, JobFile::record}.contains(name))
        fail(tr("履歴で表示できないファイルです。"));
    return QString::fromUtf8(readJobFile(directory, name, tail ? textLimit : projectLimit, tail));
}
QString historyIntegrity(const HistoryEntry &e) {
    try {
        const auto m = manifest(e.directory);
        checkDigest(readJobFile(e.directory, JobFile::input, projectLimit), m, "input_sha256",
                    inputMismatch());
        if (!m.contains("project_sha256"))
            return tr("入力SHA-256一致。旧記録のためプロジェクトの照合情報なし。");
        checkDigest(readJobFile(e.directory, JobFile::project, projectLimit), m, "project_sha256",
                    projectMismatch());
        return tr("入力・プロジェクトのSHA-256一致。");
    } catch (const std::exception &error) {
        return QString::fromUtf8(error.what());
    }
}
Document historyDocument(const QString &directory) {
    const auto m = manifest(directory);
    const auto input = readJobFile(directory, JobFile::input, projectLimit);
    const auto project = readJobFile(directory, JobFile::project, projectLimit);
    checkDigest(input, m, "input_sha256", inputMismatch());
    checkDigest(project, m, "project_sha256", projectMismatch());
    auto d = Document::fromProject(parseJson(project));
    const auto reference = m["reference_directory"].toString();
    if (!QDir::isAbsolutePath(reference))
        fail(tr("再利用に必要な参照ファイルの基準が不明です。"));
    setExecutionSetting(d, "reference_directory", reference);
    setExecutionSetting(d, "job_root", QFileInfo(directory).absolutePath());
    const auto base = m["project_directory"].toString();
    const auto s = executionSettings(d);
    for (const auto &key : {"executable", "launcher"}) {
        const auto value = s[key].toString();
        if (!QDir::isAbsolutePath(value) && (value.contains('/') || value.startsWith('~'))) {
            if (QDir::isAbsolutePath(base))
                setExecutionSetting(d, key, absolutePath(value, base));
            else {
                // Original v1 runs stored resolved commands but not the source project's directory.
                const bool mpi = s["mode"] == "mpi";
                if (!mpi && QString(key) == "launcher")
                    continue;
                const auto resolved = mpi && QString(key) == "executable"
                                          ? m["arguments"].toArray().at(2).toString()
                                          : m["program"].toString();
                if (!QDir::isAbsolutePath(resolved))
                    fail(tr("旧記録の相対実行ファイルパスを復元できません。"));
                setExecutionSetting(d, key, resolved);
            }
        }
    }
    return d;
}
void trashHistoryEntry(const QString &directory, const QString &root, const QString &active) {
    const QFileInfo info(directory);
    if (info.isSymLink() || !info.isDir() ||
        info.canonicalFilePath() == QFileInfo(active).canonicalFilePath() ||
        QFileInfo(info.absolutePath()).canonicalFilePath() != QFileInfo(root).canonicalFilePath())
        fail(tr("このジョブフォルダーはごみ箱へ移動できません。"));
    const auto m = manifest(directory);
    if (runStateActive(RunRecord(m).state()) && !executionRunGone(m))
        fail(tr("稼働未確認・実行中のジョブは移動できません。"));
    if (!QFile::moveToTrash(directory))
        fail(tr("ごみ箱へ移動できません。保存先を確認してください。"));
}
QString historyCsv(const QVector<HistoryEntry> &entries) {
    // The header in the interface language; the values as recorded (the state as its key), but for
    // the BSSE mark of an energy method.
    QString text = tr("作成日時UTC,計算名,手法,基底,目的,記録状態,経過秒,計算のエネルギーHartree,"
                      "エネルギー手法,フォルダー,組成,メモ") +
                   "\r\n";
    for (const auto &e : entries) {
        QStringList values{e.created.toUTC().toString(Qt::ISODateWithMs),
                           e.name,
                           e.method,
                           e.basis,
                           e.task,
                           runStateKey(e.status),
                           e.seconds < 0 ? "" : QString::number(e.seconds),
                           e.energy ? QString::number(*e.energy, 'g', 16) : "",
                           historyEnergyMethod(e.energyMethod, e.energySource),
                           e.directory,
                           e.formula,
                           e.memo};
        static const QRegularExpression formula("^[\\s]*[=+@-]");
        for (int i = 0; i < values.size(); ++i) {
            auto &v = values[i];
            // Text columns must remain text when a spreadsheet opens the exported CSV.
            if (i != 6 && i != 7 && formula.match(v).hasMatch())
                v.prepend('\'');
            v.replace('"', "\"\"");
            v = '"' + v + '"';
        }
        text += values.join(',') + "\r\n";
    }
    return text;
}
HistoryScan::HistoryScan(QObject *parent) : QObject(parent) {
    timer.setInterval(0);
    connect(&timer, &QTimer::timeout, this, &HistoryScan::step);
}
void HistoryScan::start(const QString &root) {
    cancel();
    earlier.insert(read); // Entries of an interrupted scan count too.
    read.clear();
    entries.clear();
    message.clear();
    examined = 0;
    if (!QFileInfo(root).isDir() || !QFileInfo(root).isReadable()) {
        message = tr("ジョブ保存先がないか、読めません: %1").arg(root);
        emit finished();
        return;
    }
    iterator = std::make_unique<QDirIterator>(root, QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    timer.start();
}
void HistoryScan::cancel() {
    timer.stop();
    iterator.reset();
}
// The files a history entry is read from, by size and times: an entry of a job that has ended reads
// the same while they stay as they are.
static QString entryStamp(const QString &directory) {
    QString stamp;
    for (const auto *name : {JobFile::record, JobFile::memo, JobFile::output, JobFile::project}) {
        const QFileInfo f(jobFile(directory, name));
        stamp += f.exists() ? QString("%1 %2 %3;")
                                  .arg(f.size())
                                  .arg(f.lastModified().toMSecsSinceEpoch())
                                  .arg(f.fileTime(QFileDevice::FileMetadataChangeTime).toMSecsSinceEpoch())
                            : QString("-;");
    }
    return stamp;
}
void HistoryScan::step() {
    // A few milliseconds of folders per event, so the window stays responsive.
    QElapsedTimer slice;
    slice.start();
    do {
        if (!iterator)
            return;
        if (entries.size() >= historyJobLimit || examined >= historyFolderLimit) {
            message = tr("走査上限（%1ジョブ / %2フォルダー）に達しました。保存先を分割してください。")
                          .arg(historyJobLimit)
                          .arg(historyFolderLimit);
            cancel();
            emit finished();
            return;
        }
        if (!iterator->hasNext()) {
            earlier.clear(); // What the scan did not see again is gone.
            cancel();
            emit finished();
            return;
        }
        const auto directory = iterator->next();
        ++examined;
        if (!QFileInfo::exists(jobFile(directory, JobFile::record)))
            continue;
        // A job that has ended and whose files are unchanged since the last scan is not read again;
        // an active one is, since whether its process still runs can change.
        const auto stamp = entryStamp(directory);
        if (const auto known = earlier.constFind(directory);
            known != earlier.cend() && known->first == stamp) {
            entries << known->second;
            read.insert(directory, *known);
        } else {
            entries << readHistoryEntry(directory);
            if (!runStateActive(entries.last().status))
                read.insert(directory, {stamp, entries.last()});
        }
    } while (slice.elapsed() < 8);
}
} // namespace mf
