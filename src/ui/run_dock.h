// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "nwchem/nwchem_execution.h"
#include "nwchem/nwchem_run.h"
#include "ui/editor_context.h"
#include <QFrame>
#include <QStringDecoder>
#include <QTimer>
class QCheckBox;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QSplitter;
class QSystemTrayIcon;
class QToolButton;
namespace mf {
class ChoiceButtons;
class RunProgress;
class SettingsCard;

// The run panel docked below the workspace tabs: current/last run state, progress criteria,
// incremental log viewer, status-bar pill and desktop completion notification.
class RunDockPanel : public QFrame {
    Q_OBJECT
  public:
    RunDockPanel(UiServices &uiContext, WorkspaceActions &workspace, QWidget *parent = nullptr);
    void dockTo(QSplitter *split);
    void showPanel(bool show = true);
    bool isShown() const;
    void showWorkspace();
    void resultsShown();
    void setCloseOnResults(bool close);
    void selectOutputChannel();
    void selectErrorChannel();
    void updateRun(const ExecutionPlan &saved, const NwchemRun &run, const QString &resultSummary);
    void notifyEnded(const QString &directory, RunState state);
    void applyChromeStyle();
  signals:
    void toggled(bool shown);
    void stopRequested();
    void restartRequested(QString directory, QString mode);
    void historyRequested(QString directory);
    void resultsRequested(QString directory);

  protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

  private:
    UiServices &uiContext;
    WorkspaceActions &workspace;
    QSplitter *dock = nullptr;
    QToolButton *maximize = nullptr;
    QToolButton *runStatus = nullptr;
    QLabel *state = nullptr, *location = nullptr, *statePill = nullptr, *timing = nullptr, *logName = nullptr,
           *remoteLine = nullptr;
    RunProgress *progress = nullptr;
    QComboBox *logChannel = nullptr;
    ChoiceButtons *channelButtons = nullptr;
    QPlainTextEdit *log = nullptr;
    QCheckBox *follow = nullptr;
    QPushButton *openFolder = nullptr, *viewResults = nullptr, *stopRun = nullptr,
                *diagnosisSetting = nullptr, *continueRun = nullptr;
    SettingsCard *runCard = nullptr;
    QSystemTrayIcon *tray = nullptr;
    QTimer trayHideTimer;
    QString currentDirectory;
    QJsonObject currentRunManifest;
    QString continueKey;
    bool continuable = false;
    int panelHeight = 0;
    bool panelFull = false;
    bool panelTight = false;
    bool closeOnResults = false;
    QString logPath;
    qint64 logOffset = -1;
    QStringDecoder logDecoder{QStringDecoder::Utf8};
    void place();
    void appendLog(const QString &directory);
};
} // namespace mf
