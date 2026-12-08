// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/history_files_view.h"
#include "foundation/i18n.h"
#include "model/settings.h"
#include "nwchem/history.h"
#include "nwchem/run_record.h"
#include "ui/editor_context.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayout>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QSplitter>
#include <QStackedWidget>
#include <QToolButton>
#include <algorithm>

namespace mf {
namespace {
void showText(QPlainTextEdit *edit, const QString &value, bool follow = false) {
    if (edit->toPlainText() == value)
        return;
    const int old = edit->verticalScrollBar()->value();
    edit->setPlainText(value);
    edit->verticalScrollBar()->setValue(follow ? edit->verticalScrollBar()->maximum() : old);
}
} // namespace

HistoryFilesView::HistoryFilesView(QWidget *parent) : SettingsCard(tr("ファイル", "job files"), parent) {
    setObjectName("historyFilesCard");
    filesToggle = setCollapsible(filesOpen);
    filesToggle->setObjectName("historyFilesToggle");
    fileChoice = new QComboBox;
    fileChoice->setObjectName("historyFile");
    fileChoice->addItem(tr("保存した入力（input.nw）"), JobFile::input);
    fileChoice->addItem(tr("標準出力（output.out・末尾128 KiB）"), JobFile::output);
    fileChoice->addItem(tr("標準エラー（stderr.err・末尾128 KiB）"), JobFile::errors);
    fileChoice->addItem(tr("実行記録（run.json）"), JobFile::record);
    auto *fileButtons = new ChoiceButtons(fileChoice, ChoiceButtons::Segments,
                                          {tr("入力"), tr("標準出力"), tr("標準エラー"), tr("実行記録")});
    fileButtons->setObjectName("historyFiles");
    header()->insertWidget(2, fileButtons);
    fileName = captionLabel({});
    fileName->setObjectName("historyFileName");
    fileName->setWordWrap(false);
    fileName->setProperty("mono", true);
    header()->insertWidget(3, fileName);
    follow = new QCheckBox(tr("追尾"));
    follow->setObjectName("historyFollow");
    follow->setChecked(true);
    follow->setToolTip(tr("表示中は1秒ごとにログの末尾（128 KiB）を読み直し、最後の行を表示します。"));
    header()->addWidget(follow);
    copyFile = copyButton("historyCopyFile", tr("表示中のファイルをコピー"));
    header()->addWidget(copyFile);
    fileStack = new QStackedWidget;
    const auto pane = [&](const QString &name) {
        auto *p = logView(name);
        fileStack->addWidget(p);
        return p;
    };
    input = pane("historyInput");
    output = pane("historyOutput");
    errors = pane("historyError");
    record = pane("historyRecord");
    fileStack->setMinimumHeight(120);
    body()->addWidget(fileStack, 1);

    connect(fileChoice, &QComboBox::currentIndexChanged, this, [this](int index) {
        fileStack->setCurrentIndex(index);
        const auto name = fileChoice->currentData().toString();
        fileName->setText(index == 1 || index == 2 ? tr("%1 · 末尾 128 KiB").arg(name) : name);
        follow->setEnabled(index == 1 || index == 2);
        if (!filesOpen)
            emit openToggled(true);
        else if (index == 1 || index == 2)
            emit refreshLogsRequested(false);
    });
    fileChoice->setCurrentIndex(1);
    connect(follow, &QCheckBox::toggled, this, [this](bool on) {
        if (on)
            emit refreshLogsRequested(true);
    });
    connect(copyFile, &QToolButton::clicked, this, [this] {
        QApplication::clipboard()->setText(
            static_cast<QPlainTextEdit *>(fileStack->currentWidget())->toPlainText());
    });
    connect(filesToggle, &QToolButton::clicked, this, &HistoryFilesView::openToggled);
}

bool HistoryFilesView::followChecked() const {
    return follow->isChecked();
}

void HistoryFilesView::clear() {
    logStamps[0] = logStamps[1] = {};
    for (auto *p : {input, output, errors, record})
        p->clear();
}

void HistoryFilesView::loadJob(const QString &directory) {
    for (auto pair : {std::pair{input, JobFile::input}, std::pair{record, JobFile::record}}) {
        try {
            showText(pair.first, historyText(directory, pair.second));
        } catch (const std::exception &error) {
            showText(pair.first, QString::fromUtf8(error.what()));
        }
    }
    updateLogs(directory, true);
}

void HistoryFilesView::updateLogs(const QString &directory, bool force) {
    if (directory.isEmpty())
        return;
    const int currentTab = fileChoice->currentIndex();
    const std::pair<QPlainTextEdit *, const char *> panes[2] = {{output, JobFile::output},
                                                                {errors, JobFile::errors}};
    for (int i = 0; i < 2; ++i) {
        // Periodic timer updates only the visible log tab (1: output, 2: errors) when changed on disk.
        if (!force && currentTab != i + 1)
            continue;
        const QFileInfo info(jobFile(directory, panes[i].second));
        const LogStamp stamp{directory, info.exists() ? info.size() : -1,
                             info.exists() ? info.lastModified().toMSecsSinceEpoch() : -1, info.exists()};
        if (!force && logStamps[i] == stamp)
            continue;
        logStamps[i] = stamp;
        try {
            showText(panes[i].first, historyText(directory, panes[i].second, true), follow->isChecked());
        } catch (const std::exception &error) {
            showText(panes[i].first, QString::fromUtf8(error.what()));
        }
    }
}

void HistoryFilesView::applyOpenState(bool open, QSplitter *split, bool remember, UiServices &uiContext) {
    if (filesOpen && !open && split->sizes().value(1) > 80)
        filesHeight = split->sizes().value(1);
    filesOpen = open;
    if (remember)
        uiContext.setPreference(Preference::historyFilesOpen, open);
    setOpen(open);
    for (QWidget *w :
         {static_cast<QWidget *>(fileName), static_cast<QWidget *>(follow), static_cast<QWidget *>(copyFile)})
        w->setVisible(open);
    const auto m = layout()->contentsMargins();
    const int closed = m.top() + m.bottom() + header()->sizeHint().height() + 2;
    setMaximumHeight(open ? QWIDGETSIZE_MAX : closed);
    const int total = split->height() > 0 ? split->height() : 600;
    const int files = open ? filesHeight : closed;
    split->setSizes({std::max(160, total - files - split->handleWidth()), files});
}
} // namespace mf
