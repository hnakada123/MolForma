// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/execution_panel.h"
#include "foundation/i18n.h"
#include "mcp/policy.h"
#include "model/settings.h"
#include "nwchem/nwchem.h"
#include "nwchem/nwchem_config.h"
#include "nwchem/nwchem_execution.h"
#include "nwchem/remote_execution.h"
#include "nwchem/run_record.h"
#include "ui/calculation_summary.h"
#include "ui/chain_dialog.h"
#include "ui/chrome_layouts.h"
#include "ui/editor_context.h"
#include "ui/execution_form.h"
#include "ui/line_icons.h"
#include "ui/queue_dialog.h"
#include "ui/remote_hosts_dialog.h"
#include "ui/run_dock.h"
#include "ui/run_progress.h"
#include "ui/settings_widgets.h"
#include "ui/theme.h"
#include <QtWidgets>
#include <cmath>

namespace mf {
namespace {
QLabel *caption(const QString &text) {
    auto *label = captionLabel(text);
    label->setWordWrap(true);
    return label;
}
QLabel *note(const QString &text) {
    auto *label = elidedNote(text);
    label->setToolTip(text);
    return label;
}
// The logical CPUs of this PC as cells, filled for those the run would use (all in the error color
// when it would use more than there are).
class CpuMeter : public QWidget {
  public:
    int used = 0;
    QSize sizeHint() const override {
        return {240, 12};
    }
    QSize minimumSizeHint() const override {
        return {60, 12};
    }

