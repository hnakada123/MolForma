// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/run_dock.h"
#include "foundation/i18n.h"
#include "model/settings.h"
#include "nwchem/nwchem_restart.h"
#include "nwchem/remote_execution.h"
#include "nwchem/result_files.h"
#include "nwchem/run_diagnostics.h"
#include "nwchem/run_record.h"
#include "ui/chrome_layouts.h"
#include "ui/line_icons.h"
#include "ui/run_progress.h"
#include "ui/settings_widgets.h"
#include "ui/theme.h"
#include <QtWidgets>
#include <algorithm>

namespace mf {
namespace {
QLabel *caption(const QString &text) {
    auto *label = captionLabel(text);
    label->setWordWrap(true);
    return label;
}
// What the run panel adds to the state pill of an ended run.
QString endedDetail(RunState state) {
    switch (state) {
    case RunState::Cancelled:
        return tr("途中までのログと出力は保存先に残っています。");
    case RunState::TimedOut:
        return tr("制限時間に達しました。途中までのログと出力は保存先に残っています。");
    case RunState::Finished:
        return tr("終了コード0");
    default:
        return {};
    }
}
// The run in the status bar, whatever the tab.
QString statusBarText(RunState state) {
    switch (state) {
    case RunState::Starting:
        return tr("NWChemを起動中");
    case RunState::Running:
        return tr("NWChem実行中");
    case RunState::Stopping:
        return tr("NWChemを停止中");
    case RunState::Cancelled:
        return tr("最後の計算: 停止");
    case RunState::TimedOut:
        return tr("最後の計算: 時間制限");
    case RunState::Failed:
        return tr("最後の計算: 失敗");
    case RunState::Finished:
        return tr("最後の計算: 終了（コード0）");
    default:
        return runStateName(state);
    }
}
// How a run ended, in the message when it does.
QString endedMessage(RunState state) {
    switch (state) {
    case RunState::Finished:
        return tr("計算が終了しました（終了コード0）");
    case RunState::Failed:
        return tr("計算が失敗しました");
    case RunState::Cancelled:
        return tr("計算を停止しました");
    case RunState::TimedOut:
        return tr("計算が制限時間で停止しました");
    default:
        return tr("計算が終了しました");
    }
}
} // namespace

RunDockPanel::RunDockPanel(UiServices &uiServices, WorkspaceActions &workspaceActions, QWidget *parent)
    : QFrame(parent), uiContext(uiServices), workspace(workspaceActions) {
    // Below the tabs, whatever the tab, which give up its height so that it hides nothing: its title
    // with the state of the run, then the run at the left and its log, at the width of the window,
    // beside it.
    setObjectName("runPanel");
    setAttribute(Qt::WA_StyledBackground);
    hide();
    panelHeight = uiContext.preference(Preference::runPanelHeight, 0).toInt();
    auto *panel = new QVBoxLayout(this);
    panel->setContentsMargins(14, 4, 12, 12);
    panel->setSpacing(4);
    auto *head = new QHBoxLayout;
    head->setSpacing(8);
    auto *title = new QLabel(tr("実行状況とログ")); // The name of every way to open it.
    title->setObjectName("runPanelTitle");
    title->setProperty("cardTitle", true);
    head->addWidget(title);
    statePill = new QLabel;
    statePill->setObjectName("executionStatePill");
    head->addWidget(statePill);
    timing = mutedLabel();
    timing->setObjectName("executionTiming");
    timing->setWordWrap(false);
    head->addWidget(timing);
    head->addStretch();
    maximize = new QToolButton;
    maximize->setObjectName("runPanelMaximize");
    maximize->setProperty("flat", true);
    maximize->setCheckable(true);
    head->addWidget(maximize);
    connect(maximize, &QToolButton::clicked, this, [this](bool on) {
        panelFull = on;
        place();
    });
    auto *close = new QToolButton;
    close->setObjectName("runPanelClose");
    close->setIcon(lineIcon("close"));
    close->setProperty("flat", true);
    close->setToolTip(tr("閉じる（実行は続きます）"));
    close->setAccessibleName(tr("実行状況を閉じる"));
    head->addWidget(close);
    panel->addLayout(head);
    connect(close, &QToolButton::clicked, this, [this] { showPanel(false); });

    auto *columns = new QHBoxLayout;
    columns->setSpacing(10);
    panel->addLayout(columns, 1);
    runCard = new SettingsCard({});
    runCard->setObjectName("executionRunCard");
    runCard->setAccessibleName(tr("実行状況"));
    runCard->layout()->setContentsMargins(14, 10, 14, 10);
    // The folder and the progress scroll where tasks are many; the actions stay in sight.
    auto *detailScroll = new QScrollArea;
    detailScroll->setObjectName("executionRunDetails");
    detailScroll->setWidgetResizable(true);
    detailScroll->setFrameShape(QFrame::NoFrame);
    detailScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *details = new QWidget;
    details->setObjectName("executionRunDetailsPage");
    auto *detail = new QVBoxLayout(details);
    detail->setContentsMargins(0, 0, 0, 0);
    detail->setSpacing(7);
    auto *folder = new QHBoxLayout;
    folder->setSpacing(6);
    location = new QLabel;
    location->setObjectName("executionLocation");
    location->setProperty("mono", true);
    location->setProperty("muted", true);
    location->setWordWrap(true);
    location->setTextFormat(Qt::PlainText);
    location->setTextInteractionFlags(Qt::TextSelectableByMouse);
    folder->addWidget(location, 1);
    openFolder = new QPushButton;
    openFolder->setObjectName("executionOpenFolder");
    openFolder->setIcon(lineIcon("folder"));
    openFolder->setToolTip(tr("保存先を開く"));
    openFolder->setAccessibleName(tr("保存先を開く"));
    folder->addWidget(openFolder, 0, Qt::AlignTop);
    detail->addLayout(folder);
    // A run on a remote destination: where, its job there and how it stands.
    remoteLine = new QLabel;
    remoteLine->setObjectName("executionRemote");
    remoteLine->setWordWrap(true);
    remoteLine->setTextFormat(Qt::PlainText);
    remoteLine->setTextInteractionFlags(Qt::TextSelectableByMouse);
    remoteLine->hide();
    detail->addWidget(remoteLine);
    state = new QLabel;
    state->setObjectName("executionState");
    state->setWordWrap(true);
    state->setTextFormat(Qt::PlainText);
    detail->addWidget(state);
    diagnosisSetting = new QPushButton(tr("診断に関係する設定を開く"));
    diagnosisSetting->setObjectName("executionDiagnosisSetting");
    detail->addWidget(diagnosisSetting);
    connect(diagnosisSetting, &QPushButton::clicked, this, [this] {
        for (const auto &item : RunRecord(currentRunManifest).diagnostics())
            if (!item.setting.isEmpty()) {
                workspace.showSetting(item.owner(), item.setting);
                break;
            }
    });
    continueRun = new QPushButton(restartLabel("continue"));
    continueRun->setObjectName("executionContinue");
    continueRun->setToolTip(
        tr("終わらなかった計算を、NWChemのデータベースに残った最新の構造と分子軌道から続けます。"
           "新しいジョブとして実行します。"));
    detail->addWidget(continueRun);
    connect(continueRun, &QPushButton::clicked, this,
            [this] { uiContext.safe([this] { emit restartRequested(currentDirectory, "continue"); }); });
    progress = new RunProgress("execution", 4);
    detail->addWidget(progress);
    detail->addStretch();
    detailScroll->setWidget(details);
    runCard->body()->addWidget(detailScroll, 1);
    auto *actions = new FlowLayout(nullptr, 6, 6);
    viewResults = new QPushButton(tr("結果ビューアへ"));
    viewResults->setObjectName("executionResults");
    auto *history = new QPushButton(tr("履歴で見る"));
    history->setObjectName("executionHistory");
    // While it runs, the same stop as the header's (asking first).
    stopRun = new QPushButton(lineIcon("stop"), tr("停止…"));
    stopRun->setObjectName("executionStopRun");
    stopRun->setProperty("danger", true);
    stopRun->setToolTip(tr("実行中のNWChemを停止します（確認あり）。"));
    stopRun->hide();
    connect(stopRun, &QPushButton::clicked, this, &RunDockPanel::stopRequested);
    for (auto *b : {viewResults, history, stopRun})
        actions->addWidget(b);
    runCard->body()->addLayout(actions);
    connect(openFolder, &QPushButton::clicked, this, [this] {
        uiContext.safe([this] {
            uiContext.checkMcpPath(currentDirectory);
            QDesktopServices::openUrl(QUrl::fromLocalFile(currentDirectory));
        });
    });
    connect(history, &QPushButton::clicked, this, [this] { emit historyRequested(currentDirectory); });
    connect(viewResults, &QPushButton::clicked, this, [this] { emit resultsRequested(currentDirectory); });
    columns->addWidget(runCard);

    auto *logCard = new SettingsCard({});
    logCard->setObjectName("executionLogCard");
    logCard->setAccessibleName(tr("ログ"));
    logCard->layout()->setContentsMargins(12, 8, 12, 12);
    logCard->layout()->setSpacing(6);
    logChannel = new QComboBox;
    logChannel->setObjectName("executionLogChannel");
    logChannel->addItem(tr("標準出力（末尾128 KiB）"), JobFile::output);
    logChannel->addItem(tr("標準エラー（末尾128 KiB）"), JobFile::errors);
    channelButtons =
        new ChoiceButtons(logChannel, ChoiceButtons::Segments, {tr("標準出力"), tr("標準エラー")});
    // As the files of "履歴": the channel, the file and how much of it, following its end, and copy.
    logCard->header()->insertWidget(1, channelButtons);
    logName = caption({});
    logName->setObjectName("executionLogName");
    logName->setWordWrap(false);
    logName->setProperty("mono", true);
    logCard->header()->insertWidget(2, logName);
    follow = new QCheckBox(tr("追尾"));
    follow->setObjectName("executionFollow");
    follow->setChecked(true);
    follow->setToolTip(tr("ログが増えるたびに最後の行を表示します。"));
    logCard->header()->addWidget(follow);
    auto *copyLog = copyButton("executionCopyLog", tr("表示中のログをコピー"));
    logCard->header()->addWidget(copyLog);
    connect(logChannel, &QComboBox::currentIndexChanged, this, [this] {
        if (isShown())
            appendLog(currentDirectory);
    });
    log = logView("executionLog");
    log->setPlaceholderText(tr("まだ実行していません。計算を実行すると、ここにNWChemの出力を表示します。"));
    connect(follow, &QCheckBox::toggled, this, [this](bool on) {
        if (on)
            log->verticalScrollBar()->setValue(log->verticalScrollBar()->maximum());
    });
    log->setMinimumHeight(60);
    logCard->body()->addWidget(log, 1);
    connect(copyLog, &QToolButton::clicked, this,
            [this] { QApplication::clipboard()->setText(log->toPlainText()); });
    columns->addWidget(logCard, 1);

    runStatus = new QToolButton;
    runStatus->setObjectName("runStatusButton");
    runStatus->setAutoRaise(true);
    runStatus->setToolTip(tr("実行状況とログの表示を切り替えます。"));
    runStatus->hide();
    uiContext.addStatusWidget(runStatus);
    connect(runStatus, &QToolButton::clicked, this, [this] { showPanel(!isShown()); });
}

void RunDockPanel::dockTo(QSplitter *split) {
    dock = split;
    if (!dock)
        return;
    dock->addWidget(this);
    // The tabs take what the window gains or loses.
    dock->setStretchFactor(0, 1);
    dock->setStretchFactor(1, 0);
    dock->installEventFilter(this);
    connect(dock, &QSplitter::splitterMoved, this, [this] {
        panelHeight = height();
        uiContext.setPreference(Preference::runPanelHeight, panelHeight);
    });
}

void RunDockPanel::showPanel(bool show) {
    if (show) {
        this->show();
        place();
    } else {
        closeOnResults = panelFull = false;
        this->hide();
        if (dock && dock->widget(0))
            dock->widget(0)->show();
    }
    emit toggled(show);
}

bool RunDockPanel::isShown() const {
    return !isHidden();
}

void RunDockPanel::showWorkspace() {
    if (!dock || !dock->widget(0) || !dock->widget(0)->isHidden())
        return;
    if (panelTight)
        showPanel(false);
    else {
        panelFull = false;
        place();
    }
}

void RunDockPanel::resultsShown() {
    if (closeOnResults)
        showPanel(false);
}

void RunDockPanel::setCloseOnResults(bool close) {
    closeOnResults = close;
}

void RunDockPanel::selectOutputChannel() {
    logChannel->setCurrentIndex(0);
}

void RunDockPanel::selectErrorChannel() {
    logChannel->setCurrentIndex(logChannel->findData(JobFile::errors));
}

void RunDockPanel::place() {
    if (!dock || !dock->widget(0))
        return;
    auto *tabs = dock->widget(0);
    const int total = dock->height();
    const int room = total - dock->handleWidth() - tabs->minimumHeight();
    const int wanted = std::min(panelHeight > 0 ? panelHeight : std::clamp(total * 3 / 8, 200, 300), room);
    // A window too low for both: the panel takes the place of the tabs until a tab is asked for.
    panelTight = room < 200;
    const bool full = panelFull || panelTight;
    maximize->setVisible(!panelTight);
    maximize->setChecked(full);
    maximize->setIcon(lineIcon(full ? "collapse" : "expand"));
    const auto label = full ? tr("元の高さに戻す") : tr("全面に広げる");
    maximize->setToolTip(label);
    maximize->setAccessibleName(label);
    tabs->setVisible(!full);
    if (!full)
        dock->setSizes({total - wanted, wanted});
}

bool RunDockPanel::eventFilter(QObject *watched, QEvent *event) {
    if (watched == dock && event->type() == QEvent::Resize && isShown())
        place();
    return QFrame::eventFilter(watched, event);
}

void RunDockPanel::updateRun(const ExecutionPlan &saved, const NwchemRun &run, const QString &resultSummary) {
    channelButtons->sync();
    currentDirectory = saved.directory;
    currentRunManifest = run.plan().manifest;
    const bool showingRun = saved.directory == run.plan().directory && !saved.directory.isEmpty();
    // The pill names the state: the text adds what it does not say.
    QStringList lines;
    if (showingRun) {
        lines << endedDetail(run.state());
        if (run.state() == RunState::Finished)
            lines << (!resultSummary.isEmpty()
                          ? tr("結果: %1（「結果ビューア」に読み込みました）").arg(resultSummary)
                          : tr("結果は「結果ビューアへ」で確認できます。"));
        lines << translated(run.message());
        lines << runDiagnosisLines(run.plan().manifest);
        lines.removeAll(QString());
    }
    const auto stateText = showingRun ? lines.join('\n')
                           : saved.directory.isEmpty()
                               ? tr("未実行")
                               : tr("入力一式を保存しました（NWChemは起動していません）。");
    if (state->text() != stateText)
        state->setText(stateText);
    bool hasSetting = false;
    for (const auto &item : RunRecord(run.plan().manifest).diagnostics())
        hasSetting |= !item.setting.isEmpty();
    diagnosisSetting->setVisible(showingRun && !run.active() && hasSetting);
    // A run that did not end leaves NWChem's database: the calculation can go on from it.
    const bool unfinished =
        showingRun && (run.state() == RunState::Failed || run.state() == RunState::Cancelled ||
                       run.state() == RunState::TimedOut);
    if (const auto key = unfinished ? saved.directory + '|' + runStateKey(run.state()) : QString();
        key != continueKey) {
        continueKey = key;
        continuable = false;
        if (unfinished)
            for (const auto &choice : restartChoices(saved.directory))
                continuable |= choice.mode == "continue" && choice.available();
    }
    continueRun->setVisible(unfinished && continuable);
    const auto remoteText = remoteRunText(saved.manifest);
    remoteLine->setText(remoteText);
    remoteLine->setVisible(!remoteText.isEmpty());
    const auto remote = RunRecord(saved.manifest).remote();
    const bool unreachable = remote && !remote->message.isEmpty();
    setStyledProperty(remoteLine, "bad", unreachable);
    location->setText(displayPath(saved.directory));
    location->setToolTip(saved.directory);
    location->setVisible(!saved.directory.isEmpty());
    const auto kind = showingRun ? runStateKind(run.state()) : runStateKind(RunState::Prepared);
    statePill->setText(showingRun                  ? runStateName(run.state())
                       : saved.directory.isEmpty() ? QString()
                                                   : runStateName(RunState::Prepared));
    statePill->setVisible(!statePill->text().isEmpty());
    setStyledProperty(statePill, "state", kind);
    const qint64 seconds = run.elapsedSeconds();
    timing->setText(!showingRun ? QString()
                    : run.active()
                        ? tr("経過 %1 · %2 開始")
                              .arg(elapsedClock(seconds))
                              .arg(QDateTime::currentDateTime().addSecs(-seconds).toString("HH:mm"))
                        : tr("所要 %1").arg(elapsedClock(seconds)));
    openFolder->setVisible(!saved.directory.isEmpty());
    viewResults->setEnabled(!saved.directory.isEmpty() && !nwchemResultFiles(saved.directory).isEmpty());
    // The next step once a run has ended well.
    const bool nextStep = showingRun && run.state() == RunState::Finished;
    setStyledProperty(viewResults, "primary", nextStep);
    const bool stoppable = run.active() && run.state() != RunState::Stopping;
    stopRun->setVisible(run.active());
    stopRun->setEnabled(stoppable);
    state->setVisible(!run.active() && !state->text().isEmpty());

    // Always visible in the status bar, whatever the tab.
    if (!run.plan().directory.isEmpty()) {
        runStatus->setText(
            QString("%1%2 · %3")
                .arg(run.active() ? "▶ " : "", statusBarText(run.state()))
                .arg(run.active() ? elapsedClock(seconds) : QFileInfo(run.plan().directory).fileName()));
        runStatus->show();
    }
    if (!isShown())
        return;
    if (showingRun)
        progress->showRun(saved.directory, run.state());
    else
        progress->clear();
    appendLog(saved.directory);
}

void RunDockPanel::appendLog(const QString &directory) {
    constexpr qint64 tail = 128 * 1024;
    const QString path =
        directory.isEmpty() ? QString() : QDir(directory).filePath(logChannel->currentData().toString());
    logName->setText(directory.isEmpty() ? QString()
                                         : tr("%1 · 末尾 128 KiB").arg(logChannel->currentData().toString()));
    QFile file(path);
    const bool readable = !path.isEmpty() && file.open(QIODevice::ReadOnly);
    if (path != logPath || !readable || file.size() < logOffset) {
        // Another job, channel or a rewritten file: start again from its last 128 KiB.
        logPath = path;
        logOffset = -1;
        logDecoder = QStringDecoder(QStringDecoder::Utf8);
        log->clear();
    }
    if (!readable)
        return;
    auto *bar = log->verticalScrollBar();
    const bool atEnd = follow->isChecked() || bar->value() == bar->maximum();
    QString added;
    if (logOffset < 0) {
        const bool truncated = file.size() > tail;
        if (truncated)
            file.seek(file.size() - tail);
        added = (truncated ? tr("…ログの末尾を表示しています。全文は保存先にあります。\n") : QString()) +
                QString(logDecoder.decode(file.read(tail)));
        logOffset = file.size();
    } else if (file.size() > logOffset) {
        file.seek(logOffset);
        const auto chunk = file.read(std::min<qint64>(file.size() - logOffset, 4 * tail));
        logOffset += chunk.size();
        added = logDecoder.decode(chunk);
    }
    if (added.isEmpty())
        return;
    // Insert at the end without touching the user's selection, then keep at most 128 Ki characters.
    QTextCursor cursor(log->document());
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(added);
    if (log->document()->characterCount() > tail) {
        QTextCursor head(log->document());
        head.setPosition(int(log->document()->characterCount() - tail));
        head.movePosition(QTextCursor::EndOfBlock);
        head.setPosition(0, QTextCursor::KeepAnchor);
        head.removeSelectedText();
    }
    if (atEnd)
        bar->setValue(bar->maximum());
}

void RunDockPanel::notifyEnded(const QString &directory, RunState runState) {
    const auto message = QString("%1: %2").arg(endedMessage(runState), QFileInfo(directory).fileName());
    QApplication::alert(QWidget::window()); // Taskbar attention while MolForma is in the background.
    if (!isActiveWindow() && QSystemTrayIcon::isSystemTrayAvailable() &&
        QSystemTrayIcon::supportsMessages()) {
        if (!tray) {
            const auto icon = QApplication::windowIcon();
            tray = new QSystemTrayIcon(icon.isNull() ? style()->standardIcon(QStyle::SP_ComputerIcon) : icon,
                                       this);
            connect(tray, &QSystemTrayIcon::messageClicked, this, [this] {
                if (auto *win = QWidget::window()) {
                    win->showNormal();
                    win->raise();
                    win->activateWindow();
                }
            });
            trayHideTimer.setSingleShot(true);
            trayHideTimer.setInterval(15000);
            connect(&trayHideTimer, &QTimer::timeout, tray, &QSystemTrayIcon::hide);
        }
        tray->show();
        tray->showMessage("MolForma", message, QSystemTrayIcon::Information, 10000);
        trayHideTimer.start();
    }
}

void RunDockPanel::applyChromeStyle() {
    const auto pal = palette();
    const QString rules = settingsRules() + R"(
        #runPanel { background: @window; border: none; border-top: 1px solid @line; }
        QScrollArea#executionRunDetails, #executionRunDetailsPage { background: @base; border: none; }
        QLabel#executionStatePill { border-radius: 10px; padding: 2px 9px; font-weight: bold; }
        QLabel[tile="true"] { background: @window; border: 1px solid @line; border-radius: 8px; padding: 4px 6px; }
    )";
    const auto pills = pillRules("QLabel#executionStatePill", "state", ChromeColors(pal));
    setStyleSheet(chromeRules(rules, pal) + pills);
    // Wide enough for the four criteria in a row, with a scroll bar beside them.
    runCard->setFixedWidth(progress->criteriaWidth() + 30 + style()->pixelMetric(QStyle::PM_ScrollBarExtent));
}
} // namespace mf
