// SPDX-License-Identifier: GPL-2.0-or-later
#include "editing/chemistry_job.h"
#include "editing/coordinates.h"
#include "editing/operations.h"
#include "foundation/files.h"
#include "foundation/i18n.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>

namespace mf {
ChemistryJob::ChemistryJob(EditorSession &s, QObject *parent, QString executable)
    : QObject(parent), session(s),
      program(executable.isEmpty() ? QCoreApplication::applicationFilePath() : executable) {}
ChemistryJob::~ChemistryJob() {
    cancel();
}
void ChemistryJob::release() {
    if (auto *p = std::exchange(process, nullptr)) {
        p->disconnect(this);
        p->deleteLater();
    }
    scratch.reset();
    emit changed();
}
bool ChemistryJob::cancel() {
    if (!process)
        return false;
    ++generation;
    process->disconnect(this);
    process->kill();
    process->waitForFinished(2000);
    release();
    return true;
}
void ChemistryJob::start(const ChemistryRequest &request) {
    if (active() || session.candidate())
        fail(tr("処理中または変更候補があります。先に完了・取消してください。"));
    const auto base = session.document();
    if (request.mode == "smiles") {
        auto replacing = base;
        replacing.removeAtoms(replacing.atomIds());
    }
    auto work = std::make_unique<QTemporaryDir>();
    if (!work->isValid())
        fail(tr("一時ディレクトリを作成できません。"));
    const auto input = work->filePath("input.json"), output = work->filePath("output.json");
    const bool xtb = request.mode == "xtb";
    QStringList arguments{"--worker", input, output};
    if (xtb) {
        if (request.executable.isEmpty())
            fail(tr("xTBの実行ファイルが見つかりません。xtbをインストールし、「編集 → 環境設定」の"
                    "「xTB実行ファイル」で指定してください。"));
        arguments = prepareXtb(base, request.xtb, work->path());
    } else
        writeFile(input, QJsonDocument(QJsonObject{{"mode", request.mode},
                                                   {"smiles", request.smiles},
                                                   {"moving", idsToJson(base.externalIds(request.moving))},
                                                   {"count", request.count},
                                                   {"document", base.toJson()}})
                             .toJson());
    const auto folder = work->path();
    scratch = std::move(work);
    const auto serial = ++generation;
    const auto revision = session.revision();
    auto *p = process = new QProcess(this);
    if (xtb) {
        // xtb itself, in the scratch folder, with its output in a file there. OpenMP needs a larger stack
        // than the default for larger molecules (xtb's advice).
        p->setProgram(request.executable);
        p->setWorkingDirectory(folder);
        p->setProcessChannelMode(QProcess::MergedChannels);
        p->setStandardOutputFile(QDir(folder).filePath("xtb.out"));
        auto environment = QProcessEnvironment::systemEnvironment();
        if (!environment.contains("OMP_STACKSIZE"))
            environment.insert("OMP_STACKSIZE", "1G");
        if (!environment.contains("OMP_MAX_ACTIVE_LEVELS"))
            environment.insert("OMP_MAX_ACTIVE_LEVELS", "1");
        p->setProcessEnvironment(environment);
    } else
        p->setProgram(program);
    p->setArguments(arguments);
    connect(p, &QProcess::errorOccurred, this, [this, p, request](QProcess::ProcessError error) {
        if (process != p || error != QProcess::FailedToStart)
            return;
        const auto message = p->errorString();
        release();
        emit failed(request, message, true);
    });
    connect(p, &QProcess::finished, this,
            [this, p, request, base, serial, revision, output](int code, QProcess::ExitStatus status) {
                if (process != p)
                    return;
                QString error;
                try {
                    if (request.mode == "xtb") {
                        if (status != QProcess::NormalExit)
                            fail(tr("xTBが異常終了しました。"));
                        // xtb leaves a structure even when it stops at its step limit (exit code 1).
                        const auto xtb =
                            readXtb(base, request.xtb, QFileInfo(output).absolutePath(), "xtb.out");
                        if (session.revision() != revision)
                            fail(tr("分子が変更されたため整形結果を破棄しました。"));
                        ChemistryResult result{request, base, xtb.document, {}, serial, revision};
                        result.note = tr("%1: E = %2 Eh、%3、RMSD %4 Å（最大 %5 Å）")
                                          .arg(xtbMethodName(request.xtb.method))
                                          .arg(xtb.energy, 0, 'f', 8)
                                          .arg(xtb.converged ? tr("収束") : tr("未収束（反復の上限）"))
                                          .arg(xtb.rmsd, 0, 'f', 3)
                                          .arg(xtb.largest, 0, 'f', 3);
                        if (code != 0 && !xtb.converged)
                            result.note += tr("。xTBは終了コード %1 で終わりました。").arg(code);
                        emit ready(result);
                        if (process == p)
                            release();
                        return;
                    }
                    const auto response = parseJson(readFile(output));
                    if (code != 0 || status != QProcess::NormalExit || response.contains("error"))
                        fail(response["error"].toString(tr("整形に失敗しました。")));
                    if (session.revision() != revision)
                        fail(tr("分子が変更されたため整形結果を破棄しました。"));
                    ChemistryResult result{request, base, {}, {}, serial, revision};
                    if (request.mode == "conformers") {
                        for (const auto &v : response["conformers"].toArray()) {
                            const auto c = v.toObject();
                            result.conformers
                                << Conformer{Document::fromJson(c["document"].toObject()),
                                             c["energy"].toDouble(), c["force_field"].toString()};
                        }
                        if (result.conformers.isEmpty())
                            fail(tr("配座が見つかりませんでした。"));
                    } else
                        result.document = Document::fromJson(response["document"].toObject());
                    emit ready(result);
                } catch (const std::exception &e) {
                    error = QString::fromUtf8(e.what());
                }
                if (process == p)
                    release();
                if (!error.isEmpty())
                    emit failed(request, error, false);
            });
    p->start();
    emit changed();
}
bool ChemistryJob::propose(const ChemistryResult &result, int conformer) {
    if (!active() || result.generation != generation || session.revision() != result.revision)
        fail(tr("分子が変更されたため整形結果を破棄しました。"));
    auto next = session.document();
    const auto mode = result.request.mode;
    if (mode == "conformers") {
        if (conformer < 0 || conformer >= result.conformers.size())
            fail(tr("配座が見つかりませんでした。"));
        applyResultGeometry(next, result.conformers[conformer].document);
        double moved = 0;
        for (int i = 0; i < next.atomCount(); ++i)
            moved = std::max(moved, (next.atomAt(i).position - result.base.atomAt(i).position).norm());
        if (moved < 1e-3)
            return false;
    } else if (mode == "smiles") {
        replaceCoordinateStructure(next, result.document);
        next.setCharge(next.formalCharge());
    } else if (mode == "fragment")
        insertFragment(next, result.document);
    else if (mode == "xtb") {
        applyResultGeometry(next, result.document);
        double moved = 0;
        for (int i = 0; i < next.atomCount(); ++i)
            moved = std::max(moved, (next.atomAt(i).position - result.base.atomAt(i).position).norm());
        if (moved < 1e-4)
            return false;
    } else {
        next = result.document;
        next.setEnvelope(result.base.envelope());
    }
    const auto name = mode == "smiles"       ? tr("SMILESから分子を作成")
                      : mode == "fragment"   ? tr("SMILESから断片を追加")
                      : mode == "regenerate" ? tr("3Dを再生成")
                      : mode == "conformers" ? tr("配座を適用")
                      : mode == "xtb"        ? tr("xTBで構造を最適化")
                                             : tr("構造を整形");
    return session.propose(name, next, result.request.remote);
}
int chemistryWorker(const QString &input, const QString &output) {
    try {
        const auto request = parseJson(readFile(input));
        const auto mode = request["mode"].toString();
        if (mode == "conformers") {
            QJsonArray list;
            for (const auto &c : searchConformers(Document::fromJson(request["document"].toObject()),
                                                  request["count"].toInt(10)))
                list.append(QJsonObject{
                    {"document", c.document.toJson()}, {"energy", c.energy}, {"force_field", c.forceField}});
            writeFile(output, QJsonDocument(QJsonObject{{"conformers", list}}).toJson());
        } else {
            Document d;
            if (mode == "smiles" || mode == "fragment") {
                d = fromSmiles(request["smiles"].toString());
            } else {
                const auto source = Document::fromJson(request["document"].toObject());
                d = refine(source, mode == "regenerate", source.resolveAtoms(idsFromJson(request["moving"])));
            }
            writeFile(output, QJsonDocument(QJsonObject{{"document", d.toJson()}}).toJson());
        }
        return 0;
    } catch (const std::exception &e) {
        try {
            writeFile(output, QJsonDocument(QJsonObject{{"error", QString::fromUtf8(e.what())}}).toJson());
        } catch (...) {
        }
        return 1;
    }
}
} // namespace mf
