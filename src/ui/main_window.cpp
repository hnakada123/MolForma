// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/main_window.h"
#include "editing/chemistry.h"
#include "editing/coordinates.h"
#include "editing/library.h"
#include "editing/stereochemistry.h"
#include "foundation/i18n.h"
#include "model/settings.h"
#include "nwchem/history.h"
#include "nwchem/nwchem.h"
#include "nwchem/nwchem_execution.h"
#include "ui/calculation_panel.h"
#include "ui/candidate_controls.h"
#include "ui/conformer_set_dialog.h"
#include "ui/coordinates_panel.h"
#include "ui/editor_chrome.h"
#include "ui/execution_panel.h"
#include "ui/figure_export.h"
#include "ui/help_dialogs.h"
#include "ui/history_panel.h"
#include "ui/input_preview_panel.h"
#include "ui/line_icons.h"
#include "ui/molecule_panel.h"
#include "ui/preferences_dialog.h"
#include "ui/project_controller.h"
#include "ui/results_panel.h"
#include "ui/setting_navigation.h"
#include "ui/theme.h"
#include "ui/workspace_controller.h"
#include "ui/workspace_header.h"
#include "ui/xtb_dialog.h"
#include <QtWidgets>

namespace mf {
MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent), settings(userPreferences()), storage(settings), chemistry(session), runs(this) {
    setObjectName("mainWindow");
    setAcceptDrops(true);
    resize(1380, 900);
    setMinimumSize(900, 620);
    projects = new ProjectController(
        this, *this, *this, settings, storage, undo,
        {.loadDocument = [this](const Document &d) { loadDocument(d); },
         .commitPendingSettings = [this] { commitPendingSettings(); },
         .refreshTitle = [this] { refreshTitle(); },
         .refreshAll = [this] { refresh(); },
         .orientView =
             [this](bool threeD) {
                 if (threeD) {
                     view->setAngles(-25, 25, 0);
                     view->fit();
                     emit view->orientationChanged(); // The rotation sliders follow.
                 } else
                     view->viewFrom(2);
             },
         .showMoleculeTab = [this] { workspaceTabs->setCurrentWidget(moleculePage); },
         .openResultFile =
             [this](const QString &file) {
                 workspaceTabs->setCurrentWidget(results);
                 results->openFile(file);
             },
         .openResultDirectory =
             [this](const QString &dir) {
                 workspaceTabs->setCurrentWidget(results);
                 results->openDirectory(dir);
             },
         .loadPartFile = [this](const QString &resource) { moleculePage->loadPartFile(resource); }});
    buildUi();
    buildMenus();
    connect(workspaceTabs, &QTabWidget::currentChanged, this, &MainWindow::panelChanged);
    connect(&chemistry, &ChemistryJob::ready, this, &MainWindow::chemistryReady);
    connect(&chemistry, &ChemistryJob::failed, this, &MainWindow::chemistryFailed);
    connect(&chemistry, &ChemistryJob::changed, this, [this] {
        moleculePage->setWorkerRunning(chemistryRunning());
        refresh();
    });
    connect(&storage, &DocumentStorage::autosaveRequested, this, &MainWindow::autosave);
    // Commands change the document in undo()/redo(); refresh once the stack index (and so the
    // Undo/Redo texts) has moved. Saving only changes the title.
    connect(&session, &EditorSession::changed, this, &MainWindow::refresh);
    connect(&session, &EditorSession::applied, this,
            [this](const Document &before, const Document &after, bool remote, EditorSession::Change change) {
                using Origin = ExecutionTrust::Origin;
                executionTrust.documentChanged(before, after,
                                               change == EditorSession::Change::Reset     ? Origin::Load
                                               : change == EditorSession::Change::History ? Origin::History
                                               : remote || mcp.depth > 0                  ? Origin::Mcp
                                                                                          : Origin::User);
                moleculePage->pruneSelection(after);
            });
    connect(&session, &EditorSession::historyMoved, this,
            [this](bool isUndo, const QString &name, const Document &before, const Document &after) {
                announceHistory(isUndo ? tr("元に戻しました") : tr("やり直しました"), name, before, after);
            });
    connect(&undo, &QUndoStack::cleanChanged, this, &MainWindow::refreshTitle);
    Document initial;
    if (settings.value(Preference::startupWater, false).toBool())
        placeTemplate(initial, findTemplate("skeleton:water"), Vec::Zero());
    applyExecutionPreferences(initial);
    session.reset(initial);
    QTimer::singleShot(0, view, &MoleculeView::fit);
    const auto saved = settings.value(Preference::windowGeometry).toByteArray();
    if (!saved.isEmpty())
        restoreGeometry(saved);
}

MainWindow::~MainWindow() {
    // A normal end (window closed, or MCP's standard input closed) leaves nothing to recover.
    projects->removeAutosave();
    storage.close();
    results->cancelLoad();
    moleculePage->stopEditing();
    calculation->stopEditing();
    execution->stopEditing();
    runs.shutdown();
    cancelWorker();
    session.disconnect(this);
    undo.disconnect(this); // ~QUndoStack signals while clearing, after later members are gone.
}

void MainWindow::showMessage(const QString &message, int timeout) {
    statusBar()->showMessage(message, timeout);
}

void MainWindow::addStatusWidget(QWidget *widget) {
    statusBar()->addPermanentWidget(widget);
}

void MainWindow::safe(const std::function<void()> &operation) {
    try {
        operation();
    } catch (const std::exception &e) {
        const QString message = QString::fromUtf8(e.what());
        statusBar()->showMessage(message, 15000);
        QMessageBox box(QMessageBox::Warning, tr("操作できません"), message, QMessageBox::Ok, this);
        box.setTextFormat(Qt::PlainText); // Messages quote file names and file contents.
        box.exec();
    }
}

