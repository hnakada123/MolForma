// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "ui/settings_widgets.h"
#include <QString>

class QCheckBox;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QSplitter;
class QStackedWidget;
class QToolButton;

namespace mf {
class UiServices;

// Collapsible file viewer beneath the history list (input.nw, output.out tail, stderr.err tail, run.json).
class HistoryFilesView : public SettingsCard {
    Q_OBJECT
  public:
    explicit HistoryFilesView(QWidget *parent = nullptr);
    void loadJob(const QString &directory);
    void clear();
    void updateLogs(const QString &directory, bool force = false);
    void applyOpenState(bool open, QSplitter *split, bool remember, UiServices &uiContext);
    bool isFilesOpen() const {
        return filesOpen;
    }
    bool followChecked() const;

  signals:
    void openToggled(bool open);
    void refreshLogsRequested(bool force);

  private:
    struct LogStamp {
        QString directory;
        qint64 size = -1, modifiedMs = -1;
        bool exists = false;
        bool operator==(const LogStamp &) const = default;
    };
    LogStamp logStamps[2];
    bool filesOpen = true;
    int filesHeight = 240;
    QToolButton *filesToggle = nullptr, *copyFile = nullptr;
    QComboBox *fileChoice = nullptr;
    QLabel *fileName = nullptr;
    QCheckBox *follow = nullptr;
    QStackedWidget *fileStack = nullptr;
    QPlainTextEdit *input = nullptr, *output = nullptr, *errors = nullptr, *record = nullptr;
};
} // namespace mf
