// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <QObject>
#include <QString>
class QAction;
class QButtonGroup;
class QMenu;
class QPalette;
class QPushButton;
class QTabWidget;
class QToolButton;
class QWidget;
namespace mf {
class HeaderBar;

// The top header bar of the main window: application identity, document menu button,
// workflow step buttons synced to workspace tabs, Undo/Redo buttons and run/stop controls.
class WorkspaceHeader : public QObject {
    Q_OBJECT
  public:
    WorkspaceHeader(QTabWidget *workspaceTabs, QWidget *parent = nullptr);
    HeaderBar *widget() const {
        return bar;
    }
    void setDocumentMenu(QMenu *menu);
    void setRunAction(QAction *runAction);
    void setDocumentTitle(const QString &name, const QString &path, const QString &mark);
    void setUndoState(bool candidate, bool canUndo, const QString &undoText, bool canRedo,
                      const QString &redoText);
    void showRun(bool active, const QString &text, bool stoppable);
    void syncWorkflowSteps();
    void applyChromeStyle(const QPalette &palette);
  signals:
    void stepRequested(int index);
    void undoRequested();
    void redoRequested();
    void runPanelToggleRequested();
    void stopRequested();

  private:
    QTabWidget *tabs = nullptr;
    HeaderBar *bar = nullptr;
    QWidget *workflowSteps = nullptr;
    QButtonGroup *stepGroup = nullptr;
    QToolButton *documentButton = nullptr, *runButton = nullptr, *headerStop = nullptr, *runPill = nullptr;
    QPushButton *undoButton = nullptr, *redoButton = nullptr;
};
} // namespace mf