QStringList MainWindow::untrustedExecution() const {
    Document preferred;
    applyExecutionPreferences(preferred);
    return executionTrust.untrusted(document(), protectedExecution(preferred));
}

void MainWindow::checkMcpPath(const QString &path) const {
    if (mcp.policy && mcp.depth > 0)
        mcp.policy->checkPath(path);
}

bool MainWindow::outsideMcpFolders(const QString &path) const {
    if (!mcp.policy || !mcp.policy->restricted())
        return false;
    try {
        mcp.policy->checkPath(path);
    } catch (const std::exception &) {
        return true;
    }
    return false;
}

RunSession::Check MainWindow::runCheck() const {
    if (!mcp.policy || mcp.depth == 0)
        return {};
    // A copy: a queued calculation is checked again at its turn, after the request.
    return [policy = *mcp.policy](const Document &document, const QString &base) {
        policy.checkRun(document, base);
    };
}

void MainWindow::loadDocument(const Document &d) {
    cancelWorker();
    moleculePage->setSelection({});
    session.reset(d, mcp.depth > 0);
    refreshPanel(moleculePage);
    view->fit();
}

bool MainWindow::replaceUnsavedDocument(const Document &d) {
    if (!confirmDiscard())
        return false;
    storage.setPath({});
    loadDocument(d);
    undo.resetClean();
    return true;
}

void MainWindow::announceHistory(const QString &verb, const QString &name, const Document &from,
                                 const Document &to) {
    // One Undo/Redo covers the molecule and the settings of every tab: say which tab changed,
    // so undoing in "1 分子" does not silently revert a setting the user cannot see.
    // Compared member by member: the lists the edit left alone are shared and compare at once.
    const auto rest = [](QJsonObject data) {
        for (const auto *key : {"nwchem", "nwchem_execution", "job"})
            data.remove(key);
        return data;
    };
    const bool structure = from.atoms() != to.atoms() || from.bonds() != to.bonds() ||
                           from.residues() != to.residues() || from.parts() != to.parts() ||
                           from.centers() != to.centers() || from.pointCharges() != to.pointCharges() ||
                           from.chains() != to.chains() || rest(from.data()) != rest(to.data());
    QWidget *page = nullptr;
    if (structure)
        page = moleculePage;
    else if (from.data()["nwchem_execution"] != to.data()["nwchem_execution"])
        page = execution;
    else
        page = calculation; // Calculation conditions, charge and multiplicity.
    const bool elsewhere = workspaceTabs && workspaceTabs->currentWidget() != page;
    statusBar()->showMessage(elsewhere
                                 ? tr("%1: %2（「%3」の内容）")
                                       .arg(verb, name, workspaceTabs->tabText(workspaceTabs->indexOf(page)))
                                 : QString("%1: %2").arg(verb, name),
                             elsewhere ? 10000 : 5000);
}

void MainWindow::edit(const QString &name, const std::function<void(Document &)> &operation, bool preview) {
    if (chemistryRunning())
        fail(tr("整形処理の完了または中止後に編集してください。"));
    if (!session.edit(name, operation, preview, mcp.depth > 0))
        return;
    if (preview)
        statusBar()->showMessage(tr("候補を確認して確定してください。"), 8000);
    else {
        if (!moleculePage->keepsSelection())
            setSelection({});
        statusBar()->showMessage(name, 5000);
    }
}

void MainWindow::confirmCandidate() {
    const auto name = session.candidateName();
    if (session.confirm(mcp.depth > 0)) {
        if (!moleculePage->keepsSelection())
            setSelection({});
        statusBar()->showMessage(name, 5000);
    }
}

void MainWindow::cancelCandidate() {
    session.cancel();
    statusBar()->showMessage(tr("変更候補を取り消しました。"), 4000);
}

void MainWindow::remoteHistory(const QString &action) {
    if (chemistryRunning())
        fail(tr("整形処理の完了または中止後に操作してください。"));
    if (action == "confirm" || action == "cancel") {
        if (!hasCandidate())
            fail(tr("変更候補がありません。"));
        if (action == "confirm")
            confirmCandidate();
        else
            cancelCandidate();
    } else
        session.navigate(action);
}

const AtomIds &MainWindow::selection() const {
    // Child panels can read the editor context while the molecular workspace is being built.
    static const AtomIds empty;
    return moleculePage ? moleculePage->selection() : empty;
}

void MainWindow::setSelection(const AtomIds &ids) {
    moleculePage->setSelection(ids);
}

void MainWindow::showCoordinateTable() {
    moleculePage->showCoordinateTable();
}

void MainWindow::showPanel(QWidget *panel) {
    execution->showWorkspace();
    workspaceTabs->setCurrentWidget(panel);
}

void MainWindow::showSetting(SettingTarget target, const QString &setting, const QString &group) {
    if (!group.isEmpty())
        target = SettingTarget::Calculation;
    showPanel(workspaceTabs->widget(workspaceTab(target)));
    if (target == SettingTarget::Calculation) {
        if (!group.isEmpty())
            calculation->showDetailGroup(group);
        else if (!setting.isEmpty())
            calculation->showField(setting);
    } else if (target == SettingTarget::Execution && !setting.isEmpty())
        execution->showField(setting);
}

void MainWindow::showInputLine(int line) {
    showPanel(inputPreview);
    if (line >= 0)
        inputPreview->showLine(line);
}

void MainWindow::commitPendingSettings() {
    execution->commitPendingEdits();
    if (auto *focused = QApplication::focusWidget())
        focused->clearFocus();
}

QWidget *MainWindow::currentPanel() const {
    return workspaceTabs->currentWidget();
}