  protected:
    void paintEvent(QPaintEvent *) override {
        const int cpus = std::max(1, QThread::idealThreadCount());
        const int cells = std::min(cpus, 64); // Many CPUs: cells stand for shares of them.
        const ChromeColors c(palette());
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const double gap = 3, w = (width() - gap * (cells - 1)) / cells;
        const int filled = used > cpus ? cells : int(std::ceil(double(used) * cells / cpus));
        for (int i = 0; i < cells; ++i) {
            p.setPen(Qt::NoPen);
            p.setBrush(i < filled ? (used > cpus ? c.bad : c.accent) : c.segment);
            p.drawRoundedRect(QRectF(i * (w + gap), 0, w, height()), 2, 2);
        }
    }
};
} // namespace

ExecutionPanel::ExecutionPanel(EditorContext &editorServices, UiServices &uiServices,
                               WorkspaceActions &workspaceActions, ExecutionAccess &executionServices,
                               RunSession &runs, QWidget *parent)
    : QWidget(parent), editorContext(editorServices), uiContext(uiServices), workspace(workspaceActions),
      executionAccess(executionServices), session(runs), run(runs.run()), queue(runs.queue()) {
    setObjectName("executionTab");
    setAttribute(Qt::WA_StyledBackground);
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    // The calculation, saving it as a job and what to do when a run ends. Runs start from the
    // header's "計算を実行" (F5) and stop from its "停止", whatever the tab.
    toolbar = new QFrame;
    toolbar->setObjectName("executionToolbar");
    toolbar->setProperty("toolbar", true);
    auto *tools = new FlowLayout(toolbar, 10, 6);
    tools->setContentsMargins(12, 8, 12, 8);
    outer->addWidget(toolbar);
    auto *target = new QWidget;
    auto *targetLayout = new QHBoxLayout(target);
    targetLayout->setContentsMargins(0, 0, 0, 0);
    targetLayout->addWidget(caption(tr("対象の計算")));
    context = new QLabel;
    context->setObjectName("executionContext");
    context->setTextFormat(Qt::PlainText);
    targetLayout->addWidget(context);
    tools->addWidget(target);
    auto *toolGap = new QWidget;
    toolGap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    tools->addWidget(toolGap);
    openResults = new QCheckBox(tr("終了したら結果ビューアに読み込む"));
    openResults->setObjectName("executionOpenResults");
    openResults->setToolTip(
        tr("計算が終わると、ジョブフォルダーを「結果ビューア」に読み込みます（タブは切り替えません）。"
           "終了はステータスバーとデスクトップ通知でも知らせます。"));
    openResults->setChecked(uiContext.preference(Preference::openResults, true).toBool());
    connect(openResults, &QCheckBox::toggled, this,
            [this](bool on) { uiContext.setPreference(Preference::openResults, on); });
    tools->addWidget(openResults);
    prepare = new QPushButton(tr("ジョブとして保存"));
    prepare->setObjectName("executionPrepare");
    prepare->setIcon(lineIcon("apply"));
    prepare->setToolTip(tr("NWChemを起動せず、入力とプロジェクトを新しいジョブフォルダーに保存します"
                           "（別のPCで実行するときなど）。"));
    tools->addWidget(prepare);
    connect(prepare, &QPushButton::clicked, this, [this] { uiContext.safe([this] { saveBundle(); }); });
    enqueue = new QPushButton(tr("キューに追加"));
    enqueue->setObjectName("executionEnqueue");
    enqueue->setToolTip(tr("現在の分子と条件を保存し、順番に実行する計算へ登録します。"));
    tools->addWidget(enqueue);
    connect(enqueue, &QPushButton::clicked, this, [this] {
        uiContext.safe([this] {
            if (!enqueueCalculation().isEmpty())
                showQueue();
        });
    });
    queueButton = new QPushButton(tr("計算キュー"));
    queueButton->setObjectName("executionQueue");
    tools->addWidget(queueButton);
    connect(queueButton, &QPushButton::clicked, this, &ExecutionPanel::showQueue);
    connect(&queue, &NwchemQueue::changed, this,
            [this] { queueButton->setText(tr("計算キュー（待機 %n 件）", nullptr, queue.pending())); });
    connect(&session, &RunSession::bundleChanged, this, &ExecutionPanel::bundleChanged);
    auto *split = new QSplitter;
    split->setChildrenCollapsible(false);
    outer->addWidget(split, 1);

    // The settings of a run.
    auto *scroll = new QScrollArea;
    scroll->setObjectName("executionSettings");
    scroll->setProperty("canvas", true);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setMinimumWidth(420);
    form = new QWidget;
    form->setProperty("canvas", true);
    scroll->setWidget(form);
    auto *forms = new QVBoxLayout(form);
    forms->setContentsMargins(16, 16, 8, 16);
    forms->setSpacing(12);
    runningNote =
        new QLabel(tr("計算の実行中も分子や条件を編集できます。起動済みの計算には反映されません。"));
    runningNote->setObjectName("executionRunningNote");
    runningNote->setWordWrap(true);
    runningNote->hide();
    forms->addWidget(runningNote);
    settingsForm = new ExecutionForm(ExecutionForm::Scope::Project, "execution");
    forms->addWidget(settingsForm);
    connect(settingsForm, &ExecutionForm::changed, this, &ExecutionPanel::change);
    connect(settingsForm, &ExecutionForm::remoteHostsRequested, this, [this] {
        const auto s = executionSettings(editorContext.document());
        RemoteHostsDialog hosts(s["executable"].toString(), s["launcher"].toString(), this);
        hosts.select(s["remote"].toString());
        hosts.exec();
        refresh();
    });
    auto *memoryCell = new QWidget;
    auto *memoryLayout = new QVBoxLayout(memoryCell);
    memoryLayout->setContentsMargins(0, 0, 0, 0);
    memoryLayout->setSpacing(4);
    memoryLayout->addWidget(caption(tr("メモリ / MPIプロセス")));
    memory = new QSpinBox;
    memory->setObjectName("execution_memory");
    const auto memorySpec = nwchemSettingSpec("memory_mb");
    memory->setRange(memorySpec.minimum, memorySpec.maximum);
    memory->setSuffix(" MB");
    memory->setKeyboardTracking(false);
    memory->setToolTip(tr("NWChemの memory 指定です（「2 計算条件」と「4 入力プレビュー」の要約にも表示）。"
                          "実際の使用量の上限ではありません。"));
    memoryLayout->addWidget(memory);
    settingsForm->resourcesGrid()->addWidget(memoryCell, 1, 1);
    connect(memory, &QSpinBox::valueChanged, this, [this](int n) {
        if (busy || !editorContext.editable())
            return;
        uiContext.safe([&] {
            editorContext.edit(tr("NWChemメモリを変更"),
                               [&](Document &d) { setNwchemSetting(d, "memory_mb", n); });
        });
    });
    // What the run takes of this PC, under the resources.
    auto *usage = new QFrame;
    usage->setObjectName("executionUsage");
    auto *usageLayout = new QVBoxLayout(usage);
    usageLayout->setContentsMargins(12, 10, 12, 10);
    usageLayout->setSpacing(6);
    resources = new QLabel;
    resources->setObjectName("executionResources");
    resources->setWordWrap(true);
    usageLayout->addWidget(resources);
    auto *meter = new CpuMeter;
    meter->setObjectName("executionCpuMeter");
    cpuMeter = meter;
    usageLayout->addWidget(meter);
    memoryTotal = new QLabel;
    memoryTotal->setObjectName("executionMemoryTotal");
    memoryTotal->setWordWrap(true);
    usageLayout->addWidget(memoryTotal);
    settingsForm->resourcesCard()->body()->insertWidget(1, usage);
    forms->addStretch();
    split->addWidget(scroll);

    // The run, from its checks to its command.
    auto *rightScroll = new QScrollArea;
    rightScroll->setObjectName("executionRunScroll");
    rightScroll->setProperty("canvas", true);
    rightScroll->setWidgetResizable(true);
    rightScroll->setFrameShape(QFrame::NoFrame);
    auto *right = new QWidget;
    right->setObjectName("executionRun");
    right->setProperty("canvas", true);
    rightScroll->setWidget(right);
    auto *output = new QVBoxLayout(right);
    output->setContentsMargins(8, 16, 16, 16);
    output->setSpacing(12);
    checkCard = new StatusCard;
    checkCard->setObjectName("executionCheckCard");
    checkCard->headline()->setObjectName("executionCheckStatus");
    auto *check = checkCard->addRecheck("executionCheck", tr("実行ファイル・保存先などを確認し直します。"));
    connect(check, &QPushButton::clicked, this, &ExecutionPanel::refresh);
    checkList = new QVBoxLayout;
    checkList->setSpacing(4);
    checkCard->body()->addLayout(checkList);
    diagnostics = new QLabel;
    diagnostics->setObjectName("executionValidation");
    diagnostics->setTextFormat(Qt::PlainText);
    diagnostics->setWordWrap(true);
    diagnostics->setTextInteractionFlags(Qt::TextSelectableByMouse);
    checkCard->body()->addWidget(diagnostics);
    startHint = caption(tr("ヘッダーの「計算を実行」（F5）で、入力一式を新しいジョブフォルダーに保存して"
                           "NWChemを起動します。"));
    startHint->setObjectName("executionStartHint");
    checkCard->body()->addWidget(startHint);
    output->addWidget(checkCard);

    commandCard = new SettingsCard(tr("起動コマンド"));
    commandCard->setObjectName("executionCommandCard");
    commandCard->header()->insertWidget(1, note(tr("ジョブ名の日時・IDは保存時に決まります")), 1);
    auto *copyCommand = copyButton("executionCopyCommand", tr("起動コマンドをコピー"));
    commandCard->header()->addWidget(copyCommand);
    command = logView("executionCommand");
    command->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    command->setFixedHeight(command->fontMetrics().lineSpacing() * 5 + 14);
    commandCard->body()->addWidget(command);
    connect(copyCommand, &QToolButton::clicked, this, [this] {
        QApplication::clipboard()->setText(command->toPlainText());
        uiContext.showMessage(tr("起動コマンドをコピーしました。"), 5000);
    });
    output->addWidget(commandCard);
    // As tall as their contents; the room left is below them.
    for (QWidget *card : {static_cast<QWidget *>(checkCard), static_cast<QWidget *>(commandCard)})
        card->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);

