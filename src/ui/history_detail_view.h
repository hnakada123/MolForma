// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "nwchem/history.h"
#include "ui/history_model.h"
#include <QScrollArea>
#include <QTimer>
#include <QVector>
#include <optional>

class QFrame;
class QGridLayout;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QToolButton;
class QWidget;

namespace mf {
class EditorContext;
class ElidedLabel;
class RunProgress;

struct HistoryDetailContext {
    bool owned = false;
    bool comparing = false;
    const HistoryEnergyUnit *unit = nullptr;
    const HistoryEntry *reference = nullptr;
    std::optional<HistoryMolecule> molecule;
    qint64 activeElapsedSeconds = 0;
    bool memoOutsideMcp = false;
};

struct HistoryActionContext {
    bool owned = false;
    bool comparing = false;
    QString referenceDirectory;
    RunState activeRunState = RunState::Idle;
    bool editorFree = true;
    bool hasCandidate = false;
};

// Right-rail detail column of HistoryPanel: title/state, energy/ΔE or live RunProgress, reusable
// fact grid, debounced memo editor, action grid, orphan repair box, and trash row.
class HistoryDetailView : public QScrollArea {
    Q_OBJECT
  public:
    explicit HistoryDetailView(EditorContext &editorContext, QWidget *parent = nullptr);
    void clear();
    void showEntry(const HistoryEntry &e, const HistoryDetailContext &ctx);
    void updateLive(const QString &directory, RunState state, qint64 elapsedSeconds);
    void updateActions(const HistoryEntry *e, const HistoryActionContext &ctx);
    void flushMemo();
    void setMemoError(const QString &error);
    bool isDetailVisible() const;

  signals:
    void resultsRequested();
    void reuseRequested();
    void restartRequested(QString mode);
    void folderRequested();
    void registerRunRequested();
    void stopRequested();
    void referenceRequested();
    void executionPanelRequested();
    void stopComparingRequested();
    void repairRequested();
    void trashRequested();
    void memoSaveRequested(QString directory, QString text);

  protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

  private:
    struct FactRow {
        QLabel *name = nullptr;
        QLabel *value = nullptr;
    };
    EditorContext &editorContext;
    QWidget *detail = nullptr;
    QLabel *detailEmpty = nullptr, *statePill = nullptr, *level = nullptr, *facts = nullptr;
    ElidedLabel *title = nullptr;
    QFrame *energyBox = nullptr, *progressBox = nullptr, *repairBox = nullptr, *trashRow = nullptr;
    QLabel *energyCaption = nullptr, *energyValue = nullptr, *energySuffix = nullptr, *energyNote = nullptr,
           *progressTiming = nullptr;
    RunProgress *progress = nullptr;
    QGridLayout *factGrid = nullptr, *actionGrid = nullptr;
    QVector<FactRow> factRows;
    QLabel *folderLabel = nullptr, *folderPath = nullptr;
    QWidget *folderWidget = nullptr;
    QToolButton *folderCopy = nullptr;
    QString folderDirectory;
    QWidget *memoBox = nullptr;
    QPlainTextEdit *memo = nullptr;
    QLabel *memoStatus = nullptr, *repairNote = nullptr, *trashNote = nullptr;
    QTimer memoTimer;
    QString memoDirectory;
    bool loadingMemo = false;
    QString resumeKey, resumeReason;
    QPushButton *resume = nullptr, *next = nullptr, *registerRun = nullptr;
    QPushButton *viewer = nullptr, *reuse = nullptr, *folder = nullptr, *stop = nullptr, *repair = nullptr,
                *trash = nullptr, *setReference = nullptr, *showExecution = nullptr, *stopComparing = nullptr;

    void showEnergy(const HistoryEntry &e, const HistoryDetailContext &ctx);
    void showFacts(const HistoryEntry &e, const HistoryDetailContext &ctx);
    void arrangeActions(const HistoryEntry *e, bool owned, bool comparing);
};
} // namespace mf