int MainWindow::currentPanelIndex() const {
    return workspaceTabs->currentIndex();
}

void MainWindow::setPanelDiagnostics(QWidget *panel, bool error, const QString &tip) {
    const int index = workspaceTabs->indexOf(panel);
    if (index >= 0) {
        workspaceTabs->tabBar()->setTabTextColor(index,
                                                 error ? errorColor(QMainWindow::palette()) : QColor());
        workspaceTabs->setTabToolTip(index, tip);
    }
    workspaceHeader->syncWorkflowSteps();
}

void MainWindow::setRunPanelShown(bool shown) {
    if (runPanelAction)
        runPanelAction->setChecked(shown);
}

void MainWindow::trustCurrentExecution() {
    executionTrust.confirm(document());
}

void MainWindow::buildUi() {
    auto *central = new QWidget;
    auto *outer = new QVBoxLayout(central);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    setCentralWidget(central);
    workspaceTabs = new QTabWidget;
    workspaceTabs->setObjectName("workspaceTabs");
    workspaceTabs->setDocumentMode(true);
    // The workflow steps of the header switch the tabs, so their own bar stays hidden.
    workspaceTabs->tabBar()->hide();
    // Set here, as otherwise the tallest page would leave the run panel no room; a page lower than it
    // asks for fits as in a low window.
    workspaceTabs->setMinimumHeight(400);
    auto *workspaceSplit = new QSplitter(Qt::Vertical);
    workspaceSplit->setObjectName("workspaceSplit");
    workspaceSplit->setChildrenCollapsible(false);
    workspaceSplit->setHandleWidth(6);
    workspaceSplit->addWidget(workspaceTabs);
    outer->addWidget(workspaceSplit, 1);

    moleculePage = new MoleculePanel(*this, *this, *this, this);
    view = moleculePage->canvas();
    coordinates = moleculePage->coordinatePanel();
    workspaceTabs->addTab(moleculePage, tr("1 分子"));
    connect(moleculePage, &MoleculePanel::openRequested, this, [this] { projects->open(); });
    connect(moleculePage, &MoleculePanel::downloadRequested, this,
            [this] { safe([this] { projects->downloadPdb(); }); });

    calculation = new CalculationPanel(*this, *this, *this, this);
    workspaceTabs->addTab(calculation, tr("2 計算条件"));

    execution = new ExecutionPanel(*this, *this, *this, *this, runs, this);
    // The header and the menu follow the run and its panel.
    connect(execution, &ExecutionPanel::runDisplayChanged, this, &MainWindow::showRun);
    connect(execution, &ExecutionPanel::runPanelToggled, this, &MainWindow::setRunPanelShown);
    workspaceTabs->addTab(execution, tr("3 実行設定"));
    execution->dockRunPanel(workspaceSplit);
    connect(workspaceTabs, &QTabWidget::currentChanged, execution, &ExecutionPanel::showWorkspace);

    inputPreview = new InputPreviewPanel(
        *this, *this, *this, [this](const QString &setting) { return calculation->sectionTitle(setting); },
        this);
    connect(inputPreview, &InputPreviewPanel::badgeChanged, this,
            [this](bool failed, const QString &tip) { setPanelDiagnostics(inputPreview, failed, tip); });
    connect(inputPreview, &InputPreviewPanel::settingsCommitRequested, this,
            &MainWindow::commitPendingSettings);
    workspaceTabs->addTab(inputPreview, tr("4 入力プレビュー"));

    results = new ResultsPanel(*this, *this, *this, this);
    workspaceTabs->addTab(results, tr("結果ビューア"));

    calculationHistory = new HistoryPanel(*this, *this, runs.run(), this);
    workspaceTabs->addTab(calculationHistory, tr("履歴"));

    new WorkspaceController(*this, *calculation, *execution, *calculationHistory, *results);
    connect(workspaceTabs, &QTabWidget::currentChanged, this, [this](int index) {
        auto *page = workspaceTabs->widget(index);
        if (page == inputPreview) {
            execution->commitPendingEdits();
            refreshPanel(inputPreview, true);
        } else
            refreshPanel(page);
    });

    workspaceHeader = new WorkspaceHeader(workspaceTabs, this);
    connect(workspaceHeader, &WorkspaceHeader::stepRequested, this,
            [this](int index) { showPanel(workspaceTabs->widget(index)); });
    connect(workspaceHeader, &WorkspaceHeader::undoRequested, this, [this] {
        safe([this] {
            if (session.candidate())
                cancelCandidate();
            else
                undo.undo();
        });
    });
    connect(workspaceHeader, &WorkspaceHeader::redoRequested, this, [this] {
        safe([this] {
            if (!session.candidate())
                undo.redo();
        });
    });
    connect(workspaceHeader, &WorkspaceHeader::runPanelToggleRequested, this,
            [this] { execution->showRunPanel(!execution->runPanelShown()); });
    connect(workspaceHeader, &WorkspaceHeader::stopRequested, this, [this] { execution->confirmStop(); });
    outer->insertWidget(0, workspaceHeader->widget());

    candidateBar = new CandidateControls(false);
    connect(candidateBar, &CandidateControls::confirmRequested, this,
            [this] { safe([this] { confirmCandidate(); }); });
    connect(candidateBar, &CandidateControls::cancelRequested, this, &MainWindow::cancelCandidate);
    outer->addWidget(candidateBar);
    connect(workspaceTabs, &QTabWidget::currentChanged, this, [this] {
        const bool showBar =
            session.candidate().has_value() && workspaceTabs->currentWidget() != moleculePage;
        if (showBar)
            candidateBar->refresh(session.candidateName(), atomChanges(document(), *session.candidate()));
        candidateBar->setVisible(showBar);
    });

    // The document in brief at the left of the status bar; a message takes its place while shown.
    summary = new QLabel;
    summary->setObjectName("documentSummary");
    statusBar()->addWidget(summary, 1);
    // Hidden explicitly while a message is shown: the status bar alone shows its widgets again when
    // it lays them out anew (as the run status at its right appears), under the message.
    connect(statusBar(), &QStatusBar::messageChanged, summary,
            [this](const QString &message) { summary->setVisible(message.isEmpty()); });
    connect(workspaceTabs, &QTabWidget::currentChanged, this, [this] {
        if (!refreshing)
            refreshSummary();
    });
}