    // The current or last run is in the run panel, which any tab can open.
    showRunLink = linkButton(tr("実行状況とログを表示"), "executionShowRun");
    showRunLink->setToolTip(tr("最後に保存・実行したジョブの状態・進み具合・ログを表示します。"));
    connect(showRunLink, &QPushButton::clicked, this, [this] { showRunPanel(); });
    auto *showRunRow = new QHBoxLayout;
    showRunRow->addStretch();
    showRunRow->addWidget(showRunLink);
    output->addLayout(showRunRow);
    output->addStretch();

    runDock = new RunDockPanel(uiContext, workspace, this);
    connect(runDock, &RunDockPanel::toggled, this, [this](bool shown) {
        if (shown)
            updateRun();
        emit runPanelToggled(shown);
    });
    connect(runDock, &RunDockPanel::stopRequested, this, &ExecutionPanel::confirmStop);
    connect(runDock, &RunDockPanel::restartRequested, this, &ExecutionPanel::restartRequested);
    connect(runDock, &RunDockPanel::historyRequested, this, &ExecutionPanel::historyRequested);
    connect(runDock, &RunDockPanel::resultsRequested, this, &ExecutionPanel::resultsRequested);

    split->addWidget(rightScroll);
    split->setStretchFactor(0, 5);
    split->setStretchFactor(1, 6);
    split->setSizes({600, 720});

