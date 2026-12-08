// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/workspace_header.h"
#include "foundation/i18n.h"
#include "ui/editor_chrome.h"
#include "ui/help_dialogs.h"
#include "ui/line_icons.h"
#include "ui/theme.h"
#include <QDir>
#include <QRegularExpression>
#include <QtWidgets>

namespace mf {
WorkspaceHeader::WorkspaceHeader(QTabWidget *workspaceTabs, QWidget *parent)
    : QObject(parent), tabs(workspaceTabs) {
    initManualResources(); // The application icon.
    auto *identity = new QWidget;
    auto *left = new QHBoxLayout(identity);
    left->setContentsMargins(0, 0, 0, 0);
    left->setSpacing(10);
    auto *logo = new QLabel;
    logo->setPixmap(QIcon(":/icons/molforma.png").pixmap(QSize(26, 26)));
    left->addWidget(logo);
    auto *name = new QLabel("MolForma");
    name->setObjectName("appName");
    auto nameFont = name->font();
    nameFont.setBold(true);
    if (nameFont.pointSizeF() > 0)
        nameFont.setPointSizeF(nameFont.pointSizeF() * 1.15);
    name->setFont(nameFont);
    left->addWidget(name);
    auto *rule = new QFrame;
    rule->setFrameShape(QFrame::VLine);
    rule->setFrameShadow(QFrame::Sunken);
    left->addWidget(rule);
    // The open file; its menu creates, opens and saves (the "ファイル" menu has the same).
    documentButton = new QToolButton;
    documentButton->setObjectName("documentButton");
    documentButton->setIcon(lineIcon("document"));
    documentButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    documentButton->setPopupMode(QToolButton::InstantPopup);
    documentButton->setToolTip(tr("新規・開く・保存・SMILESから作成"));
    left->addWidget(documentButton);

    // The workflow: one step per tab, in the order of building, setting up and running a calculation.
    workflowSteps = new QWidget;
    workflowSteps->setObjectName("workflowSteps");
    auto *steps = new QHBoxLayout(workflowSteps);
    steps->setContentsMargins(0, 0, 0, 0);
    steps->setSpacing(2);
    stepGroup = new QButtonGroup(this);
    static const QRegularExpression numbered(R"(^(\d) (.+)$)");
    bool numberedSteps = true;
    for (int i = 0; i < tabs->count(); ++i) {
        const auto text = tabs->tabText(i);
        const auto match = numbered.match(text);
        if (numberedSteps && !match.hasMatch()) {
            numberedSteps = false; // Results and history are looked at, not steps of a calculation.
            auto *gap = new QFrame;
            gap->setFrameShape(QFrame::VLine);
            gap->setFrameShadow(QFrame::Sunken);
            steps->addSpacing(6);
            steps->addWidget(gap);
            steps->addSpacing(6);
        }
        auto *b = new QToolButton;
        b->setObjectName(QString("workflowStep_%1").arg(i + 1));
        b->setText(match.hasMatch() ? match.captured(2) : text);
        if (match.hasMatch()) {
            b->setIcon(stepIcon(match.captured(1).toInt()));
            b->setIconSize(QSize(18, 18));
            b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        }
        b->setAccessibleName(text);
        b->setCheckable(true);
        steps->addWidget(b);
        stepGroup->addButton(b, i);
        connect(b, &QToolButton::clicked, this, [this, i] { emit stepRequested(i); });
    }
    connect(tabs, &QTabWidget::currentChanged, this, [this](int index) {
        if (auto *b = stepGroup->button(index))
            b->setChecked(true);
    });
    if (auto *current = stepGroup->button(tabs->currentIndex()))
        current->setChecked(true);

    auto *actions = new QWidget;
    auto *right = new QHBoxLayout(actions);
    right->setContentsMargins(0, 0, 0, 0);
    right->setSpacing(6);
    // One history for the molecule and the settings of every tab, so Undo/Redo sit in the header.
    const auto history = [&](const QString &text, const QString &icon, const QString &objectName) {
        auto *b = new QPushButton;
        b->setObjectName(objectName);
        b->setIcon(lineIcon(icon));
        b->setIconSize(QSize(18, 18));
        b->setAccessibleName(text);
        b->setToolTip(text);
        right->addWidget(b);
        return b;
    };
    undoButton = history(tr("元に戻す"), "undo", "editorUndo");
    connect(undoButton, &QPushButton::clicked, this, &WorkspaceHeader::undoRequested);
    redoButton = history(tr("やり直す"), "redo", "editorRedo");
    connect(redoButton, &QPushButton::clicked, this, &WorkspaceHeader::redoRequested);
    runPill = new QToolButton;
    runPill->setObjectName("runStatePill");
    runPill->setToolTip(tr("実行状況とログの表示を切り替えます。"));
    runPill->hide();
    connect(runPill, &QToolButton::clicked, this, &WorkspaceHeader::runPanelToggleRequested);
    right->addSpacing(4);
    right->addWidget(runPill);
    headerStop = new QToolButton;
    headerStop->setObjectName("headerStop");
    headerStop->setText(tr("停止"));
    headerStop->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    headerStop->setToolTip(tr("実行中のNWChemを停止します（確認してから停止）。"));
    headerStop->hide();
    right->addWidget(headerStop);
    connect(headerStop, &QToolButton::clicked, this, &WorkspaceHeader::stopRequested);
    runButton = new QToolButton;
    runButton->setObjectName("runButton");
    runButton->setText(tr("計算を実行"));
    runButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    runButton->setToolTip(tr("入力一式を新しいジョブフォルダーに保存し、NWChemを起動します（F5）。"));
    right->addSpacing(4);
    right->addWidget(runButton);

    bar = new HeaderBar(identity, workflowSteps, actions);
    bar->setObjectName("headerBar");
    bar->setAttribute(Qt::WA_StyledBackground);
    syncWorkflowSteps();
}

void WorkspaceHeader::setDocumentMenu(QMenu *menu) {
    documentButton->setMenu(menu);
}

void WorkspaceHeader::setRunAction(QAction *runAction) {
    connect(runButton, &QToolButton::clicked, runAction, &QAction::trigger);
    connect(runAction, &QAction::enabledChanged, runButton, &QToolButton::setEnabled);
}

void WorkspaceHeader::setDocumentTitle(const QString &name, const QString &path, const QString &mark) {
    documentButton->setText(documentButton->fontMetrics().elidedText(name, Qt::ElideMiddle, 220) + mark);
    documentButton->setToolTip(tr("%1\n新規・開く・保存・SMILESから作成")
                                   .arg(path.isEmpty() ? name : QDir::toNativeSeparators(path)));
}

void WorkspaceHeader::setUndoState(bool candidate, bool canUndo, const QString &undoText, bool canRedo,
                                   const QString &redoText) {
    undoButton->setEnabled(candidate || canUndo);
    redoButton->setEnabled(!candidate && canRedo);
    undoButton->setToolTip(candidate ? tr("候補を取消")
                           : canUndo ? tr("元に戻す: %1").arg(undoText)
                                     : tr("元に戻す操作はありません"));
    redoButton->setToolTip(canRedo ? tr("やり直す: %1").arg(redoText) : tr("やり直す操作はありません"));
}

void WorkspaceHeader::showRun(bool active, const QString &text, bool stoppable) {
    runPill->setText(text);
    runPill->setVisible(active);
    headerStop->setVisible(active);
    headerStop->setEnabled(stoppable);
    runButton->setVisible(!active);
}

void WorkspaceHeader::syncWorkflowSteps() {
    if (!stepGroup || !tabs)
        return;
    for (int i = 0; i < tabs->count(); ++i) {
        auto *b = stepGroup->button(i);
        if (!b)
            continue;
        const auto tip = tabs->tabToolTip(i);
        b->setToolTip(tr("「%1」を表示します（Ctrl+%2）%3")
                          .arg(tabs->tabText(i))
                          .arg(i + 1)
                          .arg(tip.isEmpty() ? QString() : "\n" + tip));
        // The input preview marks an input that cannot be generated, as on its tab.
        setStyledProperty(b, "failed", tabs->tabBar()->tabTextColor(i).isValid());
    }
}

void WorkspaceHeader::applyChromeStyle(const QPalette &palette) {
    if (!bar)
        return;
    const ChromeColors c(palette);
    bar->setStyleSheet(chromeRules(R"(
        #headerBar { background: @base; border-bottom: 1px solid @line; }
        QToolButton { border: none; border-radius: 6px; padding: 5px 9px; color: @text; }
        QToolButton:hover { background: @hover; }
        QToolButton:checked { background: @tint; color: @accentText; font-weight: bold; }
        QToolButton[failed="true"] { color: @error; }
        QToolButton#documentButton { color: @muted; }
        QPushButton { border: 1px solid @line; border-radius: 6px; background: @base; padding: 6px; }
        QPushButton:hover { background: @hover; }
        QPushButton:disabled { border-color: @hover; }
        QToolButton#runButton { background: @accent; color: @onAccent; font-weight: bold; padding: 6px 14px; }
        QToolButton#runButton:hover { background: @accentHover; }
        QToolButton#runButton:disabled { background: @line; color: @muted; }
        QToolButton#runStatePill { background: @tint; color: @accentText; border-radius: 12px; padding: 4px 11px;
                                   font-weight: bold; }
        QToolButton#runStatePill:hover { background: @hover; }
        QToolButton#headerStop { border: 1px solid @error; color: @error; font-weight: bold; padding: 5px 12px; }
        QToolButton#headerStop:hover { background: @badTint; }
    )",
                                   palette));
    runButton->setIcon(lineIcon("play", c.onAccent));
    headerStop->setIcon(lineIcon("stop", c.bad));
}
} // namespace mf