void MainWindow::buildMenus() {
    auto *file = menuBar()->addMenu(tr("ファイル"));
    // Every command has an icon; options that are switched on or chosen show their check mark instead.
    auto action = [&](QMenu *m, const QString &text, const QKeySequence &key, const QString &icon, auto fn) {
        auto *a = m->addAction(text);
        if (!icon.isEmpty())
            a->setIcon(lineIcon(icon));
        if (!key.isEmpty())
            a->setShortcut(key);
        connect(a, &QAction::triggered, this, [this, fn] { safe(fn); });
        return a;
    };
    const QList<QAction *> documentActions{
        action(file, tr("新規"), QKeySequence::New, "new", [this] { projects->newDocument(); }),
        action(file, tr("開く…"), QKeySequence::Open, "folder", [this] { projects->open(); }),
        action(file, tr("PDBからダウンロード…"), {}, "import", [this] { projects->downloadPdb(); }),
        action(file, tr("PubChemから取得…"), {}, "import", [this] { projects->downloadPubchem(); }),
        action(file, tr("SMILESから作成…"), {}, "ring", [this] { moleculePage->importSmiles(); })};
    for (int i = 0; i < documentActions.size(); ++i)
        documentActions[i]->setObjectName(QStringList{"newAction", "openAction", "downloadPdbAction",
                                                      "downloadPubchemAction", "smilesAction"}[i]);
    auto *recentMenu = file->addMenu(tr("最近使ったファイル"));
    recentMenu->setObjectName("recentMenu");
    recentMenu->setIcon(lineIcon("recent"));
    projects->bindRecentMenu(recentMenu);
    action(file, tr("SMILESから断片を追加…"), {}, "ringAdd",
           [this] { moleculePage->addFragmentFromSmiles(); });
    action(file, tr("ファイルから断片を追加…"), {}, "import",
           [this] { moleculePage->addFragmentFromFile(); });
    file->addSeparator();
    auto *saveAction =
        action(file, tr("プロジェクトを保存"), QKeySequence::Save, "save", [this] { projects->save(); });
    auto *saveAsAction = action(file, tr("名前を付けて保存…"), QKeySequence::SaveAs, "saveAs",
                                [this] { projects->save(true); });
    action(file, tr("構造を書き出す…"), {}, "export", [this] { projects->exportFile(); });
    action(file, tr("分子全体をXYZでコピー"), {}, "copy", [this] {
        if (resolveCandidate())
            QApplication::clipboard()->setText(document().xyz());
    });
    action(file, tr("XYZを貼り付けて置き換え…"), {}, "paste", [this] {
        bool ok;
        const QString text = QInputDialog::getMultiLineText(
            this, tr("XYZを貼り付けて置き換え"),
            tr("原子数、コメント、元素と座標（Å）。今の構造を置き換える候補を作ります。"),
            QApplication::clipboard()->text(), &ok);
        if (ok) {
            auto next = xyzStructure(text);
            // Like the coordinate table, keep calculation/execution settings and the envelope.
            edit(tr("XYZを読込"), [next](Document &d) { replaceCoordinateStructure(d, next); }, true);
            view->fit();
        }
    });
    file->addSeparator();
    action(file, tr("終了"), QKeySequence::Quit, "quit", [this] { close(); });

    auto *editMenu = menuBar()->addMenu(tr("編集"));
    undoAction = action(editMenu, tr("元に戻す"), QKeySequence::Undo, "undo", [this] {
        if (session.candidate())
            cancelCandidate();
        else
            undo.undo();
    });
    undoAction->setObjectName("undoAction");
    auto *redo = redoAction = action(editMenu, tr("やり直す"), QKeySequence::Redo, "redo", [this] {
        if (!session.candidate())
            undo.redo();
    });
    redo->setObjectName("redoAction");
    redo->setShortcuts({QKeySequence("Ctrl+Y"), QKeySequence("Ctrl+Shift+Z")});
    // Candidate keys work in every tab; editing keys only while the focus is in "1 分子", so text
    // fields keep their own keys and Delete in other tables never deletes atoms.
    confirmAction = action(editMenu, tr("変更を確定"), QKeySequence("Ctrl+Return"), "check", [this] {
        if (!session.candidate())
            fail(tr("確定する変更候補がありません。"));
        confirmCandidate();
    });
    confirmAction->setObjectName("confirmAction");
    // Listed as Ctrl+Enter like the candidate buttons; the main Return key works the same.
    confirmAction->setShortcuts({QKeySequence("Ctrl+Enter"), QKeySequence("Ctrl+Return")});
    action(editMenu, tr("候補を取消・選択を解除"), QKeySequence(Qt::Key_Escape), "close", [this] {
        if (session.candidate())
            cancelCandidate();
        else
            setSelection({});
        moleculePage->cancelGrowth();
    })->setObjectName("escapeAction");
    editMenu->addSeparator();
    moleculePage->addEditActions(editMenu);
    // Preferences hold the executable, launcher and environment: only the user may change them.
    auto *preferencesAction =
        action(editMenu, tr("環境設定…"), QKeySequence::Preferences, "settings", [this] { preferences(); });
    preferencesAction->setObjectName("preferencesAction");
    preferencesAction->setProperty("mcpProtected", true);

    // Checks and transformations of the whole structure.
    auto *toolsMenu = menuBar()->addMenu(tr("ツール"));
    action(toolsMenu, tr("構造を検査…"), {}, "inspect", [this] {
        moleculePage->showReport();
    })->setObjectName("reportAction");
    action(toolsMenu, tr("点群・対称化…"), {}, "symmetry", [this] {
        moleculePage->symmetryDialog();
    })->setObjectName("symmetryAction");
    action(toolsMenu, tr("Z-matrix（内部座標）…"), {}, "angle", [this] {
        moleculePage->zMatrixDialog();
    })->setObjectName("zMatrixAction");
    action(toolsMenu, tr("配座探索…"), {}, "newman", [this] {
        bool ok;
        const int count =
            QInputDialog::getInt(this, tr("配座探索"),
                                 tr("回転可能な結合をランダムに回して力場で最適化し、エネルギーの低い"
                                    "配座を探します（MMFF94、使えない場合UFF）。\n残す配座の数"),
                                 10, 1, 100, 1, &ok);
        if (ok)
            runWorker("conformers", {}, {}, count);
    })->setObjectName("conformerAction");
    action(toolsMenu, tr("配座セット…"), {}, "newman", [this] {
        conformerSetDialog()->show();
    })->setObjectName("conformerSetAction");
    auto *regenerate = action(toolsMenu, tr("3Dを再生成"), {}, "cube", [this] { runWorker("regenerate"); });
    regenerate->setObjectName("regenerateAction");
    regenerate->setToolTip(tr("結合から3D座標を作り直し、力場で整えます。結果は候補として表示します。"));
    action(toolsMenu, tr("構造を比較・重ね合わせ…"), {}, "compare", [this] {
        moleculePage->compareDialog();
    })->setObjectName("compareAction");
    auto *solvation =
        action(toolsMenu, tr("溶媒和殻を配置…"), {}, "sphere", [this] { moleculePage->solvationDialog(); });
    solvation->setObjectName("solvationAction");
    solvation->setToolTip(tr("水などの溶媒分子を、選択した原子または分子全体のまわりに置きます。"));
    auto *xtb = action(toolsMenu, tr("xTBで構造を最適化…"), {}, "cube", [this] { xtbDialog(); });
    xtb->setObjectName("xtbAction");
    xtb->setToolTip(tr("外部のxtbプログラム（GFN-xTB）で構造を最適化します。金属錯体にも使えます。"));

    // NWChem runs from any tab, not only from the button in "3 実行設定".
    auto *calculationMenu = menuBar()->addMenu(tr("計算"));
    auto *runAction = action(calculationMenu, tr("計算を実行"), QKeySequence(Qt::Key_F5), "play",
                             [this] { execution->startFromMenu(); });
    runAction->setObjectName("runCalculationAction");
    stopAction = action(calculationMenu, tr("計算を停止…"), {}, "stop", [this] { execution->confirmStop(); });
    stopAction->setObjectName("stopCalculationAction");
    stopAction->setEnabled(execution->running()); // ExecutionPanel follows the run.
    runPanelAction = action(calculationMenu, tr("実行状況とログ"), QKeySequence("Ctrl+Shift+L"), {},
                            [this] { execution->showRunPanel(!execution->runPanelShown()); });
    runPanelAction->setObjectName("runPanelAction");
    runPanelAction->setCheckable(true);
    action(calculationMenu, tr("ジョブとして保存"), {}, "newFolder", [this] {
        workspaceTabs->setCurrentWidget(execution);
        execution->saveBundle();
    })->setObjectName("saveBundleAction");
    calculationMenu->addSeparator();
    action(calculationMenu, tr("結果ファイルを開く…"), {}, "chart", [this] {
        workspaceTabs->setCurrentWidget(results);
        if (auto *open = results->findChild<QAbstractButton *>("resultsOpen"))
            open->click();
    });
    action(calculationMenu, tr("計算の履歴"), {}, "history",
           [this] { workspaceTabs->setCurrentWidget(calculationHistory); });

    auto *viewMenu = menuBar()->addMenu(tr("表示"));
    moleculePage->addViewActions(viewMenu);
    // The tabs with the icons of the header's steps; results and history are not steps.
    auto *tabsMenu = viewMenu->addMenu(lineIcon("tabs"), tr("タブを表示"));
    for (int i = 0; i < workspaceTabs->count(); ++i) {
        const auto *page = workspaceTabs->widget(i);
        const bool step = page != results && page != calculationHistory;
        auto *a = action(tabsMenu, workspaceTabs->tabText(i), QKeySequence(QString("Ctrl+%1").arg(i + 1)),
                         step              ? ""
                         : page == results ? "chart"
                                           : "history",
                         [this, i] { workspaceTabs->setCurrentIndex(i); });
        a->setObjectName(QString("showTab%1Action").arg(i + 1));
        if (step)
            a->setIcon(stepIcon(i + 1));
    }
    viewMenu->addSeparator();
    action(viewMenu, tr("3D画面を画像で書き出す…"), {}, "image", [this] {
        if (document().isEmpty())
            fail(tr("表示する構造がありません。"));
        const auto path = exportViewImage(
            this, *this, view->size(), view->devicePixelRatioF(), tr("3D画面を画像で保存"), "molecule.png",
            [this](int scale, ImageBackground bg) { return view->renderImage(scale, bg); });
        if (!path.isEmpty())
            statusBar()->showMessage(tr("画像を保存しました: %1").arg(path), 8000);
    })->setObjectName("exportViewImageAction");
    action(viewMenu, tr("画面をPNGで書き出す…"), {}, "image", [this] {
        QString p = QFileDialog::getSaveFileName(this, tr("画面を保存"), "molforma.png", "PNG (*.png)");
        if (p.isEmpty())
            return;
        if (!p.endsWith(".png", Qt::CaseInsensitive))
            p += ".png";
        checkMcpPath(p);
        savePngImage(grab().toImage(), p);
    });

    auto *help = menuBar()->addMenu(tr("ヘルプ"));
    action(help, tr("操作ガイド・マニュアル"), QKeySequence::HelpContents, "book", [this] {
        showManual();
    })->setObjectName("manualAction");
    action(help, tr("キーボードショートカット一覧"), {}, "keyboard", [this] {
        showShortcuts();
    })->setObjectName("shortcutsAction");
    action(help, tr("MolFormaについて"), {}, "info", [this] {
        QMessageBox::about(
            this, "MolForma",
            tr("MolForma %1\nNWChem向けの分子作成・計算入力・実行・結果表示（Qt6 / C++）\n"
               "作者: Hiroshi Nakada\n"
               "ライセンス: GNU GPL バージョン2以降\n"
               "化学ファイル・力場: Open Babel\n立体判定・残基認識（RDKit）: %2\n3D描画: %3")
                .arg(MOLFORMA_VERSION, hasStereochemistryBackend() ? tr("有効") : tr("無効"),
                     view->rendererName() == "vtk" ? tr("VTK（OpenGL）") : tr("QPainter（CPU）")));
    });

    // The header's document menu and run button, and the "表示" button over the 3D view.
    auto *documentMenu = new QMenu(this);
    documentMenu->addActions(documentActions.mid(0, 4)); // New, Open, Download from PDB, from PubChem.
    documentMenu->addMenu(recentMenu);
    documentMenu->addAction(documentActions[4]); // From SMILES.
    documentMenu->addSeparator();
    documentMenu->addAction(saveAction);
    documentMenu->addAction(saveAsAction);
    workspaceHeader->setDocumentMenu(documentMenu);
    workspaceHeader->setRunAction(runAction);
    applyChromeStyle();
}