    connect(&run, &NwchemRun::changed, this, [this] {
        if (run.state() != previousRunState) {
            const bool ended = runStateActive(previousRunState) && !run.active();
            previousRunState = run.state();
            refresh();
            if (ended)
                runEnded();
        } else
            updateRun();
    });
}

void ExecutionPanel::dockRunPanel(QSplitter *split) {
    runDock->dockTo(split);
}

void ExecutionPanel::showRunPanel(bool show) {
    runDock->showPanel(show);
}

bool ExecutionPanel::runPanelShown() const {
    return runDock->isShown();
}

void ExecutionPanel::showWorkspace() {
    runDock->showWorkspace();
}

void ExecutionPanel::resultsShown() {
    runDock->resultsShown();
}

QString ExecutionPanel::baseDirectory() const {
    return editorContext.baseDirectory();
}

void ExecutionPanel::change(const QString &key, const QJsonValue &value) {
    if (busy || !editorContext.editable() || executionSettings(editorContext.document()).value(key) == value)
        return;
    uiContext.safe([&] {
        editorContext.edit(tr("NWChem実行設定を変更"),
                           [&](Document &d) { setExecutionSetting(d, key, value); });
    });
}

void ExecutionPanel::commitPendingEdits() {
    // A stale tab first catches up, dropping typing that an eager refresh would have replaced.
    workspace.refreshPanel(this);
    if (auto *focused = QApplication::focusWidget(); focused && isAncestorOf(focused))
        focused->clearFocus();
    settingsForm->commitEnvironment();
}

void ExecutionPanel::showField(const QString &key) {
    QWidget *target = key == "memory_mb" ? static_cast<QWidget *>(memory) : settingsForm->field(key);
    if (target)
        target->setFocus(Qt::OtherFocusReason);
}

void ExecutionPanel::saveBundle() {
    if (!editorContext.editable() || run.active())
        fail(tr("候補・整形・実行中は入力一式を保存できません。"));
    commitPendingEdits();
    if (const auto check = executionAccess.runCheck())
        check(editorContext.document(), baseDirectory());
    session.saveBundle(editorContext.document(), baseDirectory());
    updateRun();
}

void ExecutionPanel::startCalculation() {
    if (!editorContext.editable() || run.active())
        fail(tr("候補・整形・実行中は新しい計算を開始できません。"));
    commitPendingEdits();
    if (!authorizeCalculation())
        return;
    runDock->setCloseOnResults(false);
    runDock->selectOutputChannel();
    session.startRun(editorContext.document(), baseDirectory());
    showRunPanel();
}

