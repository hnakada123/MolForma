// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "nwchem/history.h"
#include "ui/editor_context.h"
#include <QHash>
#include <QSet>
#include <QTimer>
#include <QWidget>
#include <optional>
class QAction;
class QComboBox;
class QFrame;
class QLabel;
class QLineEdit;
class QPushButton;
class QSplitter;
class QStackedWidget;
class QToolButton;
class QTreeView;
namespace mf {
class NwchemRun;
class ChoiceButtons;
class HistoryDetailView;
class HistoryFilesView;
class HistoryModel;
class ToolbarFit;
// "履歴": orchestrates the job list (HistoryModel + HistoryJobDelegate), collapsible file viewer
// (HistoryFilesView), right-rail details (HistoryDetailView), root switching, scanning, and job actions.
class HistoryPanel : public QWidget {
    Q_OBJECT
  public:
    HistoryPanel(EditorContext &editorContext, UiServices &uiContext, const NwchemRun &run,
                 QWidget *parent = nullptr);
    void refresh();
    void setRoot(const QString &path, bool remember = true);
    QString rootDirectory() const {
        return root;
    }
    void selectDirectory(const QString &path);
    void notifyJob(const QString &path);
    QString selectedDirectory() const;
    bool scanning() const {
        return scan.active();
    }
    void reuseSelected();
    void restartSelected(const QString &mode);
    QVector<HistoryEntry> visibleEntries() const;
    void exportCsv(const QString &path) const;
    void setComparing(bool on);
    void applyChromeStyle();
    void cancelScan() {
        scan.cancel();
    }
    bool containsDirectory(const QString &directory) const;
    qsizetype entryCount() const {
        return entries.size();
    }
    QString message() const;
    void openResult();
    void trashSelected();
    void repairSelected();
    void importRun(const QString &path = {});

  signals:
    void reuseRequested(QString directory);
    void restartRequested(QString directory, QString mode);
    void resultsRequested(QString directory);
    void executionCommitRequested();
    void stopRequested();
    void runPanelRequested();

  protected:
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

  private:
    EditorContext &editorContext;
    UiServices &uiContext;
    const NwchemRun &run;
    HistoryScan scan;
    QTimer timer;
    QVector<HistoryEntry> entries;
    QStringList listed;
    QString root, pendingSelection;
    QString reference;
    QSet<QString> changedJobs;
    QHash<QString, std::optional<HistoryMolecule>> molecules;
    bool followsExecution = true, scanned = false, comparing = false;
    bool filesOpenBeforeComparing = true, grouped = true;
    bool compactToolbar = false;
    bool narrowList = false;
    ToolbarFit *toolbarFit = nullptr;
    int sortColumn = 4;
    Qt::SortOrder sortOrder = Qt::DescendingOrder;
    // Toolbar and banner.
    QToolButton *rootButton = nullptr;
    QAction *browseAction = nullptr, *executionRootAction = nullptr, *csv = nullptr;
    QLineEdit *search = nullptr;
    QComboBox *filter = nullptr, *energyUnit = nullptr;
    ChoiceButtons *filterButtons = nullptr, *unitButtons = nullptr;
    QPushButton *compare = nullptr, *cancel = nullptr, *refreshButton = nullptr, *repairAll = nullptr;
    QFrame *orphanBanner = nullptr;
    QLabel *orphanText = nullptr;
    // List, files, and detail subviews.
    QStackedWidget *pages = nullptr;
    QSplitter *listSplit = nullptr;
    QTreeView *table = nullptr;
    HistoryModel *model = nullptr;
    QLabel *status = nullptr, *note = nullptr;
    HistoryFilesView *filesView = nullptr;
    HistoryDetailView *detailView = nullptr;
    // Empty folder page.
    QLabel *emptyTitle = nullptr, *emptyText = nullptr, *emptyExecution = nullptr;
    QPushButton *emptyBack = nullptr;

    const HistoryEntry *entry(const QString &directory) const;
    const HistoryEntry *selectedEntry() const;
    QString activeDirectory() const;
    QString executionRoot() const;
    void populate(bool reloadDetails = true);
    void updateRow(const HistoryEntry &e);
    void updateToolbar();
    void showEmptyPage();
    void showDetails();
    void updateLive();
    void updateActions();
    void setFilesOpen(bool open, bool remember = true);
    void fitDetail();
    void saveMemo(const QString &directory, const QString &text);
    void repairOrphans();
    void repairOrReconnect(const QString &directory);
};
} // namespace mf