void MainWindow::refresh() {
    if (!moleculePage)
        return;
    refreshing = true;
    const bool showBar = session.candidate().has_value() && workspaceTabs->currentWidget() != moleculePage;
    candidateBar->refresh(session.candidateName(),
                          showBar ? atomChanges(document(), *session.candidate()) : AtomChanges{});
    candidateBar->setVisible(showBar);
    // Undo/Redo show the operation they act on, and are off while there is none.
    workspaceHeader->setUndoState(session.candidate().has_value(), undo.canUndo(), undo.undoText(),
                                  undo.canRedo(), undo.redoText());
    if (undoAction) {
        undoAction->setEnabled(session.candidate() || undo.canUndo());
        redoAction->setEnabled(!session.candidate() && undo.canRedo());
        confirmAction->setEnabled(session.candidate().has_value());
        undoAction->setText(session.candidate() ? tr("候補を取消")
                            : undo.canUndo()    ? tr("元に戻す: %1").arg(undo.undoText())
                                                : tr("元に戻す"));
        redoAction->setText(undo.canRedo() ? tr("やり直す: %1").arg(undo.redoText()) : tr("やり直す"));
    }
    refreshSummary();
    refreshTitle();
    refreshing = false;
    refreshPanels();
}

void MainWindow::refreshSummary() {
    const auto &d = displayDocument();
    // In the result viewer and the history the molecule is not the one shown: name it.
    const auto *page = workspaceTabs->currentWidget();
    summary->setText(tr("%1%2 · %3 原子 · %4 結合 · 電荷 %5 · 多重度 %6 · 点電荷 %7%8")
                         .arg(page == results || page == calculationHistory ? tr("編集中の分子: ") : "")
                         .arg(d.isEmpty() ? tr("原子なし") : d.formula())
                         .arg(d.atomCount())
                         .arg(d.bonds().size())
                         .arg(d.charge())
                         .arg(d.multiplicity())
                         .arg(d.pointCharges().size())
                         .arg(session.candidate() ? tr(" · 変更候補あり") : ""));
}