bool ExecutionPanel::authorizeCalculation() {
    if (const auto check = executionAccess.runCheck())
        check(editorContext.document(), baseDirectory());
    // The executable, launcher, environment and additional input choose what runs: values that came
    // from a file, the history, an autosave copy or MCP run only once the user confirmed them.
    if (!executionAccess.mayChooseExecutionSettings() && !executionAccess.untrustedExecution().isEmpty()) {
        if (!executionAccess.mayConfirmExecution())
            fail(tr("実行先・NWChem実行ファイル・MPIランチャー・追加の環境変数・NWChemの追加入力に、利用者が"
                    "MolFormaで入力・確認していない値があります（MCP経由の変更や、プロジェクト・履歴・"
                    "自動保存の読込による）。MCPからはこの設定で実行できません。"
                    "利用者が「2 計算条件」「3 実行設定」タブで設定を確認してください。"));
        if (!confirmExecution())
            return false;
        executionAccess.trustCurrentExecution();
    }
    return true;
}

QString ExecutionPanel::enqueueCalculation(const QueueChain &chain) {
    if (!editorContext.editable())
        fail(tr("候補を確定・取消し、整形の終了後に実行できます。"));
    commitPendingEdits();
    if (!authorizeCalculation())
        return {};
    return session.enqueue(editorContext.document(), baseDirectory(), executionAccess.runCheck(), chain);
}

QStringList ExecutionPanel::enqueueChain(const QString &from, const QString &structure,
                                         const QStringList &steps, bool endFrequencies) {
    if (!editorContext.editable())
        fail(tr("候補を確定・取消し、整形の終了後に実行できます。"));
    if (steps.isEmpty())
        fail(tr("登録する計算を選んでください。"));
    commitPendingEdits();
    if (!authorizeCalculation())
        return {};
    return session.enqueueChain(editorContext.document(), baseDirectory(), from, structure, steps,
                                endFrequencies, executionAccess.runCheck());
}

void ExecutionPanel::showChainDialog() {
    if (auto *existing = findChild<QDialog *>("calculationChainDialog")) {
        existing->show();
        existing->raise();
        return;
    }
    auto *dialog = new CalculationChainDialog(
        editorContext, uiContext, queue,
        [this](const QString &from, const QString &structure, const QStringList &steps, bool endFrequencies) {
            return enqueueChain(from, structure, steps, endFrequencies);
        },
        this);
    connect(dialog, &CalculationChainDialog::queueRequested, this, &ExecutionPanel::showQueue);
    dialog->show();
}

void ExecutionPanel::showQueue() {
    if (auto *existing = findChild<QDialog *>("calculationQueueDialog")) {
        existing->show();
        existing->raise();
        return;
    }
    auto *dialog = new CalculationQueueDialog(queue, run, uiContext, this);
    connect(dialog, &CalculationQueueDialog::chainRequested, this, &ExecutionPanel::showChainDialog);
    connect(dialog, &CalculationQueueDialog::stopRequested, this, &ExecutionPanel::confirmStop);
    dialog->show();
}

QStringList ExecutionPanel::enqueueGeometries(const QVector<Document> &geometries, bool frequencies) {
    if (!editorContext.editable())
        fail(tr("候補を確定・取消し、整形の終了後に実行できます。"));
    commitPendingEdits();
    if (!authorizeCalculation())
        return {};
    const auto directories = session.enqueueGeometries(editorContext.document(), baseDirectory(), geometries,
                                                       frequencies, executionAccess.runCheck());
    showQueue();
    return directories;
}

