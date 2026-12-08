// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/history_panel.h"
#include "foundation/files.h"
#include "foundation/i18n.h"
#include "model/settings.h"
#include "nwchem/nwchem_execution.h"
#include "nwchem/remote_execution.h"
#include "nwchem/run_record.h"
#include "ui/chrome_layouts.h"
#include "ui/editor_context.h"
#include "ui/energy_profile_dialog.h"
#include "ui/history_detail_view.h"
#include "ui/history_files_view.h"
#include "ui/history_model.h"
#include "ui/line_icons.h"
#include "ui/run_progress.h"
#include "ui/settings_widgets.h"
#include "ui/theme.h"
#include <QtWidgets>
#include <algorithm>

namespace mf {
namespace {
QLabel *caption(const QString &text = {}) {
    auto *label = captionLabel(text);
    label->setWordWrap(true);
    return label;
}
} // namespace

HistoryPanel::HistoryPanel(EditorContext &editorServices, UiServices &uiServices, const NwchemRun &activeRun,
                           QWidget *parent)
    : QWidget(parent), editorContext(editorServices), uiContext(uiServices), run(activeRun), scan(this) {
    setObjectName("historyTab");
    setAttribute(Qt::WA_StyledBackground);
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    // Toolbar: folder, search, state filter, ΔE comparison, refresh, and overflow actions.
    auto *toolbar = new QFrame;
    toolbar->setObjectName("historyToolbar");
    toolbar->setProperty("toolbar", true);
    auto *tools = new FlowLayout(toolbar, 10, 6);
    tools->setContentsMargins(16, 8, 16, 8);
    outer->addWidget(toolbar);
    auto *rootBox = new QWidget;
    auto *rootRow = new QHBoxLayout(rootBox);
    rootRow->setContentsMargins(0, 0, 0, 0);
    rootRow->setSpacing(6);
    auto *rootCaption = caption(tr("ジョブ保存先"));
    rootCaption->setWordWrap(false);
    rootRow->addWidget(rootCaption);
    rootButton = new QToolButton;
    rootButton->setObjectName("historyRootButton");
    rootButton->setProperty("chip", true);
    rootButton->setIcon(lineIcon("folder"));
    rootButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    rootButton->setPopupMode(QToolButton::InstantPopup);
    auto *rootMenu = new QMenu(rootButton);
    rootMenu->setObjectName("historyRootMenu");
    browseAction = rootMenu->addAction(lineIcon("folder"), tr("保存先を選ぶ…"));
    browseAction->setObjectName("historyBrowse");
    browseAction->setProperty("mcpPath", true);
    executionRootAction = rootMenu->addAction(lineIcon("reset"), tr("「3 実行設定」の保存先に戻す"));
    executionRootAction->setObjectName("historyExecutionRoot");
    executionRootAction->setProperty("mcpPath", true);
    rootMenu->addSeparator();
    auto *copyRoot = rootMenu->addAction(lineIcon("copy"), tr("保存先のパスをコピー"));
    copyRoot->setObjectName("historyCopyRoot");
    rootButton->setMenu(rootMenu);
    rootRow->addWidget(rootButton);
    tools->addWidget(rootBox);
    search = new QLineEdit;
    search->setObjectName("historySearch");
    search->setProperty("search", true);
    search->setPlaceholderText(tr("計算名・手法・基底・組成・メモで検索"));
    search->setClearButtonEnabled(true);
    search->addAction(lineIcon("search"), QLineEdit::LeadingPosition);
    search->setFixedWidth(280);
    tools->addWidget(search);
    filter = new QComboBox;
    filter->setObjectName("historyFilter");
    filter->addItem(tr("すべての状態"), "");
    filter->addItem(tr("実行中・稼働未確認"), "active");
    filter->addItem(tr("終了（コード0）"), "finished");
    filter->addItem(tr("停止・失敗・中断・プロセスなし"), "stopped");
    filter->addItem(tr("保存のみ（未実行）"), "prepared");
    filterButtons = new ChoiceButtons(filter, ChoiceButtons::Segments, historyStateFilterNames());
    filterButtons->setObjectName("historyFilters");
    tools->addWidget(filterButtons);
    tools->addWidget(expandingGap());
    compare = new QPushButton(tr("ΔEを比べる"));
    compare->setObjectName("historyCompare");
    compare->setIcon(lineIcon("compare"));
    compare->setCheckable(true);
    compare->setToolTip(tr("計算のエネルギーの差（ΔE）を、基準のジョブに対して一覧に表示します。"));
    tools->addWidget(compare);
    energyUnit = new QComboBox;
    energyUnit->setObjectName("historyEnergyUnit");
    int unitCount = 0;
    const auto *units = historyEnergyUnits(&unitCount);
    for (int i = 0; i < unitCount; ++i)
        energyUnit->addItem(units[i].label, units[i].key);
    unitButtons = new ChoiceButtons(energyUnit, ChoiceButtons::Segments);
    unitButtons->setObjectName("historyEnergyUnits");
    unitButtons->hide();
    tools->addWidget(unitButtons);
    refreshButton = new QPushButton;
    refreshButton->setObjectName("historyRefresh");
    refreshButton->setIcon(lineIcon("refresh"));
    refreshButton->setToolTip(tr("一覧を更新"));
    refreshButton->setAccessibleName(tr("一覧を更新"));
    tools->addWidget(refreshButton);
    cancel = new QPushButton(tr("読込を中止"));
    cancel->setObjectName("historyCancel");
    cancel->setEnabled(false);
    cancel->hide();
    tools->addWidget(cancel);
    toolbarFit = new ToolbarFit(toolbar, [this, rootCaption](bool compact) {
        compactToolbar = compact;
        setIconOnly(compare, compact);
        rootCaption->setVisible(!compact);
        search->setFixedWidth(compact ? 200 : 280);
        updateToolbar();
    });
    auto *more = new QToolButton;
    more->setObjectName("historyMore");
    more->setText("…");
    more->setToolTip(tr("そのほかの操作"));
    more->setAccessibleName(tr("そのほかの操作"));
    more->setPopupMode(QToolButton::InstantPopup);
    auto *moreMenu = new QMenu(more);
    csv = moreMenu->addAction(lineIcon("export"), tr("一覧をCSVで書き出す…"));
    csv->setObjectName("historyCsv");
    auto *profile = moreMenu->addAction(tr("熱補正・反応エネルギー図…"));
    profile->setObjectName("historyEnergyProfile");
    connect(profile, &QAction::triggered, this, [this] {
        uiContext.safe([this] {
            auto *dialog = findChild<EnergyProfileDialog *>("energyProfileDialog");
            if (!dialog)
                dialog = new EnergyProfileDialog(uiContext, this);
            dialog->show();
            dialog->raise();
            if (!selectedDirectory().isEmpty())
                dialog->addJob(selectedDirectory());
        });
    });
    csv->setToolTip(tr("表示中の一覧を、絞り込みと並び順のままCSVに書き出します。"));
    auto *import = moreMenu->addAction(tr("外部で実行した計算を取り込む…"));
    import->setObjectName("historyImport");
    import->setToolTip(
        tr("別の計算機や端末で実行したNWChemの出力（.out・.log）を選び、この保存先のジョブとして"
           "登録します。同じ名前の入力（.nw）と軌道などのファイルも複写します。"));
    moreMenu->setToolTipsVisible(true);
    connect(import, &QAction::triggered, this, [this] {
        uiContext.safe([this] {
            const auto path =
                QFileDialog::getOpenFileName(this, tr("外部で実行した計算を取り込む"), root,
                                             tr("NWChemの出力 (*.out *.log);;すべてのファイル (*)"));
            if (!path.isEmpty())
                importRun(path);
        });
    });
    more->setMenu(moreMenu);
    tools->addWidget(more);

    // Jobs recorded as running whose process has ended.
    orphanBanner = new QFrame;
    orphanBanner->setObjectName("historyOrphanBanner");
    orphanBanner->setProperty("banner", true);
    auto *bannerRow = new QHBoxLayout(orphanBanner);
    bannerRow->setContentsMargins(16, 7, 16, 7);
    bannerRow->setSpacing(12);
    orphanText = new QLabel;
    orphanText->setObjectName("historyOrphanText");
    orphanText->setWordWrap(true);
    orphanText->setTextFormat(Qt::PlainText);
    bannerRow->addWidget(orphanText, 1);
    repairAll = new QPushButton(tr("記録を修復"));
    repairAll->setObjectName("historyRepairAll");
    bannerRow->addWidget(repairAll);
    orphanBanner->hide();
    outer->addWidget(orphanBanner);

    pages = new QStackedWidget;
    pages->setObjectName("historyPages");
    outer->addWidget(pages, 1);
    auto *split = new QSplitter(Qt::Horizontal);
    split->setObjectName("historySplit");
    split->setChildrenCollapsible(false);
    split->setHandleWidth(1);
    pages->addWidget(split);

    // Left: job table + collapsible files card.
    auto *left = new QWidget;
    left->setProperty("canvas", true);
    auto *leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(16, 14, 16, 14);
    listSplit = new QSplitter(Qt::Vertical);
    listSplit->setObjectName("historyListSplit");
    listSplit->setChildrenCollapsible(false);
    listSplit->setHandleWidth(12);
    leftLayout->addWidget(listSplit);
    auto *listCard = new QFrame;
    listCard->setObjectName("historyListCard");
    listCard->setProperty("card", true);
    auto *listLayout = new QVBoxLayout(listCard);
    listLayout->setContentsMargins(1, 1, 1, 1);
    listLayout->setSpacing(0);
    table = new QTreeView;
    table->setObjectName("historyTable");
    model = new HistoryModel(this, {tr("状態"), tr("計算名 / 組成"), tr("手法 / 基底"), tr("目的"),
                                    tr("作成"), tr("所要"), tr("計算のE / Eh"), "ΔE", tr("メモ")});
    table->setModel(model);
    table->setRootIsDecorated(false);
    table->setIndentation(0);
    table->setItemsExpandable(false);
    table->setUniformRowHeights(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setFrameShape(QFrame::NoFrame);
    table->setItemDelegate(new HistoryJobDelegate(table));
    table->setMouseTracking(true);
    auto *header = table->header();
    header->setSectionsClickable(true);
    header->setSortIndicatorShown(true);
    header->setSortIndicator(sortColumn, sortOrder);
    header->setHighlightSections(false);
    header->setStretchLastSection(false);
    header->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    header->setMinimumSectionSize(48);
    const QList<std::pair<int, int>> widths{{StateColumn, 100},   {NameColumn, 150},   {CreatedColumn, 64},
                                            {DurationColumn, 66}, {EnergyColumn, 150}, {DeltaColumn, 180}};
    for (const auto &[column, width] : widths)
        table->setColumnWidth(column, width);
    for (const int column : {LevelColumn, TaskColumn, MemoColumn})
        header->setSectionResizeMode(column, QHeaderView::Stretch);
    table->setColumnHidden(DeltaColumn, true);
    listLayout->addWidget(table, 1);
    auto *footer = new QFrame;
    footer->setObjectName("historyListFooter");
    auto *footerRow = new QHBoxLayout(footer);
    footerRow->setContentsMargins(14, 6, 14, 6);
    footerRow->setSpacing(16);
    status = caption();
    status->setObjectName("historyStatus");
    status->setTextFormat(Qt::PlainText);
    footerRow->addWidget(status);
    note = caption();
    note->setObjectName("historyNote");
    note->setTextFormat(Qt::PlainText);
    footerRow->addWidget(note, 1);
    listLayout->addWidget(footer);
    listSplit->addWidget(listCard);

    filesView = new HistoryFilesView;
    listSplit->addWidget(filesView);
    listSplit->setStretchFactor(0, 1);
    listSplit->setStretchFactor(1, 0);
    listSplit->setSizes({600, 240});
    split->addWidget(left);

    detailView = new HistoryDetailView(editorContext);
    split->addWidget(detailView);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 0);
    split->setSizes({960, 400});

    // Empty folder page.
    auto *emptyPage = new QWidget;
    emptyPage->setProperty("canvas", true);
    auto *emptyLayout = new QVBoxLayout(emptyPage);
    emptyLayout->setContentsMargins(24, 24, 24, 24);
    auto *emptyCard = new QFrame;
    emptyCard->setObjectName("historyEmptyCard");
    emptyCard->setFixedWidth(560);
    auto *card = new QVBoxLayout(emptyCard);
    card->setContentsMargins(40, 32, 40, 32);
    card->setSpacing(12);
    auto *emptyIcon = new QLabel;
    emptyIcon->setPixmap(lineIcon("folder", ChromeColors(palette()).muted).pixmap(48, 48));
    emptyIcon->setAlignment(Qt::AlignCenter);
    card->addWidget(emptyIcon);
    emptyTitle = new QLabel;
    emptyTitle->setObjectName("historyEmptyTitle");
    emptyTitle->setProperty("cardTitle", true);
    emptyTitle->setAlignment(Qt::AlignCenter);
    emptyTitle->setWordWrap(true);
    card->addWidget(emptyTitle);
    emptyText = new QLabel;
    emptyText->setObjectName("historyEmptyText");
    emptyText->setProperty("muted", true);
    emptyText->setAlignment(Qt::AlignCenter);
    emptyText->setWordWrap(true);
    emptyText->setTextFormat(Qt::PlainText);
    card->addWidget(emptyText);
    auto *emptyButtons = new QHBoxLayout;
    emptyButtons->addStretch();
    auto *emptyBrowse = new QPushButton(tr("保存先を選ぶ…"));
    emptyBrowse->setObjectName("historyEmptyBrowse");
    emptyBrowse->setIcon(lineIcon("folder", Qt::white));
    emptyBrowse->setProperty("primary", true);
    emptyBrowse->setProperty("mcpPath", true);
    emptyButtons->addWidget(emptyBrowse);
    emptyBack = new QPushButton(tr("3 実行設定の保存先に戻す"));
    emptyBack->setObjectName("historyEmptyExecutionRoot");
    emptyBack->setProperty("mcpPath", true);
    emptyButtons->addWidget(emptyBack);
    emptyButtons->addStretch();
    card->addLayout(emptyButtons);
    emptyExecution = caption();
    emptyExecution->setObjectName("historyEmptyExecution");
    emptyExecution->setAlignment(Qt::AlignCenter);
    emptyExecution->setTextFormat(Qt::PlainText);
    card->addWidget(emptyExecution);
    emptyLayout->addStretch();
    emptyLayout->addWidget(emptyCard, 0, Qt::AlignHCenter);
    emptyLayout->addStretch();
    pages->addWidget(emptyPage);

    connect(browseAction, &QAction::triggered, this, [this] {
        const auto p = QFileDialog::getExistingDirectory(this, tr("ジョブ保存先"), root);
        if (!p.isEmpty())
            setRoot(p);
    });
    connect(executionRootAction, &QAction::triggered, this, [this] {
        emit executionCommitRequested();
        setRoot(executionRoot(), false);
    });
    connect(copyRoot, &QAction::triggered, this, [this] { QApplication::clipboard()->setText(root); });
    connect(emptyBrowse, &QPushButton::clicked, browseAction, &QAction::trigger);
    connect(emptyBack, &QPushButton::clicked, executionRootAction, &QAction::trigger);
    connect(search, &QLineEdit::textChanged, this, [this] {
        table->scrollToTop();
        populate();
    });
    connect(filter, &QComboBox::currentIndexChanged, this, [this] {
        table->scrollToTop();
        populate();
    });
    connect(compare, &QPushButton::toggled, this, &HistoryPanel::setComparing);
    connect(energyUnit, &QComboBox::currentIndexChanged, this, [this] { populate(false); });
    connect(refreshButton, &QPushButton::clicked, this, &HistoryPanel::refresh);
    connect(cancel, &QPushButton::clicked, this, [this] {
        scan.cancel();
        cancel->setEnabled(false);
        cancel->hide();
        refreshButton->setEnabled(true);
        status->setText(tr("読込を中止しました。前の一覧を表示しています。"));
    });
    connect(csv, &QAction::triggered, this, [this] {
        auto p = QFileDialog::getSaveFileName(this, tr("表示中の一覧を書き出す"), "nwchem-history.csv",
                                              "CSV (*.csv)");
        if (!p.isEmpty())
            uiContext.safe([&] {
                if (QFileInfo(p).suffix().isEmpty())
                    p += ".csv";
                exportCsv(p);
            });
    });
    connect(repairAll, &QPushButton::clicked, this, [this] { uiContext.safe([this] { repairOrphans(); }); });
    connect(&scan, &HistoryScan::finished, this, [this] {
        entries = scan.entries;
        for (const auto &path : std::as_const(changedJobs)) {
            bool found = false;
            for (auto &e : entries)
                if (e.directory == path) {
                    e = readHistoryEntry(path);
                    found = true;
                    break;
                }
            if (!found && entries.size() < historyJobLimit)
                entries << readHistoryEntry(path);
        }
        changedJobs.clear();
        scanned = true;
        cancel->setEnabled(false);
        cancel->hide();
        refreshButton->setEnabled(true);
        toolbarFit->refit();
        populate();
        if (!scan.message.isEmpty())
            status->setText(status->text() + "\n" + scan.message);
    });
    connect(table->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            &HistoryPanel::showDetails);
    connect(table, &QTreeView::doubleClicked, this, [this](const QModelIndex &index) {
        if (!index.data(HistoryDirectoryRole).toString().isEmpty())
            uiContext.safe([this] { openResult(); });
    });
    connect(header, &QHeaderView::sortIndicatorChanged, this, [this](int column, Qt::SortOrder order) {
        sortColumn = column;
        sortOrder = order;
        table->scrollToTop();
        populate(false);
    });

    connect(filesView, &HistoryFilesView::openToggled, this, [this](bool on) { setFilesOpen(on); });
    connect(filesView, &HistoryFilesView::refreshLogsRequested, this, [this](bool force) {
        if (detailView->isDetailVisible())
            filesView->updateLogs(selectedDirectory(), force);
    });

    connect(detailView, &HistoryDetailView::resultsRequested, this,
            [this] { uiContext.safe([this] { openResult(); }); });
    connect(detailView, &HistoryDetailView::reuseRequested, this,
            [this] { uiContext.safe([this] { reuseSelected(); }); });
    connect(detailView, &HistoryDetailView::restartRequested, this,
            [this](const QString &mode) { uiContext.safe([&] { restartSelected(mode); }); });
    connect(detailView, &HistoryDetailView::folderRequested, this, [this] {
        uiContext.safe([this] {
            if (selectedDirectory().isEmpty())
                return;
            uiContext.checkMcpPath(selectedDirectory());
            if (!QDesktopServices::openUrl(QUrl::fromLocalFile(selectedDirectory())))
                fail(tr("保存先を開けません。"));
        });
    });
    connect(detailView, &HistoryDetailView::registerRunRequested, this,
            [this] { uiContext.safe([this] { importRun(); }); });
    connect(detailView, &HistoryDetailView::stopRequested, this, [this] {
        const auto directory = selectedDirectory();
        if (directory.isEmpty())
            return;
        if (directory == activeDirectory()) {
            emit stopRequested();
            return;
        }
        uiContext.safe([&] {
            uiContext.checkMcpPath(directory);
            if (QMessageBox::question(
                    this, tr("NWChemを停止"),
                    tr("別のウィンドウまたは前回の起動で始めた計算を停止しますか？ログは保存先に"
                       "残ります。"),
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
                return;
            if (!requestRunStop(directory))
                fail(tr("この計算を見張るプロセスがありません。計算が終わっていれば「記録を修復」を使ってくだ"
                        "さい。"));
            uiContext.showMessage(tr("計算の停止を依頼しました。"), 8000);
            QTimer::singleShot(3000, this, [this] { refresh(); });
        });
    });
    connect(detailView, &HistoryDetailView::referenceRequested, this, [this] {
        const auto *e = selectedEntry();
        if (!e || !e->energy || runStateActive(e->status))
            return;
        reference = e->directory;
        table->scrollToTop();
        if (comparing)
            populate(true);
        else
            setComparing(true);
    });
    connect(detailView, &HistoryDetailView::executionPanelRequested, this, &HistoryPanel::runPanelRequested);
    connect(detailView, &HistoryDetailView::stopComparingRequested, this, [this] { setComparing(false); });
    connect(detailView, &HistoryDetailView::repairRequested, this,
            [this] { uiContext.safe([this] { repairSelected(); }); });
    connect(detailView, &HistoryDetailView::trashRequested, this,
            [this] { uiContext.safe([this] { trashSelected(); }); });
    connect(detailView, &HistoryDetailView::memoSaveRequested, this, &HistoryPanel::saveMemo);

    timer.setInterval(1000);
    connect(&timer, &QTimer::timeout, this, [this] {
        if (!isVisible())
            return;
        const auto active = activeDirectory();
        if (!active.isEmpty())
            notifyJob(active);
        if (filesView->isFilesOpen() && filesView->followChecked() && detailView->isDetailVisible())
            filesView->updateLogs(selectedDirectory(), false);
        const auto *selected = selectedEntry();
        if (!active.isEmpty() || (selected && runStateActive(selected->status)))
            updateActions();
        updateLive();
    });
    timer.start();
    const auto saved = uiContext.preference(Preference::historyRoot).toString();
    followsExecution = saved.isEmpty();
    root = saved;
    setFilesOpen(uiContext.preference(Preference::historyFilesOpen, false).toBool(), false);
    updateActions();
}

void HistoryPanel::fitDetail() {
    const bool narrow = width() < 1250;
    detailView->setVisible(!narrow || selectedEntry());
    detailView->setMinimumWidth(narrow ? 280 : 320);
    if (narrow != narrowList) {
        narrowList = narrow;
        if (auto *split = findChild<QSplitter *>("historySplit"); split && split->width() > 0) {
            const int detail = narrow ? 300 : 400;
            split->setSizes({std::max(0, split->width() - detail), detail});
        }
        table->setColumnHidden(TaskColumn, narrow);
        model->setNarrow(narrow);
    }
}

void HistoryPanel::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    fitDetail();
}

void HistoryPanel::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    setFilesOpen(filesView->isFilesOpen(), false);
    if (followsExecution) {
        const auto next = executionRoot();
        if (next != root) {
            setRoot(next, false);
            return;
        }
    }
    refresh();
}

QString HistoryPanel::executionRoot() const {
    return historyRoot(editorContext.document(), editorContext.baseDirectory());
}

void HistoryPanel::setRoot(const QString &path, bool remember) {
    auto value = path.trimmed();
    if (value.isEmpty())
        return;
    value = absolutePath(value, QDir::currentPath());
    uiContext.checkMcpPath(value);
    followsExecution = !remember;
    uiContext.setPreference(Preference::historyRoot, remember ? value : QString());
    if (root != value) {
        detailView->flushMemo();
        scan.cancel();
        entries.clear();
        molecules.clear();
        changedJobs.clear();
        pendingSelection.clear();
        reference.clear();
        scanned = false;
        root = value;
        populate();
    }
    refresh();
}

void HistoryPanel::refresh() {
    updateToolbar();
    if (root.isEmpty())
        return;
    try {
        uiContext.checkMcpPath(root);
    } catch (const std::exception &e) {
        status->setText(QString::fromUtf8(e.what()));
        return;
    }
    if (followsExecution && networkPath(root) && !untrustedNetworkPath(editorContext.document()).isEmpty()) {
        status->setText(
            tr("ネットワーク上の場所 %1 は、「編集 → 環境設定」で指定した場合だけ使えます。").arg(root));
        return;
    }
    if (pendingSelection.isEmpty())
        pendingSelection = selectedDirectory();
    molecules.clear();
    cancel->setEnabled(true);
    cancel->show();
    refreshButton->setEnabled(false);
    status->setText(tr("ジョブを読み込んでいます…"));
    scan.start(root);
}

void HistoryPanel::selectDirectory(const QString &path) {
    if (path.isEmpty())
        return;
    const auto parent = QFileInfo(path).absolutePath();
    if (parent != root)
        setRoot(parent);
    pendingSelection = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    refresh();
}

QString HistoryPanel::selectedDirectory() const {
    const auto selected = table->selectionModel()->selectedRows();
    return selected.isEmpty() ? QString() : selected.first().data(HistoryDirectoryRole).toString();
}

const HistoryEntry *HistoryPanel::entry(const QString &directory) const {
    if (directory.isEmpty())
        return nullptr;
    for (const auto &e : entries)
        if (e.directory == directory)
            return &e;
    return nullptr;
}

const HistoryEntry *HistoryPanel::selectedEntry() const {
    return entry(selectedDirectory());
}

QString HistoryPanel::activeDirectory() const {
    return run.active() ? run.plan().directory : QString();
}

QVector<HistoryEntry> HistoryPanel::visibleEntries() const {
    QHash<QString, const HistoryEntry *> byDirectory;
    byDirectory.reserve(entries.size());
    for (const auto &e : entries)
        byDirectory.insert(e.directory, &e);
    QVector<HistoryEntry> visible;
    visible.reserve(listed.size());
    for (const auto &directory : listed)
        if (const auto *e = byDirectory.value(directory, nullptr))
            visible << *e;
    return visible;
}

void HistoryPanel::populate(bool reloadDetails) {
    const auto selected = pendingSelection.isEmpty() ? selectedDirectory() : pendingSelection;
    pendingSelection.clear();
    const auto query = search->text().trimmed();
    const auto state = filter->currentData().toString(), active = activeDirectory();
    const auto *base = entry(reference);
    if (!base || !historyReference(*base)) {
        reference.clear();
        base = nullptr;
    }
    const auto &unit = historyEnergyUnits()[std::max(0, energyUnit->currentIndex())];
    const auto list = historyList(entries, {.search = query,
                                            .state = state,
                                            .sort = historySortOf(sortColumn),
                                            .ascending = sortOrder == Qt::AscendingOrder,
                                            .reference = comparing ? reference : QString(),
                                            .active = active});
    const auto &counts = list.counts;
    const double largest = list.largest;
    const bool byDay = sortColumn == CreatedColumn;
    listed.clear();
    QVector<HistoryModel::Job> jobs;
    QVector<HistoryModel::Day> days;
    for (const auto &r : list.rows) {
        const auto &e = entries[r.entry];
        if (byDay) {
            const auto date = e.created.isValid() ? e.created.toLocalTime().date() : QDate();
            if (days.isEmpty() || days.last().date != date)
                days.append({historyDayTitle(date), {}, date, int(jobs.size()), 0});
            ++days.last().count;
        }
        jobs.append({e, r.owned, r.delta, r.note});
        listed << e.directory;
    }
    for (auto &day : days)
        day.detail = tr("%n 件", "jobs", day.count);
    const int scrolled = table->verticalScrollBar()->value();
    {
        QSignalBlocker block(table->selectionModel());
        QSignalBlocker blockHeader(table->header());
        table->header()->setSortIndicator(sortColumn, sortOrder);
        table->setColumnHidden(DurationColumn, comparing);
        table->setColumnHidden(DeltaColumn, !comparing);
        if (byDay != grouped)
            table->setColumnWidth(CreatedColumn, byDay ? 64 : 92);
        grouped = byDay;
        model->show(jobs, days,
                    {&unit, reference, largest, narrowList,
                     list.rows.isEmpty() && !entries.isEmpty()
                         ? tr("条件に合うジョブはありません。検索語と状態の絞り込みを見直してください。")
                         : QString()});
        for (int row = 0; row < model->rowCount(); ++row)
            if (model->spanned(row))
                table->setFirstColumnSpanned(row, {}, true);
        table->expandAll();
        table->verticalScrollBar()->setValue(scrolled);
        if (const auto at = model->find(selected); at.isValid()) {
            table->setCurrentIndex(at);
            table->scrollTo(at);
        }
    }
    const QStringList keys{"", "active", "finished", "stopped", "prepared"},
        names = historyStateFilterNames();
    for (int i = 0; i < keys.size(); ++i)
        filterButtons->button(i)->setText(QString("%1  %2").arg(names[i]).arg(counts.value(keys[i])));
    updateToolbar();
    if (scan.active())
        status->setText(tr("ジョブを読み込んでいます…"));
    else
        status->setText(tr("%1 / %n 件%2", nullptr, int(entries.size()))
                            .arg(listed.size())
                            .arg(query.isEmpty() ? QString() : tr("（「%1」で絞り込み）").arg(query)));
    note->setText(!comparing
                      ? tr("計算のEは最後のtaskの全エネルギーです。終了コード0は収束の保証ではありません。")
                  : base ? tr("ΔEは基準（%1）と組成・手法・基底・エネルギーの種類が同じジョブだけに"
                              "表示します。熱補正は含みません。")
                               .arg(base->name)
                         : tr("基準にするジョブを選び、右の「このジョブを基準にする」を押してください。"));
    const bool empty = scanned && entries.isEmpty() && !scan.active();
    pages->setCurrentIndex(empty ? 1 : 0);
    if (empty)
        showEmptyPage();
    for (QWidget *w : {static_cast<QWidget *>(search), static_cast<QWidget *>(filterButtons),
                       static_cast<QWidget *>(compare)})
        w->setEnabled(!empty);
    if (reloadDetails || selectedDirectory() != selected)
        showDetails();
    else
        updateActions();
}

void HistoryPanel::updateRow(const HistoryEntry &e) {
    model->update(e);
}

void HistoryPanel::updateToolbar() {
    const auto other = executionRoot();
    const bool same = QDir::cleanPath(other) == QDir::cleanPath(root);
    const auto path = root.isEmpty() ? tr("未設定") : displayPath(root);
    const QString noteText = same ? tr("（3 実行設定と同じ）") : tr("（選んだ保存先）");
    rootButton->setText(fontMetrics().elidedText(path, Qt::ElideMiddle, compactToolbar ? 160 : 360) +
                        (compactToolbar ? QString() : noteText));
    rootButton->setToolTip(root + (compactToolbar ? noteText : QString()));
    executionRootAction->setEnabled(!same || !followsExecution);
    QStringList orphans;
    int remotes = 0;
    for (const auto &e : std::as_const(entries))
        if (e.orphaned && e.directory != activeDirectory()) {
            remotes += remoteRun(e.manifest);
            orphans << (e.created.isValid()
                            ? historyDateLocale().toString(e.created.toLocalTime(), tr("M月d日")) + " "
                            : QString()) +
                           e.name;
        }
    repairAll->setText(remotes == orphans.size() ? tr("再接続") : tr("記録を修復"));
    orphanBanner->setVisible(!orphans.isEmpty());
    if (!orphans.isEmpty()) {
        const auto names = orphans.size() == 1   ? orphans[0]
                           : orphans.size() == 2 ? tr("%1、%2").arg(orphans[0], orphans[1])
                                                 : tr("%1、%2 ほか").arg(orphans[0], orphans[1]);
        orphanText->setText(
            remotes == orphans.size()
                ? tr("リモートの計算を見張るプロセスが終了しているジョブが %n "
                     "件あります（%1）。再接続すると、実行先で"
                     "ジョブの状態を確かめ、終わっていれば結果を回収します。",
                     nullptr, int(orphans.size()))
                      .arg(names)
                : tr("このPCで「実行中」と記録されたまま、計算のプロセスが終了しているジョブが %n "
                     "件あります（%1）。記録を「中断」に直し、ログからエネルギーを求めます。",
                     nullptr, int(orphans.size()))
                          .arg(names) +
                      (remotes ? tr("リモートの計算 %n 件は再接続します。", nullptr, remotes) : QString()));
    }
}

void HistoryPanel::showEmptyPage() {
    const QFileInfo info(root);
    const bool readable = info.isDir() && info.isReadable();
    emptyTitle->setText(readable ? tr("この保存先にはジョブがありません")
                                 : tr("この保存先は見つからないか、読めません"));
    emptyText->setText(readable ? tr("「計算を実行」（F5）か「ジョブとして保存」でジョブを作ると、ここに一覧"
                                     "します。別の場所に保存したジョブは、保存先を切り替えて開けます。")
                                : displayPath(root));
    const auto other = executionRoot();
    const bool elsewhere = QDir::cleanPath(other) != QDir::cleanPath(root);
    emptyBack->setVisible(elsewhere);
    emptyExecution->setVisible(elsewhere);
    if (!elsewhere)
        return;
    QString count;
    try {
        uiContext.checkMcpPath(other);
        const int n = historyJobCount(other);
        count = n < 0                  ? tr("（見つかりません）")
                : n >= historyJobLimit ? tr("（%1 件以上）").arg(historyJobLimit)
                                       : tr("（%n 件）", "jobs", n);
    } catch (const std::exception &) {
    }
    emptyExecution->setText(tr("「3 実行設定」の保存先: %1%2").arg(displayPath(other), count));
}

void HistoryPanel::setComparing(bool on) {
    {
        QSignalBlocker block(compare);
        compare->setChecked(on);
    }
    if (comparing == on)
        return;
    comparing = on;
    unitButtons->setVisible(on);
    if (on) {
        const auto *e = selectedEntry();
        if (reference.isEmpty() && e && historyReference(*e))
            reference = e->directory;
        filesOpenBeforeComparing = filesView->isFilesOpen();
        setFilesOpen(false, false);
        sortColumn = DeltaColumn;
        sortOrder = Qt::AscendingOrder;
    } else {
        setFilesOpen(filesOpenBeforeComparing, false);
        sortColumn = CreatedColumn;
        sortOrder = Qt::DescendingOrder;
    }
    table->scrollToTop();
    populate();
}

void HistoryPanel::setFilesOpen(bool open, bool remember) {
    filesView->applyOpenState(open, listSplit, remember, uiContext);
    if (open && detailView->isDetailVisible())
        filesView->updateLogs(selectedDirectory(), false);
}

void HistoryPanel::showDetails() {
    detailView->flushMemo();
    const auto *e = selectedEntry();
    try {
        if (e)
            uiContext.checkMcpPath(e->directory);
    } catch (const std::exception &) {
        e = nullptr;
    }
    if (!e) {
        detailView->clear();
        filesView->clear();
        fitDetail();
        updateActions();
        return;
    }
    const bool owned = e->directory == activeDirectory();
    if (!molecules.contains(e->directory)) {
        try {
            molecules[e->directory] = historyMolecule(e->directory);
        } catch (const std::exception &) {
            molecules[e->directory] = std::nullopt;
        }
    }
    HistoryDetailContext ctx;
    ctx.owned = owned;
    ctx.comparing = comparing;
    ctx.unit = &historyEnergyUnits()[std::max(0, energyUnit->currentIndex())];
    ctx.reference = entry(reference);
    ctx.molecule = molecules.value(e->directory);
    ctx.activeElapsedSeconds = owned ? run.elapsedSeconds() : 0;
    ctx.memoOutsideMcp = uiContext.outsideMcpFolders(e->directory);
    detailView->showEntry(*e, ctx);
    fitDetail();
    filesView->loadJob(e->directory);
    updateActions();
    updateLive();
}

void HistoryPanel::updateLive() {
    const auto *e = selectedEntry();
    if (!e || e->directory != activeDirectory() || !detailView->isDetailVisible())
        return;
    detailView->updateLive(e->directory, run.state(), run.elapsedSeconds());
}

void HistoryPanel::updateActions() {
    const auto *e = selectedEntry();
    HistoryActionContext ctx;
    ctx.owned = e && e->directory == activeDirectory();
    ctx.comparing = comparing;
    ctx.referenceDirectory = reference;
    ctx.activeRunState = run.state();
    ctx.editorFree = editorContext.editable();
    ctx.hasCandidate = editorContext.hasCandidate();
    detailView->updateActions(e, ctx);
    csv->setEnabled(!listed.isEmpty());
}

void HistoryPanel::notifyJob(const QString &path) {
    if (!isVisible() || QFileInfo(path).absolutePath() != root)
        return;
    if (scan.active()) {
        changedJobs.insert(path);
        return;
    }
    auto next = readHistoryEntry(path);
    if (path == activeDirectory()) {
        next.status = run.state();
        next.seconds = run.elapsedSeconds();
    }
    for (auto &e : entries)
        if (e.directory == path) {
            if (e.status != next.status || e.orphaned != next.orphaned) {
                e = next;
                populate(true);
            } else {
                e = next;
                updateRow(e);
            }
            return;
        }
    entries << next;
    populate();
}

void HistoryPanel::saveMemo(const QString &directory, const QString &text) {
    const auto *e = entry(directory);
    if (!e || !e->valid || e->memo == text)
        return;
    try {
        uiContext.checkMcpPath(directory);
        setHistoryMemo(directory, text);
        for (auto &x : entries)
            if (x.directory == directory) {
                x.memo = text;
                updateRow(x);
            }
        detailView->setMemoError({});
    } catch (const std::exception &error) {
        detailView->setMemoError(QString::fromUtf8(error.what()));
    }
}

bool HistoryPanel::containsDirectory(const QString &directory) const {
    return std::any_of(entries.cbegin(), entries.cend(),
                       [&](const auto &entry) { return entry.directory == directory; });
}

QString HistoryPanel::message() const {
    return status->text();
}

void HistoryPanel::reuseSelected() {
    const auto directory = selectedDirectory();
    if (directory.isEmpty())
        return;
    emit reuseRequested(directory);
}

void HistoryPanel::restartSelected(const QString &mode) {
    const auto directory = selectedDirectory();
    if (directory.isEmpty())
        return;
    emit restartRequested(directory, mode);
}

void HistoryPanel::openResult() {
    const auto directory = selectedDirectory();
    if (directory.isEmpty())
        return;
    emit resultsRequested(directory);
}

void HistoryPanel::trashSelected() {
    const auto directory = selectedDirectory();
    if (directory.isEmpty())
        return;
    uiContext.checkMcpPath(directory);
    QMessageBox box(
        QMessageBox::Question, tr("ジョブをごみ箱へ"),
        tr("入力・プロジェクト・結果を含む次のフォルダーをごみ箱へ移動します。\n%1").arg(directory),
        QMessageBox::Yes | QMessageBox::Cancel, this);
    box.setDefaultButton(QMessageBox::Cancel);
    box.setTextFormat(Qt::PlainText);
    if (box.exec() != QMessageBox::Yes)
        return;
    trashHistoryEntry(directory, root, activeDirectory());
    refresh();
}

void HistoryPanel::repairSelected() {
    const auto directory = selectedDirectory();
    if (directory.isEmpty())
        return;
    uiContext.checkMcpPath(directory);
    if (directory == activeDirectory())
        fail(tr("このウィンドウで実行中の計算です。"));
    repairOrReconnect(directory);
    refresh();
}

void HistoryPanel::repairOrReconnect(const QString &directory) {
    const auto entry = readHistoryEntry(directory);
    if (!remoteRun(entry.manifest)) {
        repairHistoryEntry(directory);
        return;
    }
    if (run.supervisorProgram().isEmpty())
        fail(tr("このセッションでは、リモートの計算を見張るプロセスを起動できません。"));
    if (!resumeRemoteRun(directory, run.supervisorProgram()))
        fail(
            tr("リモートの計算に再接続できません（別のPCで見張られているか、実行中の記録ではありません）。"));
    uiContext.showMessage(tr("リモートの計算に再接続しました: %1").arg(entry.name), 8000);
    QTimer::singleShot(3000, this, [this] { refresh(); });
}

void HistoryPanel::importRun(const QString &path) {
    const auto source = path.isEmpty() ? selectedDirectory() : path;
    if (source.isEmpty())
        return;
    uiContext.checkMcpPath(source);
    uiContext.checkMcpPath(root);
    const auto job = importExternalRun(source, root);
    selectDirectory(job);
    uiContext.showMessage(tr("外部で実行した計算を登録しました: %1").arg(QFileInfo(job).fileName()), 8000);
}

void HistoryPanel::repairOrphans() {
    for (const auto &e : std::as_const(entries))
        if (e.orphaned && e.directory != activeDirectory()) {
            uiContext.checkMcpPath(e.directory);
            repairOrReconnect(e.directory);
        }
    refresh();
}

void HistoryPanel::exportCsv(const QString &path) const {
    uiContext.checkMcpPath(path);
    writeFile(path, historyCsv(visibleEntries()).toUtf8());
}

void HistoryPanel::applyChromeStyle() {
    const auto pal = palette();
    setStyleSheet(chromeRules(settingsRules() + R"(
        #historyTab { background: @window; }
        #historyRail { background: @base; }
        QScrollArea#historyDetailScroll { background: @base; border: none; border-left: 1px solid @line; }
        QSplitter#historySplit::handle { background: @line; }
        QToolButton#historyRootButton { border: 1px solid @line; border-radius: 6px; padding: 4px 8px; background: @base;
                                        color: @text; }
        QToolButton#historyRootButton:hover { background: @hover; }
        QToolButton#historyRootButton::menu-indicator { subcontrol-position: right center; right: 6px; }
        QToolButton#historyMore { border: 1px solid @line; border-radius: 6px; padding: 4px 10px; background: @base;
                                  color: @text; font-weight: bold; }
        QToolButton#historyMore:hover { background: @hover; }
        QToolButton#historyMore::menu-indicator { width: 0; }
        QPushButton#historyCompare:checked { background: @tint; border-color: @accent; color: @accentText;
                                             font-weight: bold; }
        QTreeView#historyTable { background: @base; border: none; border-top-left-radius: 9px;
                                   border-top-right-radius: 9px; }
        QTreeView#historyTable::item { border: none; }
        QTreeView#historyTable::item:hover { background: @hover; }
        QTreeView#historyTable::item:selected { background: @tint; color: @text; }
        QTreeView#historyTable QHeaderView::section { background: @base; color: @muted; border: none;
                                                        border-bottom: 1px solid @line; padding: 6px 8px; }
        QFrame#historyListFooter { background: @window; border: none; border-top: 1px solid @line;
                                   border-bottom-left-radius: 9px; border-bottom-right-radius: 9px; }
        QLabel#historyDetailTitle { font-size: 18px; font-weight: bold; }
        QLabel#historyDetailState { border-radius: 10px; padding: 2px 9px; font-weight: bold; }
        QFrame#historyEnergyBox { background: @window; border: none; border-radius: 8px; }
        QFrame#historyEnergyBox[compare="true"] { background: @tint; border: 1px solid @accent; }
        QLabel#historyEnergyValue { font-family: monospace; font-size: 22px; font-weight: 600; }
        QFrame#historyEnergyBox[compare="true"] QLabel#historyEnergyValue,
        QFrame#historyEnergyBox[compare="true"] QLabel#historyEnergySuffix { color: @accentText; font-weight: bold; }
        QFrame#historyProgressBox { background: @base; border: 1px solid @line; border-radius: 8px; }
        QLabel[tile="true"] { background: @window; border: 1px solid @line; border-radius: 6px; padding: 5px 8px; }
        QFrame#historyRepairBox { background: @candidate; border: 1px solid @candidateLine; border-radius: 8px; }
        QFrame#historyRepairBox QLabel { color: @candidateText; }
        QFrame#historyTrashRow { border: none; border-top: 1px solid @hover; }
        QFrame#historyEmptyCard { background: @base; border: 1px dashed @line; border-radius: 12px; }
        QPlainTextEdit#historyMemo { background: @base; border: 1px solid @line; border-radius: 6px; padding: 2px; }
    )",
                              pal) +
                  pillRules("QLabel#historyDetailState", "pill", ChromeColors(pal)));
    setFilesOpen(filesView->isFilesOpen(), false);
}
} // namespace mf