void MainWindow::refreshTitle() {
    const auto path = projectPath();
    const auto name = path.isEmpty() ? tr("新規分子") : QFileInfo(path).fileName();
    const auto mark = undo.isClean() && !session.candidate() ? "" : " *";
    setWindowTitle(QString("%1%2 — MolForma").arg(name, mark));
    if (workspaceHeader)
        workspaceHeader->setDocumentTitle(name, path, mark);
}

void MainWindow::showRun(bool active, const QString &text, bool stoppable) {
    if (stopAction)
        stopAction->setEnabled(stoppable);
    if (workspaceHeader)
        workspaceHeader->showRun(active, text, stoppable);
}

void MainWindow::changeEvent(QEvent *e) {
    QMainWindow::changeEvent(e);
    if (e->type() == QEvent::PaletteChange && !stylingChrome) {
        applyChromeStyle();
        refresh(); // Texts colored in their markup, such as the residue links.
    }
}

void MainWindow::applyChromeStyle() {
    if (!workspaceHeader)
        return;
    QScopedValueRollback guard(stylingChrome, true);
    workspaceHeader->applyChromeStyle(QMainWindow::palette());
    moleculePage->applyChromeStyle();
    candidateBar->applyChromeStyle();
    statusBar()->setStyleSheet(chromeRules(R"(
        QStatusBar { background: @base; border-top: 1px solid @line; color: @text; }
        QStatusBar::item { border: none; }
        QLabel#documentSummary { color: @muted; padding: 2px 6px; }
    )",
                                           QMainWindow::palette()));
    if (coordinates)
        coordinates->applyChromeStyle();
    if (calculation)
        calculation->applyChromeStyle();
    if (execution)
        execution->applyChromeStyle();
    if (inputPreview)
        inputPreview->applyChromeStyle();
    if (results)
        results->applyChromeStyle();
    if (calculationHistory)
        calculationHistory->applyChromeStyle();
}