bool ExecutionPanel::confirmExecution() {
    // A person started the run: confirm in a dialog that MCP cannot see or press.
    const auto &d = editorContext.document();
    const auto settings = protectedExecution(d);
    const auto report = validateExecution(d, baseDirectory(), false);
    // Show where a name or relative path leads (for example a program beside the project file).
    const auto program = [](const QString &value, const QString &found) {
        return found.isEmpty() || found == value ? value : tr("%1（%2）").arg(value, found);
    };
    QStringList environment;
    for (const auto &row : settings["environment"].toArray())
        if (row.toObject()["enabled"].toBool())
            environment << row.toObject()["name"].toString() + "=" + row.toObject()["value"].toString();
    QStringList extra;
    for (const auto *key : {"extra_input", "extra_tasks"})
        if (const auto text = settings[key].toString().trimmed(); !text.isEmpty())
            extra << (QString(key) == "extra_input" ? tr("追加入力（タスクの前）")
                                                    : tr("追加入力（入力の末尾）")) +
                         '\n' + text;
    QMessageBox box(
        QMessageBox::Warning, tr("実行設定の確認"),
        tr("実行先・実行ファイル・ランチャー・環境変数・NWChemの追加入力に、MolFormaで入力・確認していない"
           "値があります（プロジェクト・履歴・自動保存の読込やMCPによる変更）。これらの設定は任意の"
           "プログラムを起動できます。内容を確認し、信頼できる場合だけ実行してください。"
           "この設定で実行しますか？"),
        QMessageBox::Yes | QMessageBox::No, this);
    box.setInformativeText(
        tr("実行先: %1\n実行ファイル: %2\nランチャー: %3\n環境変数: %4\nNWChemの追加入力: %5")
            .arg(settings["remote"].toString().isEmpty()
                     ? tr("このPC")
                     : tr("%1（%2）").arg(settings["remote"].toString(), report.remote),
                 program(settings["executable"].toString(), report.executable),
                 program(settings["launcher"].toString(), report.launcher),
                 environment.isEmpty() ? tr("なし") : environment.join(", "),
                 extra.isEmpty() ? tr("なし") : tr("あり（「4 入力プレビュー」で確認）")));
    if (!extra.isEmpty())
        box.setDetailedText(extra.join("\n\n"));
    box.setTextFormat(Qt::PlainText); // Paths and values from a file are shown as written.
    box.setDefaultButton(QMessageBox::No);
    box.setProperty("mcpProtected", true);
    return box.exec() == QMessageBox::Yes;
}

