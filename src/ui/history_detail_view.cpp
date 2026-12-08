// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/history_detail_view.h"
#include "foundation/i18n.h"
#include "nwchem/nwchem_execution.h"
#include "nwchem/nwchem_restart.h"
#include "nwchem/remote_execution.h"
#include "nwchem/result_files.h"
#include "nwchem/run_diagnostics.h"
#include "nwchem/run_record.h"
#include "ui/editor_context.h"
#include "ui/line_icons.h"
#include "ui/run_progress.h"
#include "ui/settings_widgets.h"
#include "ui/theme.h"
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QEvent>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

namespace mf {
namespace {
QLabel *caption(const QString &text = {}) {
    auto *label = captionLabel(text);
    label->setWordWrap(true);
    return label;
}
} // namespace

HistoryDetailView::HistoryDetailView(EditorContext &editorServices, QWidget *parent)
    : QScrollArea(parent), editorContext(editorServices) {
    setObjectName("historyDetailScroll");
    setWidgetResizable(true);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setMinimumWidth(320);

    auto *rail = new QWidget;
    rail->setObjectName("historyRail");
    auto *railLayout = new QVBoxLayout(rail);
    railLayout->setContentsMargins(20, 18, 20, 18);
    railLayout->setSpacing(0);
    detailEmpty = new QLabel(tr("一覧のジョブを選ぶと、エネルギー・記録・メモと操作をここに表示します。"));
    detailEmpty->setObjectName("historyDetailEmpty");
    detailEmpty->setProperty("muted", true);
    detailEmpty->setWordWrap(true);
    railLayout->addWidget(detailEmpty);
    detail = new QWidget;
    detail->setObjectName("historyDetail");
    railLayout->addWidget(detail, 1);
    setWidget(rail);

    auto *d = new QVBoxLayout(detail);
    d->setContentsMargins(0, 0, 0, 0);
    d->setSpacing(14);
    auto *heading = new QVBoxLayout;
    heading->setSpacing(4);
    auto *titleRow = new QHBoxLayout;
    titleRow->setSpacing(10);
    title = new ElidedLabel;
    title->setObjectName("historyDetailTitle");
    titleRow->addWidget(title, 1);
    statePill = new QLabel;
    statePill->setObjectName("historyDetailState");
    titleRow->addWidget(statePill);
    heading->addLayout(titleRow);
    level = new QLabel;
    level->setObjectName("historyDetailLevel");
    level->setWordWrap(true);
    level->setTextFormat(Qt::PlainText);
    heading->addWidget(level);
    facts = caption();
    facts->setObjectName("historyDetailFacts");
    facts->setTextFormat(Qt::PlainText);
    heading->addWidget(facts);
    d->addLayout(heading);

    energyBox = new QFrame;
    energyBox->setObjectName("historyEnergyBox");
    auto *energyLayout = new QVBoxLayout(energyBox);
    energyLayout->setContentsMargins(14, 12, 14, 12);
    energyLayout->setSpacing(2);
    energyCaption = caption();
    energyCaption->setObjectName("historyEnergyCaption");
    energyLayout->addWidget(energyCaption);
    auto *valueRow = new QHBoxLayout;
    valueRow->setSpacing(8);
    energyValue = new QLabel;
    energyValue->setObjectName("historyEnergyValue");
    energyValue->setTextInteractionFlags(Qt::TextSelectableByMouse);
    valueRow->addWidget(energyValue);
    energySuffix = new QLabel;
    energySuffix->setObjectName("historyEnergySuffix");
    valueRow->addWidget(energySuffix, 1, Qt::AlignBaseline);
    energyLayout->addLayout(valueRow);
    energyNote = caption();
    energyNote->setObjectName("historyEnergyNote");
    energyNote->setTextFormat(Qt::PlainText);
    energyLayout->addWidget(energyNote);
    d->addWidget(energyBox);

    progressBox = new QFrame;
    progressBox->setObjectName("historyProgressBox");
    auto *progressLayout = new QVBoxLayout(progressBox);
    progressLayout->setContentsMargins(14, 12, 14, 12);
    progressLayout->setSpacing(10);
    auto *progressHead = new QHBoxLayout;
    auto *progressTitle = new QLabel(tr("進み具合"));
    progressTitle->setProperty("cardTitle", true);
    progressHead->addWidget(progressTitle);
    progressTiming = caption();
    progressTiming->setObjectName("historyProgressTiming");
    progressHead->addWidget(progressTiming, 1);
    progressLayout->addLayout(progressHead);
    progress = new RunProgress("history", 2);
    progressLayout->addWidget(progress);
    progressBox->hide();
    d->addWidget(progressBox);

    factGrid = new QGridLayout;
    factGrid->setHorizontalSpacing(12);
    factGrid->setVerticalSpacing(6);
    factGrid->setColumnMinimumWidth(0, 72);
    factGrid->setColumnStretch(1, 1);
    d->addLayout(factGrid);

    folderLabel = caption(tr("フォルダー"));
    folderLabel->setWordWrap(false);
    folderWidget = new QWidget;
    auto *placeRow = new QHBoxLayout(folderWidget);
    placeRow->setContentsMargins(0, 0, 0, 0);
    placeRow->setSpacing(6);
    folderPath = new QLabel;
    folderPath->setProperty("mono", true);
    folderPath->setWordWrap(true);
    folderPath->setTextFormat(Qt::PlainText);
    folderPath->setTextInteractionFlags(Qt::TextSelectableByMouse);
    placeRow->addWidget(folderPath, 1);
    folderCopy = new QToolButton;
    folderCopy->setObjectName("historyCopyFolder");
    folderCopy->setIcon(lineIcon("copy"));
    folderCopy->setProperty("flat", true);
    folderCopy->setToolTip(tr("フォルダーのパスをコピー"));
    connect(folderCopy, &QToolButton::clicked, this,
            [this] { QApplication::clipboard()->setText(folderDirectory); });
    placeRow->addWidget(folderCopy, 0, Qt::AlignTop);
    folderLabel->hide();
    folderWidget->hide();

    memoBox = new QWidget;
    auto *memoLayout = new QVBoxLayout(memoBox);
    memoLayout->setContentsMargins(0, 0, 0, 0);
    memoLayout->setSpacing(6);
    memoLayout->addWidget(caption(tr("メモ")));
    memo = new QPlainTextEdit;
    memo->setObjectName("historyMemo");
    memo->setPlaceholderText(tr("このジョブについてのメモ（ジョブフォルダーの memo.txt に保存します）"));
    memo->setTabChangesFocus(true);
    memo->setFixedHeight(memo->fontMetrics().lineSpacing() * 3 + 16);
    memo->installEventFilter(this);
    memoLayout->addWidget(memo);
    memoStatus = caption();
    memoStatus->setObjectName("historyMemoStatus");
    memoStatus->setProperty("bad", true);
    memoStatus->hide();
    memoLayout->addWidget(memoStatus);
    d->addWidget(memoBox);

    actionGrid = new QGridLayout;
    actionGrid->setSpacing(8);
    actionGrid->setColumnStretch(0, 1);
    actionGrid->setColumnStretch(1, 1);
    const auto action = [&](const QString &text, const QString &name, const char *look = nullptr) {
        auto *b = new QPushButton(text, detail);
        b->setObjectName(name);
        if (look)
            b->setProperty(look, true);
        b->hide();
        return b;
    };
    viewer = action(tr("結果ビューアで開く"), "historyResults", "primary");
    reuse = action(tr("分子・条件を再利用"), "historyReuse");
    reuse->setToolTip(tr("保存した分子と条件を、新しい未保存のプロジェクトとして開きます。"));
    registerRun = action(tr("外部で実行した結果を登録"), "historyRegister", "primary");
    registerRun->setToolTip(
        tr("このジョブフォルダーに戻した output.out を読み、実行済みのジョブとして記録します。"));
    resume = action(restartLabel("continue"), "historyContinue");
    resume->setToolTip(
        tr("終わらなかった計算を、NWChemのデータベースに残った最新の構造と分子軌道から続けます。"
           "新しいジョブとして実行します。"));
    next = action(tr("この結果から次の計算"), "historyNext");
    auto *nextMenu = new QMenu(next);
    nextMenu->setObjectName("historyNextMenu");
    nextMenu->setToolTipsVisible(true);
    next->setMenu(nextMenu);
    for (const QString mode : {"hessian", "reuse", "orbitals"}) {
        auto *item = nextMenu->addAction(mode == "orbitals" ? tr("分子軌道を引き継いで再計算を準備")
                                                            : restartLabel(mode));
        item->setObjectName("historyNext_" + mode);
        item->setData(mode);
        connect(item, &QAction::triggered, this, [this, mode] { emit restartRequested(mode); });
    }
    connect(nextMenu, &QMenu::aboutToShow, this, [this, nextMenu] {
        const auto directory = memoDirectory;
        QVector<RestartChoice> choices;
        if (!directory.isEmpty())
            choices = restartChoices(directory);
        const bool free = editorContext.editable();
        for (auto *item : nextMenu->actions()) {
            QString reason = free ? QString() : tr("候補を確定・取消し、整形の終了後に準備してください。");
            for (const auto &choice : std::as_const(choices))
                if (choice.mode == item->data().toString() && reason.isEmpty())
                    reason = choice.reason;
            item->setEnabled(!directory.isEmpty() && reason.isEmpty());
            item->setToolTip(
                !reason.isEmpty()           ? reason
                : item->data() == "hessian" ? tr("振動数計算のHessianを最初のHessianにして、遷移状態を探索"
                                                 "します。")
                : item->data() == "reuse"   ? tr("Hessianを計算し直さずに、別の温度・同位体で振動数と熱化学"
                                                 "を求めます。")
                                            : tr("このジョブの分子軌道を初期値にして、同じ原子順・基底の計"
                                                 "算を始めます。"));
        }
    });
    folder = action(tr("保存先を開く"), "historyFolder");
    folder->setIcon(lineIcon("folder"));
    stop = action(tr("この計算を停止"), "historyStop", "danger");
    stop->setIcon(lineIcon("stop"));
    setReference = action(tr("このジョブを基準にΔEを比べる"), "historyReference", "link");
    showExecution = action(tr("実行状況とログを表示"), "historyExecution", "link");
    d->addLayout(actionGrid);
    d->addStretch(1);

    repairBox = new QFrame;
    repairBox->setObjectName("historyRepairBox");
    auto *repairLayout = new QVBoxLayout(repairBox);
    repairLayout->setContentsMargins(12, 10, 12, 10);
    repairLayout->setSpacing(8);
    repairNote = new QLabel;
    repairNote->setObjectName("historyRepairNote");
    repairNote->setWordWrap(true);
    repairLayout->addWidget(repairNote);
    repair = new QPushButton(tr("記録を修復"));
    repair->setObjectName("historyRepair");
    repairLayout->addWidget(repair, 0, Qt::AlignLeft);
    repairBox->hide();
    d->addWidget(repairBox);
    stopComparing = action(tr("比較をやめる"), "historyCompareOff", "link");
    d->addWidget(stopComparing, 0, Qt::AlignLeft);
    trashRow = new QFrame;
    trashRow->setObjectName("historyTrashRow");
    auto *trashLayout = new QHBoxLayout(trashRow);
    trashLayout->setContentsMargins(0, 12, 0, 0);
    trashLayout->setSpacing(10);
    trashNote = caption();
    trashNote->setObjectName("historyTrashNote");
    trashLayout->addWidget(trashNote, 1);
    trash = new QPushButton(tr("ごみ箱へ"));
    trash->setObjectName("historyTrash");
    trash->setIcon(lineIcon("delete"));
    trash->setProperty("danger", true);
    trashLayout->addWidget(trash, 0, Qt::AlignVCenter);
    d->addWidget(trashRow);
    detail->hide();

    connect(viewer, &QPushButton::clicked, this, &HistoryDetailView::resultsRequested);
    connect(reuse, &QPushButton::clicked, this, &HistoryDetailView::reuseRequested);
    connect(resume, &QPushButton::clicked, this, [this] { emit restartRequested("continue"); });
    connect(folder, &QPushButton::clicked, this, &HistoryDetailView::folderRequested);
    connect(registerRun, &QPushButton::clicked, this, &HistoryDetailView::registerRunRequested);
    connect(stop, &QPushButton::clicked, this, &HistoryDetailView::stopRequested);
    connect(setReference, &QPushButton::clicked, this, &HistoryDetailView::referenceRequested);
    connect(showExecution, &QPushButton::clicked, this, &HistoryDetailView::executionPanelRequested);
    connect(stopComparing, &QPushButton::clicked, this, &HistoryDetailView::stopComparingRequested);
    connect(repair, &QPushButton::clicked, this, &HistoryDetailView::repairRequested);
    connect(trash, &QPushButton::clicked, this, &HistoryDetailView::trashRequested);

    memoTimer.setSingleShot(true);
    memoTimer.setInterval(600);
    connect(&memoTimer, &QTimer::timeout, this, &HistoryDetailView::flushMemo);
    connect(memo, &QPlainTextEdit::textChanged, this, [this] {
        if (!loadingMemo)
            memoTimer.start();
    });
}

bool HistoryDetailView::isDetailVisible() const {
    return detail->isVisible();
}

void HistoryDetailView::clear() {
    detailEmpty->show();
    detail->hide();
    memoDirectory.clear();
    progress->clear();
}

void HistoryDetailView::showEntry(const HistoryEntry &e, const HistoryDetailContext &ctx) {
    detailEmpty->hide();
    detail->show();
    const auto [label, kind] = historyStateLabel(e, ctx.owned);
    title->setText(e.name);
    title->setToolTip(Qt::convertFromPlainText(e.name));
    statePill->setText(label);
    statePill->setToolTip(historyStatus(e.status, ctx.owned, e.orphaned));
    setStyledProperty(statePill, "pill", kind);
    level->setText(historyLevelText(e) + (e.task.isEmpty() ? "" : " · " + e.task));
    QStringList line{e.formula.isEmpty() ? tr("組成不明") : e.formula};
    if (ctx.molecule) {
        line << tr("%n 原子", nullptr, ctx.molecule->atoms);
        if (!ctx.comparing)
            line << tr("電荷 %1 / 多重度 %2").arg(ctx.molecule->charge).arg(ctx.molecule->multiplicity);
    }
    if (ctx.comparing) {
        if (e.created.isValid())
            line << historyDayAndTime(e.created);
        if (e.seconds >= 0)
            line << tr("所要 %1").arg(elapsedClock(e.seconds));
    }
    facts->setText(line.join(" · "));
    showEnergy(e, ctx);
    showFacts(e, ctx);
    memo->setProperty("mcpPath", ctx.memoOutsideMcp);
    if (memoDirectory != e.directory || !memo->hasFocus()) {
        loadingMemo = true;
        memo->setPlainText(e.memo);
        loadingMemo = false;
    }
    memoDirectory = e.directory;
    memo->setReadOnly(!e.valid);
    memoStatus->hide();
    memoBox->setVisible(!ctx.comparing && !(ctx.owned && runStateActive(e.status)));
    arrangeActions(&e, ctx.owned, ctx.comparing);
}

void HistoryDetailView::showEnergy(const HistoryEntry &e, const HistoryDetailContext &ctx) {
    const bool running = ctx.owned && runStateActive(e.status);
    progressBox->setVisible(running);
    energyBox->setVisible(!running);
    if (running)
        return;
    setStyledProperty(energyBox, "compare", ctx.comparing);
    const auto &unit = *ctx.unit;
    if (!ctx.comparing) {
        energyCaption->setText(tr("計算のE（%1）").arg(historyEnergySource(e)));
        energyValue->setText(e.energy ? historyHartree(*e.energy, 10) : QString("—"));
        energySuffix->setText(e.energy ? "Eh · " + historyEnergyMethod(e.energyMethod, e.energySource)
                                       : QString());
        energyNote->setText(e.energy ? RunRecord(e.manifest).summary().energy
                                           ? tr("最後のtaskの値です。収束の保証ではありません。")
                                           : tr("ログ末尾128 KiB内の最後の値です。収束の保証ではありません。")
                            : e.status == RunState::Prepared
                                ? tr("NWChemは起動していません（入力一式の保存のみ）。")
                                : tr("ログに全エネルギーの記録がありません。"));
        return;
    }
    const auto *base = ctx.reference;
    if (!base) {
        energyCaption->setText(tr("ΔEの基準"));
        energyValue->setText("—");
        energySuffix->clear();
        energyNote->setText(historyReference(e)
                                ? tr("「このジョブを基準にする」で、このジョブとの差を一覧に表示します。")
                                : tr("エネルギーのある終了したジョブを選び、基準にしてください。"));
        return;
    }
    if (base->directory == e.directory) {
        energyCaption->setText(tr("このジョブが基準です"));
        energyValue->setText(historySignedNumber(0, unit.digits));
        energySuffix->setText(unit.label);
        energyNote->setText(tr("ほかのジョブを選ぶと、基準との差をここにも表示します。"));
        return;
    }
    energyCaption->setText(tr("基準 %1 との差").arg(base->name));
    auto why = historyComparisonNote(e, *base);
    if (!why.isEmpty()) {
        const auto pair = [&](const QString &a, const QString &b) {
            why = tr("%1（%2、基準は %3）").arg(why, a, b);
        };
        if (!runStateActive(e.status) && e.energy)
            switch (historyDifference(e, *base)) {
            case HistoryDifference::Formula:
                pair(e.formula, base->formula);
                break;
            case HistoryDifference::ChargeMultiplicity: {
                const auto text = [](const HistoryEntry &x) {
                    return tr("電荷 %1・多重度 %2")
                        .arg(x.charge ? QString::number(*x.charge) : "?",
                             x.multiplicity ? QString::number(*x.multiplicity) : "?");
                };
                pair(text(e), text(*base));
                break;
            }
            case HistoryDifference::Method:
                pair(e.method, base->method);
                break;
            case HistoryDifference::Basis:
                pair(e.basis, base->basis);
                break;
            case HistoryDifference::Conditions:
                if (e.signature && base->signature)
                    if (const auto diff = historyConditionDifference(*e.signature, *base->signature);
                        !diff.first.isEmpty() || !diff.second.isEmpty())
                        pair(diff.first, diff.second);
                break;
            case HistoryDifference::EnergyKind:
                pair(historyEnergyMethod(e.energyMethod, e.energySource),
                     historyEnergyMethod(base->energyMethod, base->energySource));
                break;
            case HistoryDifference::None:
                break;
            }
        energyValue->setText("—");
        energySuffix->clear();
        energyNote->setText(tr("%1。差を表示しません。").arg(why));
        return;
    }
    const double delta = *e.energy - *base->energy;
    energyValue->setText(historySignedNumber(delta * unit.factor, unit.digits));
    energySuffix->setText(unit.label);
    QStringList others;
    int unitCount = 0;
    const auto *allUnits = historyEnergyUnits(&unitCount);
    for (int i = 0; i < unitCount; ++i)
        if (&allUnits[i] != &unit)
            others << historySignedNumber(delta * allUnits[i].factor, allUnits[i].digits) + " " +
                          allUnits[i].label;
    energyNote->setText(others.join(" · "));
}

void HistoryDetailView::showFacts(const HistoryEntry &e, const HistoryDetailContext &ctx) {
    // Reuse pre-allocated label pairs instead of destroying and recreating widgets on every selection.
    int used = 0;
    const auto setTextFact = [&](const QString &key, const QString &name, const QString &value,
                                 bool mono = false) {
        if (used >= factRows.size()) {
            FactRow row;
            row.name = caption();
            row.name->setWordWrap(false);
            row.value = new QLabel;
            row.value->setWordWrap(true);
            row.value->setTextFormat(Qt::PlainText);
            row.value->setTextInteractionFlags(Qt::TextSelectableByMouse);
            factGrid->addWidget(row.name, used, 0, Qt::AlignTop);
            factGrid->addWidget(row.value, used, 1);
            factRows << row;
        }
        auto &row = factRows[used++];
        row.name->setText(name);
        row.value->setText(value);
        row.value->setObjectName("historyFact_" + key);
        setStyledProperty(row.value, "mono", mono);
        row.name->show();
        row.value->show();
    };
    const auto energyText = [](const HistoryEntry &x) {
        return x.energy ? tr("%1 Eh（%2）")
                              .arg(historyHartree(*x.energy, 10),
                                   historyEnergyMethod(x.energyMethod, x.energySource))
                        : QString("—");
    };
    bool showFolder = false;
    if (ctx.comparing) {
        const auto *base = ctx.reference;
        setTextFact("energy", tr("計算のE"), energyText(e), true);
        if (base && base->directory != e.directory) {
            setTextFact("referenceEnergy", tr("基準のE"), energyText(*base), true);
            if (e.energy && historyComparisonNote(e, *base).isEmpty()) {
                const auto mine = historyEnergySource(e), theirs = historyEnergySource(*base);
                setTextFact("compared", tr("比べた値"),
                            mine == theirs ? tr("どちらも%1の全エネルギー").arg(mine)
                                           : tr("このジョブは%1、基準は%2の全エネルギー").arg(mine, theirs));
            }
        }
    } else {
        const RunRecord saved(e.manifest);
        const auto started = saved.started(), finished = saved.finished();
        if (e.status == RunState::Prepared)
            setTextFact("created", tr("保存", "state"),
                        e.created.isValid() ? historyDayAndTime(e.created) : QString("—"));
        else
            setTextFact("started", tr("開始"), started.isValid() ? historyDayAndTime(started) : QString("—"));
        if (ctx.owned && runStateActive(e.status))
            setTextFact("elapsed", tr("経過"), elapsedClock(ctx.activeElapsedSeconds));
        else if (e.status != RunState::Prepared) {
            QString end = finished.isValid() ? (finished.toLocalTime().date() == started.toLocalTime().date()
                                                    ? finished.toLocalTime().toString("HH:mm")
                                                    : historyDayAndTime(finished))
                                             : QString("—");
            if (e.seconds >= 0)
                end += " · " + tr("所要 %1").arg(elapsedClock(e.seconds));
            setTextFact("finished", tr("終了", "state"), end);
            const auto summary = saved.summary();
            const auto exitCode = saved.exitCode();
            const auto code = QString::number(exitCode.value_or(0));
            setTextFact("exit", tr("終了コード"),
                        !exitCode                   ? tr("未記録")
                        : !summary.recorded         ? code
                        : summary.normalTermination ? tr("%1 · 正常終了の記録あり").arg(code)
                                                    : tr("%1 · 正常終了の記録なし").arg(code));
        }
        if (remoteRun(e.manifest))
            setTextFact("remote", tr("実行先"), remoteRunText(e.manifest));
        setTextFact("integrity", tr("入力照合"), historyIntegrity(e));
        const auto diagnoses = runDiagnosisLines(e.manifest);
        if (!diagnoses.isEmpty())
            setTextFact("diagnosis", tr("診断"), diagnoses.join('\n'));
        if (!saved.error().isEmpty())
            setTextFact("error", tr("実行エラー"), translated(saved.error()));
        if (!e.warnings.isEmpty())
            setTextFact("warnings", tr("注意"), e.warnings.join('\n'));
        showFolder = true;
    }
    for (int i = used; i < factRows.size(); ++i) {
        factRows[i].name->hide();
        factRows[i].value->hide();
        factRows[i].value->setObjectName({});
    }
    factGrid->removeWidget(folderLabel);
    factGrid->removeWidget(folderWidget);
    if (showFolder) {
        folderDirectory = e.directory;
        folderPath->setText(displayPath(e.directory));
        folderPath->setToolTip(e.directory);
        folderWidget->setObjectName("historyFact_folder");
        factGrid->addWidget(folderLabel, used, 0, Qt::AlignTop);
        factGrid->addWidget(folderWidget, used, 1);
        folderLabel->show();
        folderWidget->show();
    } else {
        folderWidget->setObjectName({});
        folderLabel->hide();
        folderWidget->hide();
    }
}

void HistoryDetailView::arrangeActions(const HistoryEntry *e, bool owned, bool comparing) {
    for (auto *b : {viewer, reuse, folder, stop, setReference, showExecution, resume, next, registerRun}) {
        actionGrid->removeWidget(b);
        b->hide();
    }
    const auto place = [&](QPushButton *b, int row, int column, int span = 1) {
        actionGrid->addWidget(b, row, column, 1, span);
        b->show();
    };
    const bool elsewhere =
        e && !owned && runStateActive(e->status) && !e->orphaned && runSupervised(e->manifest);
    const bool running = e && (owned || elsewhere) && runStateActive(e->status);
    viewer->setText(running ? tr("途中のログを開く") : tr("結果ビューアで開く"));
    setStyledProperty(viewer, "primary", !running);
    setReference->setText(comparing ? tr("このジョブを基準にする") : tr("このジョブを基準にΔEを比べる"));
    setStyledProperty(setReference, "link", !comparing);
    if (running) {
        place(stop, 0, 0, 2);
        place(viewer, 1, 0);
        place(folder, 1, 1);
        if (owned) {
            actionGrid->addWidget(showExecution, 2, 0, 1, 2, Qt::AlignLeft);
            showExecution->show();
        }
    } else if (comparing) {
        place(viewer, 0, 0, 2);
        place(setReference, 1, 0);
        place(reuse, 1, 1);
    } else {
        place(viewer, 0, 0, 2);
        place(reuse, 1, 0);
        place(folder, 1, 1);
        const bool ran =
            e && e->valid && e->status != RunState::Prepared && (!runStateActive(e->status) || e->orphaned);
        const bool unfinished = ran && e->status != RunState::Finished;
        int row = 2;
        if (e && externalRunWaiting(*e))
            place(registerRun, row++, 0, 2);
        if (unfinished)
            place(resume, row, 0);
        if (ran)
            place(next, row++, unfinished ? 1 : 0, unfinished ? 1 : 2);
        if (e && e->energy && !runStateActive(e->status)) {
            actionGrid->addWidget(setReference, row, 0, 1, 2, Qt::AlignLeft);
            setReference->show();
        }
    }
    stopComparing->setVisible(comparing);
}

void HistoryDetailView::updateLive(const QString &directory, RunState state, qint64 seconds) {
    if (!detail->isVisible())
        return;
    progress->showRun(directory, state);
    progressTiming->setText(
        tr("経過 %1 · %2 開始 · このウィンドウで実行中")
            .arg(elapsedClock(seconds), QDateTime::currentDateTime().addSecs(-seconds).toString("HH:mm")));
    if (auto *elapsed = findChild<QLabel *>("historyFact_elapsed"))
        elapsed->setText(elapsedClock(seconds));
}

void HistoryDetailView::updateActions(const HistoryEntry *e, const HistoryActionContext &ctx) {
    const bool exists = e && QFileInfo(e->directory).isDir();
    viewer->setEnabled(exists && !nwchemResultFiles(e->directory).isEmpty());
    folder->setEnabled(exists);
    reuse->setEnabled(exists && e->valid && ctx.editorFree);
    next->setEnabled(exists && e->valid);
    if (resume->isVisibleTo(detail) || !resume->isHidden()) {
        const auto key = exists ? e->directory + '|' + runStateKey(e->status) : QString();
        if (key != resumeKey) {
            resumeKey = key;
            resumeReason = tr("ジョブを選んでください。");
            if (exists)
                for (const auto &choice : restartChoices(e->directory))
                    if (choice.mode == "continue")
                        resumeReason = choice.reason;
        }
        resume->setEnabled(exists && ctx.editorFree && resumeReason.isEmpty());
        resume->setToolTip(!resumeReason.isEmpty() ? resumeReason
                                                   : tr("終わらなかった計算を、NWChemのデータベースに残った最"
                                                        "新の構造と分子軌道から続けます。新しい"
                                                        "ジョブとして実行します。"));
    }
    stop->setEnabled(exists && (ctx.owned ? ctx.activeRunState != RunState::Stopping
                                          : runStateActive(e->status) && runSupervised(e->manifest)));
    registerRun->setEnabled(exists && !ctx.hasCandidate);
    const bool unfinished = e && runStateActive(e->status);
    repair->setEnabled(exists && e->valid && e->orphaned && !ctx.owned);
    repairBox->setVisible(e && e->orphaned && !ctx.owned && !ctx.comparing);
    const bool remote = e && remoteRun(e->manifest);
    repair->setText(remote ? tr("再接続") : tr("記録を修復"));
    repairNote->setText(
        remote ? tr("リモートの計算を見張るプロセスが終了しています（PCの再起動など）。再接続すると、"
                    "実行先でジョブの状態を確かめ、終わっていれば結果を回収します。")
               : tr("このPCで「実行中」と記録されたまま、計算のプロセスが終了しています。記録を"
                    "「中断」に直し、ログからエネルギーを求めます。"));
    const bool movable = exists && e->valid && !ctx.owned && (!unfinished || e->orphaned);
    trash->setEnabled(movable);
    trash->setVisible(movable);
    trashNote->setText(
        movable      ? tr("ジョブフォルダーごとごみ箱へ移します（戻すときは、ごみ箱から戻します）。")
        : unfinished ? tr("実行中・稼働未確認のジョブはごみ箱へ移せません。停止してから操作して"
                          "ください。")
                     : tr("読めない記録のフォルダーは、ファイルマネージャーで確認してください。"));
    trashRow->setVisible(e && !ctx.comparing);
    setReference->setEnabled(e && historyReference(*e) &&
                             (!ctx.comparing || e->directory != ctx.referenceDirectory));
}

void HistoryDetailView::flushMemo() {
    memoTimer.stop();
    if (memoDirectory.isEmpty() || loadingMemo)
        return;
    emit memoSaveRequested(memoDirectory, memo->toPlainText().trimmed());
}

void HistoryDetailView::setMemoError(const QString &error) {
    if (error.isEmpty()) {
        memoStatus->hide();
    } else {
        memoStatus->setText(error);
        memoStatus->show();
    }
}

bool HistoryDetailView::eventFilter(QObject *watched, QEvent *event) {
    if (watched == memo && event->type() == QEvent::FocusOut)
        flushMemo();
    return QScrollArea::eventFilter(watched, event);
}
} // namespace mf