QList<QWidget *> MainWindow::workspacePanels() const {
    return {moleculePage, coordinates, calculation, execution, inputPreview};
}

void MainWindow::refreshPanels() {
    for (auto *panel : workspacePanels()) {
        if (!panel)
            continue;
        // Hidden panels of a shown window catch up when shown (or before MCP reads the GUI).
        if (isVisible() && !panel->isVisible()) {
            stalePanels.insert(panel);
            if (panel == inputPreview)
                inputPreview->refreshBadge();
        } else
            refreshPanel(panel, true);
    }
}

void MainWindow::refreshPanel(QWidget *panel, bool always) {
    if (!panel || (!always && !stalePanels.contains(panel)))
        return;
    stalePanels.remove(panel);
    if (panel == moleculePage) {
        moleculePage->refresh();
        if (coordinates && coordinates->isVisible())
            refreshPanel(coordinates);
    } else if (panel == coordinates)
        coordinates->refresh();
    else if (panel == calculation)
        calculation->refresh();
    else if (panel == execution)
        execution->refresh();
    else if (panel == inputPreview)
        inputPreview->refresh();
}

void MainWindow::refreshStalePanels() {
    for (auto *panel : workspacePanels())
        refreshPanel(panel);
}

bool MainWindow::resolveCandidate() {
    if (!session.candidate())
        return true;
    QMessageBox box(QMessageBox::Question, tr("変更候補があります"),
                    tr("保存・読込の前に候補の扱いを選択してください。"), QMessageBox::NoButton, this);
    auto *yes = box.addButton(tr("確定して続ける"), QMessageBox::AcceptRole);
    auto *no = box.addButton(tr("取消して続ける"), QMessageBox::DestructiveRole);
    box.addButton(tr("編集に戻る"), QMessageBox::RejectRole);
    box.exec();
    if (box.clickedButton() == yes) {
        confirmCandidate();
        return true;
    }
    if (box.clickedButton() == no) {
        cancelCandidate();
        return true;
    }
    return false;
}

bool MainWindow::confirmDiscard() {
    return projects->confirmDiscard();
}

void MainWindow::loadPath(const QString &p, bool ask) {
    projects->loadPath(p, ask);
}

QStringList MainWindow::recentFiles() const {
    return projects->recentFiles();
}

bool MainWindow::useSample(const QString &resource, const QString &target) {
    return projects->useSample(resource, target);
}

QString MainWindow::autosaveDirectory() {
    return DocumentStorage::autosaveDirectory();
}

void MainWindow::startAutosave() {
    projects->startAutosave();
}

void MainWindow::autosave() {
    projects->autosave();
}

void MainWindow::offerRecovery() {
    projects->offerRecovery();
}

void MainWindow::runWorker(const QString &mode, const QString &smiles, const AtomIds &moving, int count) {
    chemistry.start({mode, smiles, moving, count, mcp.depth > 0});
    statusBar()->showMessage(tr("構造を生成・整形しています…"));
}

void MainWindow::runXtb(const XtbOptions &options) {
    ChemistryRequest request{"xtb", {}, options.moving, 10, mcp.depth > 0};
    request.executable = xtbExecutable(settings.value(Preference::xtbExecutable).toString());
    request.xtb = options;
    chemistry.start(request);
    statusBar()->showMessage(tr("xTB（%1）で構造を最適化しています…").arg(xtbMethodName(options.method)));
}

void MainWindow::xtbDialog() {
    if (const auto options = chooseXtbOptions(this, *this, *this))
        runXtb(*options);
}

ConformerSetDialog *MainWindow::conformerSetDialog() {
    if (!conformerSet)
        conformerSet = new ConformerSetDialog(
            *this, *this, *this,
            [this](const QVector<Document> &geometries, bool frequencies) {
                return execution->enqueueGeometries(geometries, frequencies);
            },
            this);
    return conformerSet;
}

void MainWindow::chemistryReady(const ChemistryResult &result) {
    const auto &request = result.request;
    int chosen = 0;
    if (request.mode == "conformers" && !request.remote) {
        auto *dialog = conformerSetDialog();
        dialog->setConformers(result.base, result.conformers);
        dialog->show();
        dialog->raise();
        return;
    }
    const bool proposed = chemistry.propose(result, chosen);
    if (request.mode == "smiles")
        view->fit();
    else
        view->keepInView();
    if (request.mode == "conformers") {
        statusBar()->showMessage(proposed ? tr("配座 %1/%2 を候補にしました。「変更を確定」で適用します。")
                                                .arg(chosen + 1)
                                                .arg(result.conformers.size())
                                          : tr("配座探索: 別の配座は見つからず、現在の構造のままです"
                                               "（回転できる結合がない分子など）。"),
                                 10000);
    } else if (request.mode == "xtb")
        statusBar()->showMessage(proposed
                                     ? tr("%1。候補を確認して「変更を確定」してください。").arg(result.note)
                                     : tr("%1。構造は変わりませんでした。").arg(result.note),
                                 15000);
    else
        statusBar()->showMessage(tr("「%1」の候補を作成しました。確認して「変更を確定」してください。")
                                     .arg(session.candidateName()),
                                 10000);
}