void ExecutionPanel::confirmStop() {
    if (!run.active()) {
        uiContext.showMessage(tr("実行中の計算はありません。"), 5000);
        return;
    }
    if (QMessageBox::question(this, tr("計算の停止"),
                              tr("実行中のNWChemを停止しますか？途中までのログと出力は保存先に残ります。"),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes)
        run.stop();
}

void ExecutionPanel::startFromMenu() {
    workspace.refreshPanel(this, true); // The tab may be stale while another one is shown.
    if (!startable) {
        workspace.showPanel(this);
        uiContext.showMessage(
            run.active() ? tr("計算を実行中です。")
                         : tr("計算を開始できません。「3 実行設定」の「実行前の確認」を見てください。"),
            10000);
        return;
    }
    startCalculation();
}

void ExecutionPanel::refresh() {
    if (busy)
        return;
    QScopedValueRollback guard(busy, true);
    const auto &d = editorContext.displayDocument();
    const auto s = executionSettings(d);
    const auto ec = executionConfig(d);
    // One state of the Preferences for the form, the checks, the command and the preview of this refresh.
    const auto environment = executionEnvironment();
    settingsForm->setSettings(s, environment);
    {
        const QSignalBlocker blocker(memory);
        memory->setValue(nwchemConfig(d).memoryMb);
    }
    const bool editable = editorContext.editable();
    settingsForm->setEnabled(editable);
    const int ranks = ec.mode == ExecutionMode::Mpi ? ec.mpiRanks : 1;
    const int threads = std::max(ec.ompThreads, ec.blasThreads);
    const int cpus = QThread::idealThreadCount();
    // A remote run uses the CPUs of its destination, not those of this PC.
    const bool remote = !ec.remote.isEmpty();
    static_cast<CpuMeter *>(cpuMeter)->used = ranks * threads;
    cpuMeter->update();
    cpuMeter->setVisible(!remote);
    resources->setText(remote ? tr("CPU  %1（起動数 %2 × OpenMP %3 / BLAS %4）· 実行先「%5」で使います")
                                    .arg(ranks * threads)
                                    .arg(ranks)
                                    .arg(ec.ompThreads)
                                    .arg(ec.blasThreads)
                                    .arg(ec.remote)
                              : tr("CPU  %1 / %2 論理CPU（起動数 %3 × OpenMP %4 / BLAS %5）")
                                    .arg(ranks * threads)
                                    .arg(cpus)
                                    .arg(ranks)
                                    .arg(ec.ompThreads)
                                    .arg(ec.blasThreads));
    setStyledProperty(resources, "bad", !remote && ranks * threads > cpus);
    memoryTotal->setText(tr("NWChemメモリ合計の目安  %1 MB（%2 × %3 MB）")
                             .arg(qint64(ranks) * memory->value())
                             .arg(ranks)
                             .arg(memory->value()));
    const auto report = validateExecution(d, baseDirectory(), true, environment);
    // The checks one per row, then the messages they do not cover.
    while (auto *item = checkList->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    QStringList covered;
    const ChromeColors colors(palette());
    for (const auto &c : report.checks) {
        auto *row = new QWidget;
        auto *layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 2, 0, 2);
        layout->setSpacing(8);
        auto *icon = new QLabel;
        icon->setPixmap(
            lineIcon(c.ok ? "check" : "error", c.ok ? colors.good : colors.bad).pixmap(QSize(16, 16)));
        layout->addWidget(icon);
        auto *label = new QLabel(c.label);
        label->setMinimumWidth(130);
        layout->addWidget(label);
        auto *detail = new ElidedLabel(c.detail);
        detail->setToolTip(c.detail);
        detail->setProperty(c.ok ? "muted" : "bad", true);
        layout->addWidget(detail, 1);
        checkList->addWidget(row);
        if (!c.error.isEmpty())
            covered << c.error;
    }
    // Under a field only what it does not say itself: where a name was found in PATH, or why it
    // was not found. A path stays in the checks at the right. A remote run looks for neither here.
    for (const auto &key : {"executable", "launcher"})
        settingsForm->setFound(key, {}, true);
    for (const auto &key : {"executable", "launcher"})
        for (const auto &c : report.checks)
            if (c.key == key) {
                const auto value = s[key].toString();
                const bool named = !value.contains('/') && !value.contains('\\');
                settingsForm->setFound(key,
                                       !c.ok   ? c.detail
                                       : named ? tr("✓ PATHから: %1").arg(c.detail)
                                               : QString(),
                                       c.ok);
            }
    QStringList messages;
    if (!editable)
        messages << tr("候補を確定・取消し、整形の終了後に実行できます。");
    for (const auto &e : report.errors)
        if (!covered.contains(e))
            messages << tr("エラー: %1").arg(e);
    for (const auto &w : report.warnings)
        messages << tr("確認: %1").arg(w);
    bool portable = false;
    bool runnable = report.errors.isEmpty();
    const auto showPreview = [&](const ExecutionPlan &preview) {
        command->setPlainText(remote ? remoteJobPreview(d, environment) : executionCommand(preview));
        // A remote run shows its whole job.sh.
        command->setFixedHeight(command->fontMetrics().lineSpacing() * (remote ? 14 : 5) + 14);
        portable = true;
    };
    if (runnable) {
        try {
            showPreview(executionPreviewPlan(d, baseDirectory(), true, environment));
        } catch (const std::exception &strictError) {
            runnable = false;
            try {
                showPreview(executionPreviewPlan(d, baseDirectory(), false, environment));
                messages << tr("実行前の確認: %1").arg(QString::fromUtf8(strictError.what()));
            } catch (const std::exception &e) {
                command->setPlainText(tr("起動設定を作成できません:\n%1").arg(QString::fromUtf8(e.what())));
            }
        }
    } else {
        try {
            showPreview(executionPreviewPlan(d, baseDirectory(), false, environment));
        } catch (const std::exception &e) {
            command->setPlainText(tr("起動設定を作成できません:\n%1").arg(QString::fromUtf8(e.what())));
        }
    }
    diagnostics->setText(messages.join('\n'));
    diagnostics->setVisible(!messages.isEmpty());
    setStyledProperty(diagnostics, "bad", !runnable || !editable);
    prepare->setEnabled(editable && !run.active() && portable);
    enqueue->setEnabled(editable && runnable && portable);
    startable = editable && !run.active() && runnable && portable;
    const int problems = report.errors.size() + int(!editable) + int(runnable != report.errors.isEmpty());
    checkCard->setState(run.active() ? StatusCard::Waiting
                        : startable  ? (report.warnings.isEmpty() ? StatusCard::Ok : StatusCard::Warning)
                        : !editable  ? StatusCard::Waiting
                                     : StatusCard::Error,
                        run.active() ? tr("実行中です")
                        : startable  ? (report.warnings.isEmpty() ? tr("実行できます")
                                                                  : tr("実行できます（確認 %n 件）", nullptr,
                                                                       int(report.warnings.size())))
                        : !editable  ? tr("候補・整形の完了待ち")
                                     : tr("実行できません（%n 件）", nullptr, std::max(1, problems)));
    startHint->setText(
        remote ? tr("ヘッダーの「計算を実行」（F5）で、入力一式を新しいジョブフォルダーに保存し、"
                    "実行先「%1」へ複写して投入します。終わると結果を同じジョブフォルダーへ回収します。")
                     .arg(s["remote"].toString())
               : tr("ヘッダーの「計算を実行」（F5）で、入力一式を新しいジョブフォルダーに保存して"
                    "NWChemを起動します。"));
    startHint->setVisible(startable);
    context->setText(calculationBrief(d));
    updateRun();
}

void ExecutionPanel::updateRun() {
    const auto &saved = session.currentBundle();
    showRunLink->setVisible(!saved.directory.isEmpty());
    const bool stoppable = run.active() && run.state() != RunState::Stopping;
    prepare->setVisible(!run.active());
    runningNote->setVisible(run.active());
    if (run.active()) {
        startable = false;
        prepare->setEnabled(false);
    }
    const qint64 seconds = run.elapsedSeconds();
    emit runDisplayChanged(run.active(), tr("実行中 %1").arg(elapsedClock(seconds)), stoppable);
    runDock->updateRun(saved, run, resultSummary);
}

void ExecutionPanel::runEnded() {
    const auto directory = run.plan().directory;
    runDock->notifyEnded(directory, run.state());
    resultSummary.clear();
    runDock->setCloseOnResults(run.state() == RunState::Finished && runPanelShown());
    if (run.state() == RunState::Failed) { // Why it failed stays in sight.
        if (QFileInfo(jobFile(directory, JobFile::errors)).size() > 0)
            runDock->selectErrorChannel();
        showRunPanel();
    }
    emit runFinished(directory, openResults->isChecked() && run.state() == RunState::Finished);
}

void ExecutionPanel::setResultSummary(const QString &directory, const QString &summary) {
    if (directory != run.plan().directory)
        return;
    resultSummary = summary;
    updateRun();
    if (!resultSummary.isEmpty())
        uiContext.showMessage(tr("計算が終了しました: %1").arg(resultSummary), 60000);
}

void ExecutionPanel::stopEditing() {
    busy = true;
    run.disconnect(this);
    queue.disconnect(this);
    session.disconnect(this);
}

void ExecutionPanel::applyChromeStyle() {
    const auto pal = palette();
    const QString rules = settingsRules() + R"(
        #executionTab { background: @window; }
        #executionUsage { background: @window; border: 1px solid @line; border-radius: 8px; }
        QLabel#executionRunningNote { background: @tint; color: @accentText; border-radius: 8px; padding: 8px 12px; }
    )";
    setStyleSheet(chromeRules(rules, pal));
    runDock->applyChromeStyle();
}
} // namespace mf