void MainWindow::chemistryFailed(const ChemistryRequest &request, const QString &error, bool starting) {
    statusBar()->clearMessage();
    emit chemistryError(error);
    if (starting) {
        QMessageBox box(QMessageBox::Warning, tr("処理を起動できません"), error, QMessageBox::Ok, this);
        box.setTextFormat(Qt::PlainText);
        box.exec();
        return;
    }
    const bool smiles = request.mode == "smiles" || request.mode == "fragment";
    QMessageBox box(QMessageBox::Warning,
                    smiles                         ? tr("SMILESから作成できません")
                    : request.mode == "conformers" ? tr("配座探索できません")
                    : request.mode == "xtb"        ? tr("xTBで最適化できません")
                                                   : tr("構造を整形できません"),
                    error, QMessageBox::Close, this);
    box.setTextFormat(Qt::PlainText);
    auto *retry =
        smiles && !request.remote ? box.addButton(tr("SMILESを修正…"), QMessageBox::AcceptRole) : nullptr;
    box.exec();
    if (retry && box.clickedButton() == retry)
        safe([&] {
            request.mode == "smiles" ? moleculePage->importSmiles(request.smiles)
                                     : moleculePage->addFragmentFromSmiles(request.smiles);
        });
}

void MainWindow::cancelWorker() {
    if (chemistry.cancel())
        statusBar()->showMessage(tr("処理を中止しました。"), 4000);
}

void MainWindow::dragEnterEvent(QDragEnterEvent *e) {
    const auto urls = e->mimeData()->urls();
    if (!urls.isEmpty() && urls.first().isLocalFile())
        e->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent *e) {
    const auto urls = e->mimeData()->urls();
    if (urls.isEmpty() || !urls.first().isLocalFile())
        return;
    e->acceptProposedAction();
    const auto file = urls.first().toLocalFile();
    // Open after the drop finishes, so dialogs do not run inside the drag-and-drop loop.
    QTimer::singleShot(0, this, [this, file] { safe([&] { projects->openDropped(file); }); });
}

void MainWindow::showShortcuts() {
    shortcutsDialog(this, menuBar(), undoAction, redoAction);
}

void MainWindow::showManual() {
    manualDialog(this, *this, [this](const QString &resource) { return useSample(resource); });
}

void MainWindow::closeEvent(QCloseEvent *e) {
    bool keepRunning = false;
    if (runs.run().supervised() && runs.run().active()) {
        // The calculation has a supervisor of its own: it need not end with the window.
        const int waiting = runs.queue().pending();
        QMessageBox box(QMessageBox::Question, tr("NWChemを実行中"),
                        tr("実行中の計算があります。計算を続けたままウィンドウを閉じますか？"),
                        QMessageBox::NoButton, this);
        box.setObjectName("closeWhileRunning");
        box.setInformativeText(
            tr("続けた計算は、次に起動したときに実行状況とログを確認・停止できます。") +
            (waiting ? tr("\n待機中のキュー %n 件は次の起動時に復元しますが、自動では開始しません。", nullptr,
                          waiting)
                     : QString()));
        auto *keep = box.addButton(tr("計算を続けて閉じる"), QMessageBox::AcceptRole);
        keep->setObjectName("closeKeepRunning");
        auto *end = box.addButton(tr("計算を停止して閉じる"), QMessageBox::DestructiveRole);
        end->setObjectName("closeStopRunning");
        box.addButton(QMessageBox::Cancel);
        box.setDefaultButton(keep);
        box.exec();
        if (box.clickedButton() != keep && box.clickedButton() != end) {
            e->ignore();
            return;
        }
        keepRunning = box.clickedButton() == keep;
    } else {
        if (runs.queue().pending() &&
            QMessageBox::question(
                this, tr("計算キュー"),
                runs.run().supervised()
                    ? tr("待機中の計算があります。終了しますか？次の起動時にキューを復元しますが、"
                         "自動では開始しません。")
                    : tr("待機中の計算があります。入力一式を履歴に残して終了しますか？"
                         "次の起動時には自動再開しません。"),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            e->ignore();
            return;
        }
        if (runs.run().active() &&
            QMessageBox::question(
                this, tr("NWChemを実行中"),
                tr("実行中の計算を停止してウィンドウを閉じますか？ログは保存先に残ります。"),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            e->ignore();
            return;
        }
    }
    if (!confirmDiscard()) {
        e->ignore();
        return;
    }
    cancelWorker();
    runs.shutdown(keepRunning);
    settings.setValue(Preference::windowGeometry, saveGeometry());
    moleculePage->savePreferences();
    projects->removeAutosave();
    storage.close();
    e->accept();
}

void MainWindow::superviseRuns(const QString &program) {
    runs.supervise(program);
    // The queue waits beside the autosave copies, in the application's data folder.
    runs.keepQueue(QFileInfo(autosaveDirectory()).absolutePath());
}

QString MainWindow::restoreRuns(bool withQueue) {
    const auto restored = runs.restore(withQueue, [this](const QString &path) {
        if (mcp.policy)
            mcp.policy->checkPath(path);
    });
    QStringList notes;
    if (restored.waiting)
        notes << tr(
            "前回のキューの待機中 %n 件を復元しました（「計算キュー」の「キューを開始・再開」で続けます）。",
            nullptr, restored.waiting);
    if (!restored.ended.isEmpty())
        try {
            const auto entry = readHistoryEntry(restored.ended);
            if (entry.valid)
                notes << tr("前回実行していた計算「%1」は%2の状態です（履歴で確認できます）。")
                             .arg(entry.name, runStateName(entry.status));
        } catch (const std::exception &) {
        }
    if (restored.following)
        notes << tr("実行中の計算「%1」の監視を再開しました。")
                     .arg(QFileInfo(runs.run().plan().directory).fileName());
    return notes.join(' ');
}

void MainWindow::preferences() {
    preferencesDialog(this, *this, [this] { return executionSettings(document()); });
}
} // namespace mf
