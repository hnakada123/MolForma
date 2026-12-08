// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/results_panel.h"
#include "editing/coordinates.h"
#include "foundation/files.h"
#include "foundation/i18n.h"
#include "model/geometry.h"
#include "model/settings.h"
#include "model/units.h"
#include "nwchem/result_files.h"
#include "nwchem/run_record.h"
#include "results/molden_orbitals.h"
#include "results/result_bundle.h"
#include "results/result_properties.h"
#include "ui/chrome_layouts.h"
#include "ui/cube_combine_dialog.h"
#include "ui/editor_chrome.h"
#include "ui/editor_context.h"
#include "ui/line_icons.h"
#include "ui/molecule_view.h"
#include "ui/property_geometry_view.h"
#include "ui/result_charts.h"
#include "ui/result_detail.h"
#include "ui/result_energies_view.h"
#include "ui/result_excitations_view.h"
#include "ui/result_export.h"
#include "ui/result_measurement.h"
#include "ui/result_optimization_view.h"
#include "ui/result_orbitals_view.h"
#include "ui/result_overview_view.h"
#include "ui/result_path_view.h"
#include "ui/result_properties_view.h"
#include "ui/result_surface_view.h"
#include "ui/result_vibrations_view.h"
#include "ui/settings_widgets.h"
#include "ui/spectroscopy_view.h"
#include "ui/theme.h"
#include "ui/view_controls.h"
#include <QScopeGuard>
#include <QtWidgets>
#include <algorithm>
#include <cmath>

namespace mf {
using namespace result_detail;
namespace {
QString orbitalKey(int orbital, double iso, const QString &normalization, int divisions) {
    return QString::fromUtf8(
        QJsonDocument(QJsonArray{orbital, iso, normalization, divisions}).toJson(QJsonDocument::Compact));
}
QString formatName(const QString &format) {
    return format == "NWChem" ? tr("NWChem 出力") : format;
}
void repolishAll(QWidget *widget) {
    auto widgets = widget->findChildren<QWidget *>();
    widgets << widget;
    for (auto *w : std::as_const(widgets)) {
        w->style()->unpolish(w);
        w->style()->polish(w);
    }
}
void setChip(QLabel *chip, const QString &text, const QString &tone, const QString &tip = {}) {
    chip->setText(text);
    chip->setToolTip(tip);
    chip->setVisible(!text.isEmpty());
    if (chip->property("chip").toString() != tone) {
        chip->setProperty("chip", tone);
        repolishAll(chip);
    }
}
void requireResultIndex(int index, qsizetype size) {
    if (index < 0 || index >= size)
        fail(tr("結果の選択番号が範囲外です。"));
}
} // namespace

ResultsPanel::ResultsPanel(EditorContext &editorServices, UiServices &uiServices,
                           WorkspaceActions &workspaceActions, QWidget *parent)
    : QWidget(parent), editorContext(editorServices), uiContext(uiServices), workspace(workspaceActions) {
    setObjectName("resultsTab");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(buildBar());
    auto *body = new QWidget;
    auto *bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(10, 10, 10, 10);
    auto *split = new QSplitter;
    split->setChildrenCollapsible(false);
    split->setHandleWidth(10);
    bodyLayout->addWidget(split);
    layout->addWidget(body, 1);
    split->addWidget(buildViewCard());
    split->addWidget(buildDetails());
    buildTabs();
    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 2);
    split->setSizes({780, 540});
    connectActions();
    display(true);
    updateActions();
}

QWidget *ResultsPanel::buildBar() {
    resultBar = new QFrame;
    resultBar->setObjectName("resultBar");
    auto *bar = new FlowLayout(resultBar, 8, 6);
    bar->setContentsMargins(14, 8, 14, 8);
    jobIcon = new QLabel;
    jobIcon->setObjectName("resultsJobIcon");
    jobLabel = new ElidedLabel;
    jobLabel->setObjectName("resultsJob");
    jobLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    jobLabel->setMaximumWidth(300);
    files = new QComboBox;
    files->setObjectName("resultsFiles");
    files->setAccessibleName(tr("結果ファイル"));
    files->setToolTip(tr("ジョブフォルダーの結果ファイル。選ぶとすぐに読み込みます。"));
    files->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    files->setMinimumContentsLength(20);
    formatChip = new QLabel;
    formatChip->setObjectName("resultsFormat");
    outcomeChip = new QLabel;
    outcomeChip->setObjectName("resultsOutcome");
    emptyHint = new QLabel(tr("結果ファイルまたはジョブフォルダーを開いてください。"));
    emptyHint->setObjectName("resultsEmptyHint");
    for (QWidget *w : {static_cast<QWidget *>(jobIcon), static_cast<QWidget *>(jobLabel),
                       static_cast<QWidget *>(files), static_cast<QWidget *>(formatChip),
                       static_cast<QWidget *>(outcomeChip), static_cast<QWidget *>(emptyHint)})
        bar->addWidget(w);
    bar->addItem(new QSpacerItem(0, 0, QSizePolicy::Expanding, QSizePolicy::Minimum));
    openButton = new QToolButton;
    openButton->setObjectName("resultsOpen");
    openButton->setText(tr("開く…"));
    openButton->setIcon(lineIcon("folder"));
    openButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    openButton->setPopupMode(QToolButton::MenuButtonPopup);
    openButton->setToolTip(
        tr("結果ファイル（NWChem出力・XYZ・CUBE・MOLDEN）を開きます。▾ からジョブフォルダーも"
           "開けます。"));
    auto *openMenu = new QMenu(openButton);
    auto *openFileAction = openMenu->addAction(lineIcon("document"), tr("結果ファイルを開く…"));
    auto *openDirectoryAction = openMenu->addAction(lineIcon("folder"), tr("ジョブフォルダーを開く…"));
    openDirectoryAction->setObjectName("resultsDirectory");
    openButton->setMenu(openMenu);
    reload = new QPushButton(lineIcon("refresh"), QString());
    reload->setObjectName("resultsReload");
    reload->setToolTip(tr("再読込（実行途中のログを更新）"));
    reload->setAccessibleName(tr("再読込"));
    cancel = new QPushButton(lineIcon("close"), tr("中止"));
    cancel->setObjectName("resultsCancel");
    cancel->setToolTip(tr("読込を中止"));
    auto *divider = new QFrame;
    divider->setObjectName("resultsBarDivider");
    divider->setFrameShape(QFrame::VLine);
    divider->setFrameShadow(QFrame::Sunken);
    divider->setFixedHeight(22);
    compareGeometry = new QPushButton(lineIcon("compare"), tr("分子と比較"));
    compareGeometry->setObjectName("resultsCompare");
    compareGeometry->setToolTip(
        tr("表示中の構造と「1 分子」の分子を重ね合わせ、RMSDを表示します（同じ原子・同じ順番）。"));
    applyGeometry = new QPushButton(lineIcon("apply"), tr("分子へ候補として適用"));
    applyGeometry->setObjectName("resultsApplyStructure");
    applyGeometry->setToolTip(
        tr("表示中の構造の座標を「1 分子」の分子へ候補として適用します。原子の数と順番が同"
           "じ計算結果に使えます。結合・設定は変わりません。"));
    recalculate = new QPushButton(lineIcon("refresh"), tr("再計算を準備"));
    recalculate->setObjectName("resultsPrepareRecalculation");
    recalculate->setToolTip(tr("保存済みの計算条件を読み込み、表示中の構造を候補にします。確定後、新しいジョ"
                               "ブとして実行できます。"));
    connect(recalculate, &QPushButton::clicked, this,
            [this] { uiContext.safe([this] { prepareRecalculation(); }); });
    exportButton = new QToolButton;
    exportButton->setObjectName("resultsExport");
    exportButton->setText(tr("書き出し"));
    exportButton->setIcon(lineIcon("export"));
    exportButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    exportButton->setPopupMode(QToolButton::InstantPopup);
    auto *exportMenu = new QMenu(exportButton);
    saveBundle = exportMenu->addAction(lineIcon("export"), tr("結果を1ファイルに保存…"));
    saveBundle->setObjectName("resultsSaveBundle");
    connect(saveBundle, &QAction::triggered, this, [this] {
        uiContext.safe([this] {
            const auto path =
                QFileDialog::getSaveFileName(this, tr("結果を1ファイルに保存"), "result.molforma-result.json",
                                             "MolForma (*.molforma-result.json)");
            if (!path.isEmpty())
                spectroscopy->saveBundle(path);
        });
    });
    saveXyz = exportMenu->addAction(lineIcon("export"), tr("表示中の構造をXYZで書き出す…"));
    saveXyz->setObjectName("resultsSaveXyz");
    savePng = exportMenu->addAction(lineIcon("image"), tr("3D表示を画像で書き出す…"));
    savePng->setObjectName("resultsSavePng");
    saveFrames = exportMenu->addAction(lineIcon("image"), tr("構造列を動画・連番画像で書き出す…"));
    saveFrames->setObjectName("resultsSaveFrames");
    saveFrames->setToolTip(
        tr("座標スキャン・IRC・NEBの点を経路の順に、ほかは構造列のすべてを、GIF・MP4・PNG連番で"
           "書き出します。"));
    exportButton->setMenu(exportMenu);
    for (QWidget *w : {static_cast<QWidget *>(openButton), static_cast<QWidget *>(reload),
                       static_cast<QWidget *>(cancel), static_cast<QWidget *>(divider),
                       static_cast<QWidget *>(compareGeometry), static_cast<QWidget *>(applyGeometry),
                       static_cast<QWidget *>(recalculate), static_cast<QWidget *>(exportButton)})
        bar->addWidget(w);
    barFit = new ToolbarFit(resultBar, [this](bool compact) {
        for (QAbstractButton *b :
             {static_cast<QAbstractButton *>(compareGeometry), static_cast<QAbstractButton *>(applyGeometry),
              static_cast<QAbstractButton *>(recalculate), static_cast<QAbstractButton *>(exportButton)})
            setIconOnly(b, compact);
    });
    const auto openResultFile = [this] {
        const auto p = QFileDialog::getOpenFileName(
            this, tr("結果ファイルを開く"), folder,
            tr("MolForma・NWChem・可視化 (*.molforma-result.json *.out *.log *.xyz *.cube *.cub "
               "*.molden *.mld *.molde *.normal);;すべて (*)"));
        if (!p.isEmpty())
            openFile(p);
    };
    connect(openButton, &QToolButton::clicked, this, openResultFile);
    connect(openFileAction, &QAction::triggered, this, openResultFile);
    connect(openDirectoryAction, &QAction::triggered, this, [this] {
        const auto p = QFileDialog::getExistingDirectory(this, tr("ジョブフォルダーを開く"), folder);
        if (!p.isEmpty())
            openDirectory(p);
    });
    return resultBar;
}

QWidget *ResultsPanel::buildViewCard() {
    auto *viewCard = new QFrame;
    viewCard->setObjectName("resultsViewCard");
    auto *card = new QVBoxLayout(viewCard);
    card->setContentsMargins(1, 1, 1, 1);
    card->setSpacing(0);
    view = new MoleculeView(rendererChoice(uiContext.preference(Preference::viewRenderer)));
    view->setObjectName("resultsView");
    view->setAcceptDrops(false);
    view->setAngles(-25, 25, 0);
    view->setEmptyMessage(
        tr("NWChem出力・XYZ・CUBE・MOLDENを開いて\n構造・軌道の等値面・振動を確認できます。"));
    auto *viewArea = new OverlayHost(view);
    viewArea->setObjectName("resultsViewArea");
    card->addWidget(viewArea, 1);
    contextChip = new QFrame;
    contextChip->setObjectName("resultsContext");
    auto *context = new QVBoxLayout(contextChip);
    context->setContentsMargins(10, 5, 10, 6);
    context->setSpacing(0);
    contextTitle = new QLabel;
    contextTitle->setObjectName("resultsContextTitle");
    auto bold = contextTitle->font();
    bold.setBold(true);
    contextTitle->setFont(bold);
    contextDetail = new QLabel;
    contextDetail->setObjectName("resultsContextDetail");
    context->addWidget(contextTitle);
    context->addWidget(contextDetail);
    contextChip->hide();
    viewArea->addOverlay(contextChip, Qt::AlignTop | Qt::AlignLeft);
    viewControlsFrame = new ViewControls(view, {{"resultsAxisX", "resultsAxisY", "resultsAxisZ"},
                                                "resultsFit",
                                                "resultsRotation",
                                                "resultsViewMenu",
                                                "resultsRotationPopup",
                                                {"resultsYaw", "resultsPitch", "resultsRoll"}});
    viewControlsFrame->setObjectName("resultsViewControls");
    viewControls << viewControlsFrame->controls();
    auto *labelMenu = new QMenu(viewControlsFrame->menuButton());
    labelMenu->addSection(tr("ラベル"));
    auto *labelGroup = new QActionGroup(labelMenu);
    auto savedLabels = uiContext.preference(Preference::resultLabels, "all").toString();
    if (!QStringList{"all", "heavy", "selection", "none"}.contains(savedLabels))
        savedLabels = "all";
    for (const auto &[label, mode] : {std::pair{QT_TR_NOOP("すべて"), "all"},
                                      {QT_TR_NOOP("水素以外"), "heavy"},
                                      {QT_TR_NOOP("選択した原子"), "selection"},
                                      {QT_TR_NOOP("なし"), "none"}}) {
        auto *a = labelMenu->addAction(tr(label));
        a->setObjectName(QString("resultsLabel_") + mode);
        a->setCheckable(true);
        a->setData(mode);
        a->setChecked(savedLabels == mode);
        labelGroup->addAction(a);
    }
    viewControlsFrame->menuButton()->setMenu(labelMenu);
    viewControlsFrame->menuButton()->setToolTip(tr("元素記号・番号を表示する原子を選びます。"));
    view->setLabelMode(savedLabels);
    connect(labelGroup, &QActionGroup::triggered, this, [this](QAction *a) {
        view->setLabelMode(a->data().toString());
        uiContext.setPreference(Preference::resultLabels, a->data().toString());
    });
    viewArea->addOverlay(viewControlsFrame, Qt::AlignTop | Qt::AlignRight);
    measurement = new ResultMeasurement(view, uiContext);
    viewControls << measurement->controls();
    viewArea->addOverlay(measurement, Qt::AlignBottom | Qt::AlignLeft);
    card->addWidget(buildDock());
    return viewCard;
}

QWidget *ResultsPanel::buildDock() {
    dockFrame = new QFrame;
    dockFrame->setObjectName("resultsDock");
    auto *dockLayout = new QVBoxLayout(dockFrame);
    dockLayout->setContentsMargins(10, 7, 10, 5);
    dockLayout->setSpacing(3);
    dock = new QStackedWidget;
    dock->setObjectName("resultsDockPages");
    dockLayout->addWidget(dock);
    const auto iconButton = [](const QString &icon, const QString &name, const QString &tip) {
        auto *b = new QPushButton(lineIcon(icon), QString());
        b->setObjectName(name);
        b->setToolTip(tip);
        b->setAccessibleName(tip);
        return b;
    };
    const auto group = [](std::initializer_list<QWidget *> widgets, int spacing = 4) {
        auto *g = new QWidget;
        auto *row = new QHBoxLayout(g);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(spacing);
        for (auto *w : widgets)
            row->addWidget(w);
        return g;
    };
    auto *framesPage = new QWidget;
    auto *framesRow = new FlowLayout(framesPage, 10, 4);
    framesRow->setContentsMargins(0, 0, 0, 0);
    firstFrame = iconButton("first", "resultsFirstFrame", tr("最初の構造"));
    playFrames = iconButton("play", "resultsPlayFrames", tr("構造列を再生"));
    playFrames->setProperty("primary", true);
    lastFrame = iconButton("last", "resultsLastFrame", tr("最後の構造"));
    auto *frameLabel = new QLabel(tr("構造"));
    frame = new QSpinBox;
    frame->setObjectName("resultsFrame");
    frameLabel->setBuddy(frame);
    timeline = new FrameTimeline;
    timeline->setObjectName("resultsTimeline");
    frameEnergy = new QLabel;
    frameEnergy->setObjectName("resultsFrameEnergy");
    frameEnergy->setMinimumWidth(frameEnergy->fontMetrics().horizontalAdvance("ΔE −99999.99 kcal/mol") + 4);
    frameEnergy->hide();
    framesRow->addWidget(group({firstFrame, playFrames, lastFrame}));
    framesRow->addWidget(group({frameLabel, frame}, 6));
    framesRow->addWidget(timeline);
    framesRow->addWidget(frameEnergy);
    dock->addWidget(framesPage);
    auto *orbitalPage = new QWidget;
    auto *orbitalRow = new FlowLayout(orbitalPage, 10, 4);
    orbitalRow->setContentsMargins(0, 0, 0, 0);
    const QStringList navigationNames{"First", "Back10", "Previous", "Next", "Forward10", "Last"};
    const QStringList navigationIcons{"first", "back10", "previous", "next", "forward10", "last"};
    const QStringList navigationTips{tr("最初の軌道へ"), tr("10軌道戻る"), tr("1軌道戻る"),
                                     tr("1軌道進む"),    tr("10軌道進む"), tr("最後の軌道へ")};
    orbitalPosition = new QLabel;
    orbitalPosition->setObjectName("resultsOrbitalPosition");
    orbitalPosition->setAlignment(Qt::AlignCenter);
    orbitalPosition->setFixedWidth(orbitalPosition->fontMetrics().horizontalAdvance(
                                       tr("%1 %2番").arg(QString("Alpha"), QString("99999"))) +
                                   12);
    for (int i = 0; i < 6; ++i) {
        orbitalNavigation[i] =
            iconButton(navigationIcons[i], "resultsOrbital" + navigationNames[i], navigationTips[i]);
        connect(orbitalNavigation[i], &QPushButton::clicked, this, [this, i] {
            const int last = data.orbitals.size() - 1;
            if (last < 0)
                return;
            const int offsets[]{0, -10, -1, 1, 10, 0};
            renderOrbital(i == 0   ? 0
                          : i == 5 ? last
                                   : std::clamp(data.selectedOrbital + offsets[i], 0, last));
        });
    }
    homo = new QPushButton("HOMO");
    lumo = new QPushButton("LUMO");
    homo->setObjectName("resultsHomo");
    lumo->setObjectName("resultsLumo");
    homo->setToolTip(tr("選択中のスピンのHOMOを表示します。"));
    lumo->setToolTip(tr("選択中のスピンのLUMOを表示します。"));
    orbitalRow->addWidget(
        group({orbitalNavigation[0], orbitalNavigation[1], orbitalNavigation[2], orbitalPosition,
               orbitalNavigation[3], orbitalNavigation[4], orbitalNavigation[5]}));
    orbitalRow->addWidget(group({homo, lumo}));
    dock->addWidget(orbitalPage);
    auto *modePage = new QWidget;
    auto *modeRow = new FlowLayout(modePage, 10, 4);
    modeRow->setContentsMargins(0, 0, 0, 0);
    playMode = iconButton("play", "resultsPlayMode", tr("選択したモードを再生"));
    playMode->setProperty("primary", true);
    modeLabel = new QLabel;
    modeLabel->setObjectName("resultsModeLabel");
    auto *amplitudeLabel = new QLabel(tr("振幅"));
    amplitude = new QDoubleSpinBox;
    amplitude->setObjectName("resultsAmplitude");
    amplitude->setRange(.01, 2);
    amplitude->setSingleStep(.05);
    amplitude->setValue(.3);
    amplitude->setSuffix(" Å");
    amplitude->setToolTip(tr("表示用に規格化した最大変位です。"));
    amplitudeLabel->setBuddy(amplitude);
    arrows = new QCheckBox(tr("矢印"));
    arrows->setObjectName("resultsModeArrows");
    arrows->setToolTip(tr("選択したモードの変位を基準構造に矢印で重ねます（最大の矢印は振幅の3倍）。"));
    modeExport = new QToolButton;
    modeExport->setObjectName("resultsModeExport");
    modeExport->setText(tr("書き出し"));
    modeExport->setIcon(lineIcon("export"));
    modeExport->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    modeExport->setPopupMode(QToolButton::InstantPopup);
    auto *modeMenu = new QMenu(modeExport);
    saveModeImages = modeMenu->addAction(lineIcon("image"), tr("振動を動画・連番画像で書き出す…"));
    saveModeImages->setObjectName("resultsSaveModeImages");
    saveModeTrajectory = modeMenu->addAction(lineIcon("export"), tr("振動をXYZ（複数構造）で書き出す…"));
    saveModeTrajectory->setObjectName("resultsSaveModeXyz");
    modeExport->setMenu(modeMenu);
    closeMode = iconButton("close", "resultsCloseMode", tr("振動の表示を終えて構造列に戻る"));
    modeRow->addWidget(group({playMode, modeLabel}, 8));
    modeRow->addWidget(group({amplitudeLabel, amplitude}, 6));
    modeRow->addWidget(arrows);
    modeRow->addItem(new QSpacerItem(0, 0, QSizePolicy::Expanding, QSizePolicy::Minimum));
    modeRow->addWidget(group({modeExport, closeMode}));
    dock->addWidget(modePage);
    auto *hint = new ElidedLabel(
        tr("原子をクリック: 計測（2〜4原子） · %1 · 結果は編集中の分子から独立").arg(viewControlsHint()));
    hint->setObjectName("resultsHint");
    hint->setToolTip(hint->text());
    auto hintFont = hint->font();
    if (hintFont.pointSizeF() > 0)
        hintFont.setPointSizeF(hintFont.pointSizeF() * .9);
    else if (hintFont.pixelSize() > 0)
        hintFont.setPixelSize(std::max(1, qRound(hintFont.pixelSize() * .9)));
    hint->setFont(hintFont);
    dockLayout->addWidget(hint);
    return dockFrame;
}

QWidget *ResultsPanel::buildDetails() {
    auto *side = new QWidget;
    auto *sideLayout = new QVBoxLayout(side);
    sideLayout->setContentsMargins(0, 0, 0, 0);
    sideLayout->setSpacing(8);
    banner = new QFrame;
    banner->setObjectName("resultsBanner");
    auto *bannerRow = new QHBoxLayout(banner);
    bannerRow->setContentsMargins(12, 10, 12, 10);
    bannerRow->setSpacing(10);
    bannerIcon = new QLabel;
    bannerRow->addWidget(bannerIcon, 0, Qt::AlignTop);
    auto *bannerTexts = new QVBoxLayout;
    bannerTexts->setSpacing(3);
    bannerTitle = new QLabel;
    bannerTitle->setObjectName("resultsBannerTitle");
    auto bold = bannerTitle->font();
    bold.setBold(true);
    bannerTitle->setFont(bold);
    bannerTitle->setWordWrap(true);
    bannerText = new QLabel;
    bannerText->setObjectName("resultsBannerText");
    bannerText->setWordWrap(true);
    bannerText->setTextInteractionFlags(Qt::TextSelectableByMouse);
    bannerTexts->addWidget(bannerTitle);
    bannerTexts->addWidget(bannerText);
    bannerRow->addLayout(bannerTexts, 1);
    auto *bannerLog = new QPushButton(tr("ログの末尾を表示"));
    bannerLog->setObjectName("resultsBannerLog");
    bannerRow->addWidget(bannerLog, 0, Qt::AlignTop);
    banner->hide();
    sideLayout->addWidget(banner);
    auto *tabs = details = new QTabWidget;
    tabs->setObjectName("resultsDetails");
    tabs->setProperty("tabs", "underline");
    tabs->tabBar()->setDrawBase(false);
    tabs->setUsesScrollButtons(true);
    sideLayout->addWidget(tabs, 1);
    status = new QPlainTextEdit;
    status->setObjectName("resultsStatus");
    status->setAccessibleName(tr("結果ビューアのメッセージ"));
    status->setReadOnly(true);
    status->setTabChangesFocus(true);
    status->setFrameShape(QFrame::NoFrame);
    status->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    status->setFixedHeight(2 * status->fontMetrics().lineSpacing() +
                           2 * qCeil(status->document()->documentMargin()) + 14);
    status->hide();
    connect(status, &QPlainTextEdit::textChanged, this,
            [this] { status->setVisible(!status->toPlainText().isEmpty()); });
    sideLayout->addWidget(status);
    connect(bannerLog, &QPushButton::clicked, this, [this] {
        details->setCurrentWidget(log->parentWidget());
        log->moveCursor(QTextCursor::End);
        log->ensureCursorVisible();
    });
    return side;
}

void ResultsPanel::buildTabs() {
    auto *tabs = details;
    const auto addTab = [&](ResultTab id, QWidget *page, const QString &label) {
        tabPages.insert(id, page);
        tabs->addTab(page, label);
    };
    overviewView = new ResultOverviewView;
    addTab(ResultTab::Overview, overviewView, tr("概要"));
    connect(overviewView, &ResultOverviewView::tabRequested, details, &QTabWidget::setCurrentIndex);
    connect(overviewView, &ResultOverviewView::fileEntryRequested, this, [this](const QString &entry) {
        if (const int index = files->findData(entry); index >= 0)
            files->setCurrentIndex(index);
    });
    energiesView = new ResultEnergiesView;
    addTab(ResultTab::Energies, energiesView, tr("エネルギー"));
    orbitalsView = new ResultOrbitalsView;
    addTab(ResultTab::Orbitals, orbitalsView, tr("軌道"));
    vibrationsView = new ResultVibrationsView(uiContext);
    addTab(ResultTab::Vibrations, vibrationsView, tr("振動"));
    optimizationView = new ResultOptimizationView(uiContext);
    addTab(ResultTab::Optimization, optimizationView, tr("最適化"));
    excitationsView = new ResultExcitationsView(uiContext, [this] { return jobMolden(); });
    addTab(ResultTab::Excitations, excitationsView, tr("励起状態"));
    connect(excitationsView, &ResultExcitationsView::orbitalRequested, this,
            &ResultsPanel::openTransitionOrbital);
    pathView = new ResultPathView(uiContext);
    addTab(ResultTab::Path, pathView, tr("経路・スキャン"));
    connect(pathView, &ResultPathView::frameRequested, this, &ResultsPanel::selectFrame);
    connect(pathView, &ResultPathView::saddleSearchRequested, this,
            [this] { uiContext.safe([this] { prepareRecalculation("saddle_frequencies"); }); });
    propertiesView = new ResultPropertiesView;
    addTab(ResultTab::Properties, propertiesView, tr("物性"));
    connect(propertiesView, &ResultPropertiesView::atomPairSelected, this, [this](int a, int b) {
        measurement->setPicked({a, b});
        selectFrame(data.frames.size() - 1);
    });
    surfaceView = new ResultSurfaceView;
    addTab(ResultTab::Surface, surfaceView, tr("CUBE / 等値面"));
    addTab(ResultTab::Log, buildLogTab(), tr("元ファイル"));
    propertyGeometry = new PropertyGeometryView(uiContext, this);
    addTab(ResultTab::PropertyGeometry, propertyGeometry, tr("物性3D・断面"));
    spectroscopy = new SpectroscopyView(uiContext, this);
    addTab(ResultTab::Spectroscopy, spectroscopy, tr("スペクトル"));
    connect(spectroscopy, &SpectroscopyView::atomSelected, this, [this](int index) {
        if (index < 0 || data.frames.isEmpty() || index >= data.frames.last().molecule.atomCount())
            return;
        measurement->setPicked({index});
        selectFrame(data.frames.size() - 1);
    });
    connect(spectroscopy, &SpectroscopyView::modeSelected, this, [this](int index) { selectMode(index); });
    connect(spectroscopy, &SpectroscopyView::excitationSelected, excitationsView,
            &ResultExcitationsView::selectState);
    connect(measurement, &ResultMeasurement::atomClicked, spectroscopy, &SpectroscopyView::selectAtom);
}

QWidget *ResultsPanel::buildLogTab() {
    auto *logPage = new QWidget;
    auto *logLayout = new QVBoxLayout(logPage);
    logLayout->setContentsMargins(8, 8, 8, 8);
    logLayout->setSpacing(6);
    auto *logHead = new QHBoxLayout;
    logName = new ElidedLabel;
    logName->setObjectName("resultsLogName");
    logName->setProperty("mono", true);
    logName->setProperty("muted", true);
    logHead->addWidget(logName, 1);
    auto *copyLog = copyButton("resultsCopyLog", tr("表示中のファイルをコピー"));
    logHead->addWidget(copyLog);
    logLayout->addLayout(logHead);
    log = logView("resultsLog");
    logLayout->addWidget(log, 1);
    connect(copyLog, &QToolButton::clicked, this,
            [this] { QApplication::clipboard()->setText(log->toPlainText()); });
    return logPage;
}

void ResultsPanel::connectActions() {
    // Connect the cancellable loader once for the lifetime of the panel.
    connect(&loader, &ResultLoader::failed, this, [this](const QString &message) {
        pendingOrbital = {};
        updateActions();
        error(message);
    });
    connect(&loader, &ResultLoader::loaded, this, &ResultsPanel::onLoaderFinished);

    connect(files, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (index >= 0)
            uiContext.safe([&] { openEntry(files->itemData(index).toString()); });
    });
    connect(reload, &QPushButton::clicked, this, &ResultsPanel::reloadResult);
    connect(cancel, &QPushButton::clicked, this, &ResultsPanel::cancelLoad);
    connect(frame, &QSpinBox::valueChanged, this, [this](int value) {
        if (value > 0)
            selectFrame(value - 1);
    });
    connect(timeline, &FrameTimeline::frameSelected, this, &ResultsPanel::selectFrame);
    connect(firstFrame, &QPushButton::clicked, this, [this] { selectFrame(0); });
    connect(lastFrame, &QPushButton::clicked, this, [this] { selectFrame(data.frames.size() - 1); });
    connect(playFrames, &QPushButton::clicked, this, [this] {
        if (presentation.animation() == ResultAnimation::Frames)
            stopAnimation();
        else
            playTrajectory();
    });
    connect(playMode, &QPushButton::clicked, this, [this] {
        if (presentation.animation() == ResultAnimation::Mode)
            stopAnimation();
        else
            selectMode(presentation.mode(), {}, true);
    });
    connect(closeMode, &QPushButton::clicked, this, [this] {
        presentation.selectMode(data, -1);
        showPresentation();
    });
    connect(arrows, &QCheckBox::toggled, this, &ResultsPanel::showArrows);
    connect(amplitude, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        presentation.setAmplitude(value);
        showPresentation();
    });
    connect(saveModeImages, &QAction::triggered, this,
            [this] { uiContext.safe([this] { exportMode(true); }); });
    connect(saveModeTrajectory, &QAction::triggered, this,
            [this] { uiContext.safe([this] { exportMode(false); }); });

    connect(orbitalsView, &ResultOrbitalsView::openMoldenRequested, this, &ResultsPanel::openOrbitalShape);
    connect(orbitalsView, &ResultOrbitalsView::orbitalRequested, this, &ResultsPanel::renderOrbital);
    connect(orbitalsView, &ResultOrbitalsView::selectionChanged, this, &ResultsPanel::updateActions);
    connect(orbitalsView, &ResultOrbitalsView::optionsChanged, this, [this] {
        if (loading())
            return;
        bool ok = false;
        const double iso = orbitalsView->isovalue(&ok);
        if (ok && data.selectedOrbital == orbitalsView->currentRow() && iso == data.isovalue &&
            orbitalsView->gridDivisions() == data.orbitalDivisions &&
            orbitalsView->normalization() == data.normalizationRequest &&
            resultSourceStamp(data.source) == orbitalCacheSource)
            return;
        renderOrbital(orbitalsView->currentRow());
    });
    const auto frontier = [this](bool virtualOrbital) {
        const int row = orbitalsView->currentRow();
        const auto spin = row >= 0 && row < data.orbitals.size() ? data.orbitals[row].spin : QString("Alpha");
        const int target = frontierOrbital(data.orbitals, spin, virtualOrbital);
        if (data.format != "MOLDEN" && target >= 0)
            orbitalsView->selectRow(target); // Log orbitals have energies only.
        renderOrbital(target);
    };
    connect(homo, &QPushButton::clicked, this, [frontier] { frontier(false); });
    connect(lumo, &QPushButton::clicked, this, [frontier] { frontier(true); });

    connect(vibrationsView, &ResultVibrationsView::modeCurrentChanged, this, [this](int row) {
        presentation.selectMode(data, row);
        showPresentation();
    });
    connect(vibrationsView, &ResultVibrationsView::modeActivated, this, [this](int row) { selectMode(row); });
    connect(vibrationsView, &ResultVibrationsView::widthChanged, this,
            [this] { vibrationsView->refreshSpectrum(data, presentation.mode()); });

    connect(surfaceView, &ResultSurfaceView::applyIsoRequested, this,
            [this](double n, int channel) { startLoad(data.source, n, channel); });
    connect(surfaceView, &ResultSurfaceView::combineCubesRequested, this, &ResultsPanel::showCombineDialog);
    connect(surfaceView, &ResultSurfaceView::surfaceStyleChanged, this,
            [this](bool pos, bool neg, int alpha) { view->setSurfaceStyle(pos, neg, alpha); });
    connect(surfaceView, &ResultSurfaceView::errorOccurred, this, &ResultsPanel::error);

    connect(&animation, &QTimer::timeout, this, [this] {
        presentation.advance(data);
        showGeometry(true);
    });
    connect(applyGeometry, &QPushButton::clicked, this,
            [this] { uiContext.safe([this] { applyStructure(); }); });
    connect(compareGeometry, &QPushButton::clicked, this, [this] {
        uiContext.safe([this] {
            const auto fit = superpose(displayedGeometry(), editorContext.document());
            status->setPlainText(
                tr("編集中の分子との比較: RMSD（座標そのまま）%1 Å、重ね合わせ後 %2 Å（水素以外 "
                   "%3 Å）、最大のずれ %4 Å")
                    .arg(fit.raw, 0, 'f', 4)
                    .arg(fit.rmsd, 0, 'f', 4)
                    .arg(fit.heavyRmsd, 0, 'f', 4)
                    .arg(fit.maximum, 0, 'f', 4));
        });
    });
    connect(saveXyz, &QAction::triggered, this, [this] {
        uiContext.safe([&] {
            const auto p =
                QFileDialog::getSaveFileName(this, tr("表示中の基準構造を保存"), "result.xyz", "XYZ (*.xyz)");
            if (!p.isEmpty())
                saveGeometry(p.endsWith(".xyz", Qt::CaseInsensitive) ? p : p + ".xyz");
        });
    });
    connect(savePng, &QAction::triggered, this, [this] { uiContext.safe([this] { exportImage(); }); });
    connect(saveFrames, &QAction::triggered, this, [this] { uiContext.safe([this] { exportFrames(); }); });
}

ResultsPanel::~ResultsPanel() {
    cancelLoad();
}

void ResultsPanel::applyChromeStyle() {
    const auto pal = palette();
    setStyleSheet(chromeRules(settingsRules() + R"(
        #resultsTab { background: @window; }
        #resultBar { background: @base; border-bottom: 1px solid @line; }
        QLabel#resultsJob { color: @text; }
        QLabel#resultsEmptyHint { color: @muted; }
        QLabel[chip] { border-radius: 9px; padding: 2px 9px; }
        QLabel[chip="neutral"] { background: @segment; color: @text; }
        QLabel[chip="good"] { background: @goodTint; color: @good; font-weight: bold; }
        QLabel[chip="warn"] { background: @candidate; color: @candidateText; border: 1px solid @candidateLine;
                              font-weight: bold; }
        QLabel[chip="bad"] { background: @badTint; color: @error; font-weight: bold; }
        QToolButton#resultsOpen, QToolButton#resultsExport, #resultsDock QToolButton {
            border: 1px solid @line; border-radius: 6px; background: @base; color: @text; padding: 5px 10px; }
        QToolButton#resultsOpen:hover, QToolButton#resultsExport:hover, #resultsDock QToolButton:hover {
            background: @hover; }
        QToolButton#resultsOpen:disabled, QToolButton#resultsExport:disabled, #resultsDock QToolButton:disabled {
            color: @muted; border-color: @hover; }
        QToolButton#resultsOpen { padding-right: 24px; }
        QToolButton#resultsOpen::menu-button { border: none; border-left: 1px solid @line; width: 18px; }
        QToolButton#resultsExport, #resultsDock QToolButton { padding-right: 20px; }
        #resultsViewCard { background: @base; border: 1px solid @line; border-radius: 10px; }
        #resultsContext, #resultsMeasureCard { background: @base; border: 1px solid @line; border-radius: 8px; }
        QLabel#resultsContextTitle, QLabel#resultsMeasurement { color: @text; }
        QLabel#resultsContextDetail, QLabel#resultsHint, QLabel#resultsFrameEnergy { color: @muted; }
        #resultsDock { background: @base; border-top: 1px solid @line; border-bottom-left-radius: 10px;
                       border-bottom-right-radius: 10px; }
        #resultsDock QPushButton { padding: 4px 8px; }
        #resultsBanner[tone="warn"] { background: @candidate; border: 1px solid @candidateLine; border-radius: 8px; }
        #resultsBanner[tone="bad"] { background: @badTint; border: 1px solid @error; border-radius: 8px; }
        #resultsBanner[tone="warn"] QLabel { color: @candidateText; }
        #resultsBanner[tone="bad"] QLabel { color: @text; }
        #resultsBanner[tone="bad"] QLabel#resultsBannerTitle { color: @error; }
        QPlainTextEdit#resultsStatus { background: @base; border: 1px solid @line; border-radius: 8px;
                                       color: @text; padding: 2px 8px; }
        QScrollArea#resultsOverview, #resultsOverviewPage { background: @base; border: none; }
        QLabel[role="section"] { color: @text; }
        QLabel[role="file"] { color: @text; }
        QPushButton[role="open"] { padding: 2px 10px; }
        QLabel#resultsLogName { color: @muted; }
    )" + TileRules,
                              pal));
    viewControlsFrame->applyStyle(pal);
    jobIcon->setPixmap(lineIcon("folder", ChromeColors(pal).muted).pixmap(QSize(16, 16)));
    const ChromeColors c(pal);
    playFrames->setIcon(
        lineIcon(presentation.animation() == ResultAnimation::Frames ? "pause" : "play", c.onAccent));
    playMode->setIcon(
        lineIcon(presentation.animation() == ResultAnimation::Mode ? "pause" : "play", c.onAccent));
    showOutcome();
    optimizationView->setResult(data, palette());
}

void ResultsPanel::stopAnimation() {
    presentation.stop();
    showPresentation();
}

void ResultsPanel::error(const QString &message) {
    status->setPlainText(tr("読込・表示エラー: %1\n前の結果は保持しています。").arg(message));
    emit loadFailed(message);
}

ResultViewerState ResultsPanel::viewerState() const {
    return {loader.pendingPath(), presentation.animation(), presentation.frame(), presentation.mode(),
            presentation.amplitude()};
}

void ResultsPanel::reloadResult() {
    if (data.source.isEmpty())
        fail(tr("結果ファイルが開かれていません。"));
    startLoad(data.source, data.isovalue, data.dataset, data.selectedOrbital, data.normalizationRequest,
              data.orbitalDivisions, false, animationSource, true);
}

void ResultsPanel::selectFrame(int index) {
    if (loading())
        fail(tr("読込完了後に操作してください。"));
    presentation.selectFrame(data, index);
    showPresentation();
}

void ResultsPanel::selectMode(int index, std::optional<double> value, bool play) {
    if (loading())
        fail(tr("読込完了後に操作してください。"));
    requireResultIndex(index, data.modes.size());
    if (play && data.modes[index].displacement.isEmpty())
        fail(tr("このモードには変位データがありません。"));
    presentation.selectMode(data, index);
    if (value)
        presentation.setAmplitude(*value);
    if (play)
        presentation.playMode(data);
    details->setCurrentWidget(vibrationsView);
    showPresentation();
}

void ResultsPanel::selectOrbital(int index) {
    if (loading())
        fail(tr("読込完了後に操作してください。"));
    requireResultIndex(index, data.orbitals.size());
    details->setCurrentWidget(orbitalsView);
    if (orbitalsView->currentRow() == index)
        renderOrbital(index);
    else
        orbitalsView->selectCell(index);
}

void ResultsPanel::playTrajectory() {
    if (loading())
        fail(tr("読込完了後に操作してください。"));
    presentation.playFrames(data);
    showPresentation();
}

void ResultsPanel::cancelLoad() {
    if (!loader.cancel())
        return;
    status->setPlainText(tr("読込を中止しました。前の結果を保持しています。"));
    updateActions();
}

void ResultsPanel::openFile(const QString &path) {
    cancelLoad();
    bool ok = true;
    const auto suffix = QFileInfo(path).suffix().toLower();
    const double iso = suffix == "cube" || suffix == "cub" ? surfaceView->isovalue(&ok) : .03;
    if (!ok || !std::isfinite(iso) || iso <= 0 || iso > 1e6) {
        error(tr("CUBEの等値は0より大きい有限の数で指定してください。"));
        return;
    }
    startLoad(path, iso, 0);
}

void ResultsPanel::combineCubes(const QVector<CubeTerm> &terms, const QString &output) {
    if (terms.isEmpty())
        fail(tr("組み合わせるCUBEを指定してください。"));
    for (const auto &term : terms)
        uiContext.checkMcpPath(term.path);
    uiContext.checkMcpPath(output);
    bool ok = true;
    const double iso = surfaceView->isovalue(&ok);
    startLoad(output, ok && std::isfinite(iso) && iso > 0 && iso <= 1e6 ? iso : .03, 0, -1, "auto", 40, false,
              false, false, terms);
}

void ResultsPanel::showCombineDialog() {
    if (data.format != "CUBE" || data.source.isEmpty())
        return;
    if (const auto chosen = askCubeCombination(this, uiContext, data.source, data.dataset))
        uiContext.safe([&] { combineCubes(chosen->terms, chosen->output); });
}

void ResultsPanel::openDirectory(const QString &path) {
    cancelLoad();
    try {
        const auto first = preferredResultFile(path, nwchemResultFiles(path), JobFile::output);
        folder = QFileInfo(first).absolutePath();
        fillFiles(QFileInfo(first).fileName());
        openEntry(files->currentData().toString());
    } catch (const std::exception &e) {
        error(QString::fromUtf8(e.what()));
    }
}

void ResultsPanel::fillFiles(const QString &selected) {
    const QSignalBlocker guard(files);
    files->clear();
    animationFrames.clear();
    cachedJobMolden.clear();
    const auto kind = [](const QString &name) {
        const auto suffix = QFileInfo(name).suffix().toLower();
        return suffix == "out" || suffix == "log"    ? 0
               : suffix == "xyz"                     ? 1
               : suffix == "cube" || suffix == "cub" ? 2
                                                     : 3;
    };
    QVector<QStringList> groups(4);
    QVector<ResultFileGroup> modeGroups;
    const auto fileList = nwchemResultFiles(folder);
    for (const auto &group : resultFileGroups(fileList)) {
        if (group.mode >= 0)
            modeGroups << group;
        else
            groups[kind(group.files.first())] << group.files.first();
    }
    for (const auto &group : groups) {
        if (group.isEmpty())
            continue;
        if (files->count())
            files->insertSeparator(files->count());
        for (const auto &name : group) {
            files->addItem(name, name);
            if (cachedJobMolden.isEmpty() &&
                QStringList{"molden", "mld", "molde"}.contains(QFileInfo(name).suffix().toLower()))
                cachedJobMolden = name;
        }
    }
    if (!modeGroups.isEmpty() && files->count())
        files->insertSeparator(files->count());
    for (const auto &group : modeGroups) {
        const auto key = QString("animation:%1:%2").arg(group.animationName).arg(group.mode);
        animationFrames[key] = group.files;
        files->addItem(tr("振動アニメーション %1: モード %2（%3枚）")
                           .arg(QFileInfo(group.animationName).fileName(), QString::number(group.mode),
                                QString::number(group.files.size())),
                       key);
    }
    QString entry = selected;
    for (auto it = animationFrames.cbegin(); it != animationFrames.cend(); ++it)
        if (it.value().contains(selected))
            entry = it.key();
    int index = files->findData(entry);
    if (index < 0 && !selected.isEmpty() && !selected.startsWith("animation:")) {
        files->addItem(selected, selected);
        index = files->count() - 1;
    }
    for (int i = 0; index < 0 && i < files->count(); ++i)
        if (!files->itemData(i).toString().isEmpty())
            index = i;
    files->setCurrentIndex(index);
}

void ResultsPanel::openEntry(const QString &entry) {
    if (!entry.startsWith("animation:")) {
        openFile(QDir(folder).filePath(entry));
        return;
    }
    const auto list = animationFrames.value(entry);
    if (list.isEmpty())
        fail(tr("振動アニメーションのファイルが見つかりません。"));
    startLoad(QDir(folder).filePath(list.first()), .03, 0, -1, "auto", 40, false, true);
}

QString ResultsPanel::jobMolden() const {
    return data.format == "NWChem" ? cachedJobMolden : QString();
}

void ResultsPanel::openOrbitalShape(int logOrbital) {
    const auto molden = jobMolden();
    const int index = molden.isEmpty() ? -1 : files->findData(molden);
    if (index < 0)
        return;
    if (logOrbital < 0 || logOrbital >= data.orbitals.size())
        logOrbital = frontierOrbital(data.orbitals, "Alpha");
    pendingOrbital = {};
    if (logOrbital >= 0 && data.orbitals[logOrbital].number > 0)
        pendingOrbital = {QFileInfo(QDir(folder).filePath(molden)).absoluteFilePath(),
                          data.orbitals[logOrbital].spin, data.orbitals[logOrbital].number};
    files->setCurrentIndex(index);
}

void ResultsPanel::renderOrbital(int orbital) {
    if (data.format != "MOLDEN" || orbital < 0 || orbital >= data.orbitals.size())
        return;
    cancelLoad();
    bool ok = false;
    const double iso = orbitalsView->isovalue(&ok);
    if (!ok || !std::isfinite(iso) || iso <= 0 || iso > 1e6) {
        error(tr("軌道の等値は0より大きい有限の数で指定してください。"));
        return;
    }
    startLoad(data.source, iso, 0, orbital, orbitalsView->normalization(), orbitalsView->gridDivisions(),
              true);
}

void ResultsPanel::startLoad(const QString &path, double iso, int channel, int orbital,
                             const QString &normalization, int divisions, bool reuseOrbital, bool animation,
                             bool reread, const QVector<CubeTerm> &combine) {
    cancelLoad();
    stopAnimation();
    if (path.isEmpty())
        return;
    try {
        uiContext.checkMcpPath(path);
    } catch (const std::exception &e) {
        error(QString::fromUtf8(e.what()));
        return;
    }
    const auto stamp = resultSourceStamp(path);
    const bool sameSource = !stamp.isEmpty() && stamp == orbitalCacheSource;
    if (!reuseOrbital || !sameSource) {
        orbitalCache.clear();
        orbitalCacheSource.clear();
    }
    if (reuseOrbital && !stamp.isEmpty()) {
        if (const auto *cached = orbitalCache.object(orbitalKey(orbital, iso, normalization, divisions))) {
            data.surface = cached->triangles;
            data.grid = cached->grid;
            data.minimum = cached->minimum;
            data.maximum = cached->maximum;
            data.orbitalNormalization = cached->normalization;
            data.warnings = cached->warnings;
            data.orbitalError.clear();
            data.selectedOrbital = orbital;
            data.isovalue = iso;
            data.normalizationRequest = normalization;
            data.orbitalDivisions = divisions;
            display(true);
            emit loaded();
            return;
        }
    }
    activeLoad = {reuseOrbital, sameSource, animation};
    orbitalLoad = reuseOrbital && sameSource ? orbital : -1;
    try {
        loader.start({path, iso, channel, orbital, normalization, divisions, animation, reread, combine});
        if (orbitalLoad >= 0)
            status->clear();
        else
            status->setPlainText(tr("読込中: %1\n完了まで前の結果を表示します。").arg(loader.pendingPath()));
    } catch (const std::exception &e) {
        pendingOrbital = {};
        error(QString::fromUtf8(e.what()));
    }
    updateActions();
}

void ResultsPanel::onLoaderFinished(ResultData next, const QString &stamp) {
    QString failure;
    int follow = -1;
    const auto wanted = std::exchange(pendingOrbital, {});
    const auto load = activeLoad;
    try {
        const bool newSource = data.source != next.source;
        data = std::move(next);
        animationSource = load.animation;
        orbitalCacheSource = stamp;
        cacheOrbital();
        display(load.reuseOrbital && load.sameSource && !newSource);
        if (newSource && resultNmrDisplay(data))
            details->setCurrentWidget(spectroscopy);
        else if (newSource && data.format == "MOLDEN" && !data.orbitals.isEmpty())
            details->setCurrentIndex(tabIndex(ResultTab::Orbitals));
        else if (newSource && data.format == "NWChem" && !data.energies.isEmpty())
            details->setCurrentIndex(tabIndex(ResultTab::Energies));
        if (newSource) {
            layout()->activate();
            view->fit();
        }
        if (data.format == "MOLDEN" && !wanted.path.isEmpty() &&
            QFileInfo(data.source).absoluteFilePath() == wanted.path)
            for (int i = 0; i < data.orbitals.size(); ++i)
                if (data.orbitals[i].spin == wanted.spin && data.orbitals[i].number == wanted.number) {
                    follow = i != data.selectedOrbital ? i : -1;
                    break;
                }
    } catch (const std::exception &e) {
        failure = QString::fromUtf8(e.what());
    }
    updateActions();
    if (failure.isEmpty())
        emit loaded();
    else
        error(failure);
    if (follow >= 0)
        orbitalsView->selectCell(follow);
}

void ResultsPanel::cacheOrbital() {
    if (data.format != "MOLDEN" || data.selectedOrbital < 0 || orbitalCacheSource.isEmpty())
        return;
    qsizetype cost = sizeof(OrbitalSurface) + data.surface.capacity() * sizeof(SurfaceTriangle) + 1024;
    for (const auto &warning : data.warnings)
        cost += warning.size() * sizeof(QChar);
    if (cost > orbitalCache.maxCost())
        return;
    orbitalCache.insert(
        orbitalKey(data.selectedOrbital, data.isovalue, data.normalizationRequest, data.orbitalDivisions),
        new OrbitalSurface{data.surface, data.grid, data.minimum, data.maximum, data.orbitalNormalization,
                           data.warnings},
        int(cost));
}

void ResultsPanel::updateActions() {
    const bool ready = !loading() && !data.source.isEmpty();
    for (auto *control : std::as_const(viewControls))
        control->setEnabled(!data.frames.isEmpty());
    cancel->setEnabled(loading());
    reload->setEnabled(ready);
    const bool shown = !data.source.isEmpty() || loading();
    for (QWidget *w : {static_cast<QWidget *>(reload), static_cast<QWidget *>(compareGeometry),
                       static_cast<QWidget *>(applyGeometry), static_cast<QWidget *>(recalculate),
                       static_cast<QWidget *>(exportButton), findChild<QWidget *>("resultsBarDivider"),
                       static_cast<QWidget *>(viewControlsFrame), static_cast<QWidget *>(dockFrame)})
        w->setVisible(shown);
    cancel->setVisible(loading());
    saveXyz->setEnabled(ready && !data.frames.isEmpty());
    saveBundle->setEnabled(ready && data.format == "NWChem");
    applyGeometry->setEnabled(ready && !data.frames.isEmpty());
    recalculate->setEnabled(applyGeometry->isEnabled() &&
                            QFileInfo::exists(QFileInfo(data.source).absolutePath() + '/' + JobFile::record));
    compareGeometry->setEnabled(applyGeometry->isEnabled());
    pathView->setSaddleEnabled(recalculate->isEnabled());
    savePng->setEnabled(ready && !data.frames.isEmpty());
    saveFrames->setEnabled(ready && data.frames.size() > 1);
    exportButton->setEnabled(saveXyz->isEnabled() || savePng->isEnabled() || saveBundle->isEnabled());
    frame->setEnabled(ready && !data.frames.isEmpty());
    timeline->setEnabled(ready && data.frames.size() > 1);
    playFrames->setEnabled(ready && data.frames.size() > 1);
    firstFrame->setEnabled(playFrames->isEnabled());
    lastFrame->setEnabled(playFrames->isEnabled());
    const int mode = presentation.mode();
    playMode->setEnabled(ready && mode >= 0 && mode < data.modes.size() &&
                         !data.modes[mode].displacement.isEmpty());
    saveModeImages->setEnabled(playMode->isEnabled());
    saveModeTrajectory->setEnabled(playMode->isEnabled());
    modeExport->setEnabled(playMode->isEnabled());
    energiesView->setReferenceEnabled(ready && !data.energies.isEmpty());
    surfaceView->setCubeControlsEnabled(ready && data.format == "CUBE");
    const int selected = orbitalsView->currentRow();
    const bool orbitalReady = ready && data.format == "MOLDEN" && data.orbitalBasis;
    const auto spin =
        selected >= 0 && selected < data.orbitals.size() ? data.orbitals[selected].spin : QString("Alpha");
    homo->setEnabled(orbitalReady && frontierOrbital(data.orbitals, spin) >= 0);
    lumo->setEnabled(orbitalReady && frontierOrbital(data.orbitals, spin, true) >= 0);
    for (int i = 0; i < 6; ++i)
        orbitalNavigation[i]->setEnabled(
            orbitalReady && data.selectedOrbital >= 0 &&
            (i < 3 ? data.selectedOrbital > 0 : data.selectedOrbital < data.orbitals.size() - 1));
    const bool validOrbital = data.selectedOrbital >= 0 && data.selectedOrbital < data.orbitals.size();
    orbitalPosition->setText(validOrbital ? tr("%1 %2番").arg(data.orbitals[data.selectedOrbital].spin,
                                                              orbitalNumberText(data, data.selectedOrbital))
                                          : QString());
    orbitalsView->updateState(data, ready, loading(), orbitalLoad);
}

void ResultsPanel::display(bool orbitalOnly) {
    if (orbitalOnly && !data.frames.isEmpty())
        presentation.selectFrame(data,
                                 data.selectedOrbital >= 0 ? data.orbitalFrame : data.frames.size() - 1);
    else
        presentation.reset(data);
    summary = resultMessage(data);
    status->clear();
    if (!orbitalOnly && !data.source.isEmpty()) {
        QString selectedFile;
        for (int i = 0; selectedFile.isEmpty() && i < files->count(); ++i) {
            const auto entry = files->itemData(i).toString();
            if (!entry.isEmpty() && !entry.startsWith("animation:") &&
                QFileInfo(QDir(folder).filePath(entry)).absoluteFilePath() ==
                    QFileInfo(data.source).absoluteFilePath())
                selectedFile = entry;
        }
        if (selectedFile.isEmpty()) {
            folder = QFileInfo(data.source).absolutePath();
            selectedFile = QFileInfo(data.source).fileName();
        }
        fillFiles(selectedFile);
    }
    const bool open = !data.source.isEmpty();
    emptyHint->setVisible(!open);
    for (QWidget *w :
         {static_cast<QWidget *>(jobIcon), static_cast<QWidget *>(jobLabel), static_cast<QWidget *>(files)})
        w->setVisible(open);
    jobLabel->setText(QFileInfo(folder).fileName());
    jobLabel->setToolTip(QDir::toNativeSeparators(data.source));
    setChip(formatChip, open ? formatName(data.format) : QString(), "neutral");
    const auto outcome = resultOutcome(data);
    setChip(outcomeChip, outcome == "normal" ? tr("正常終了") : QString(), "good", data.status);
    if (!orbitalOnly) {
        barFit->refit();
        log->setPlainText(data.log);
        logName->setText(QFileInfo(data.source).fileName() +
                         (data.log.startsWith("…") ? tr(" · 末尾 128 KiB") : QString()));
        measurement->clear();
        energiesView->setResult(data);
    }
    orbitalsView->setResult(data, jobMolden(), orbitalOnly);
    if (!orbitalOnly) {
        vibrationsView->setResult(data, palette(), presentation.mode());
        pathView->setResult(data);
        propertiesView->setResult(data);
        spectroscopy->setResult(data);
        propertyGeometry->setResult(data);
        optimizationView->setResult(data, palette());
        excitationsView->setResult(data);
        frameEnergies = QVector<double>(data.frames.size(), std::numeric_limits<double>::quiet_NaN());
        const auto setEnergy = [&](int index, double hartree) {
            if (index >= 0 && index < frameEnergies.size() && std::isfinite(hartree))
                frameEnergies[index] = hartree;
        };
        for (const auto &pt : data.scan)
            setEnergy(pt.frame.value_or(-1), pt.energy);
        if (data.irc) {
            for (const auto &pt : data.irc->points)
                setEnergy(pt.frame, pt.energy);
            if (data.irc->tsEnergy)
                setEnergy(data.irc->tsFrame, *data.irc->tsEnergy);
        }
        if (data.neb)
            for (const auto &pt : data.neb->points)
                setEnergy(pt.frame.value_or(-1), pt.energy);
        double lowest = INFINITY;
        for (double e : std::as_const(frameEnergies))
            if (std::isfinite(e))
                lowest = std::min(lowest, e);
        for (double &e : frameEnergies)
            e = (e - lowest) * HartreeToKcal;
        timeline->setFrames(data.frames.size(), frameEnergies);
        frameEnergy->setVisible(std::isfinite(lowest));
    }
    {
        const QSignalBlocker guard(frame);
        frame->setRange(data.frames.isEmpty() ? 0 : 1, data.frames.size());
        frame->setValue(presentation.frame() + 1);
        frame->setSuffix(QString(" / %1").arg(data.frames.size()));
    }
    surfaceView->setResult(data);
    updateTabs();
    if (!orbitalOnly || data.source.isEmpty())
        showOverview();
    else
        overviewView->updateSurfaceTile(data);
    showOutcome();
    showPresentation();
}

int ResultsPanel::tabIndex(ResultTab tab) const {
    auto *w = tabPages.value(tab, nullptr);
    return w ? details->indexOf(w) : -1;
}

void ResultsPanel::updateTabs() {
    const bool loaded = !data.source.isEmpty();
    const bool properties = !data.population.mulliken.isEmpty() || !data.population.esp.isEmpty() ||
                            !data.population.resp.isEmpty() || !data.shielding.isEmpty() ||
                            data.polarizability.has_value() || data.bsse.has_value() ||
                            (data.solvation && !data.solvation->isEmpty()) ||
                            data.population.hasBondIndices || !data.population.bondIndices.isEmpty() ||
                            !data.population.valency.isEmpty() || !data.spinspin.isEmpty();
    const auto &kinds = vibrationsView->kinds();
    const int vibrations =
        resultModeCounts(kinds).vibrations + std::max(0, int(data.modes.size() - kinds.size()));
    struct TabSpec {
        ResultTab id;
        bool visible;
        int count;
        QString name;
    };
    const TabSpec specs[]{
        {ResultTab::Overview, true, 0, tr("概要")},
        {ResultTab::Energies, loaded && !data.energies.isEmpty(), int(data.energies.size()),
         tr("エネルギー")},
        {ResultTab::Orbitals, loaded && (!data.orbitals.isEmpty() || data.format == "MOLDEN"),
         int(data.orbitals.size()), tr("軌道")},
        {ResultTab::Vibrations, loaded && !data.modes.isEmpty(), loaded ? vibrations : 0, tr("振動")},
        {ResultTab::Optimization, loaded && !data.steps.isEmpty(), int(data.steps.size()), tr("最適化")},
        {ResultTab::Excitations, loaded && !data.excitations.isEmpty(), int(data.excitations.size()),
         tr("励起状態")},
        {ResultTab::Path, loaded && (!data.scan.isEmpty() || data.irc.has_value() || data.neb.has_value()),
         int(pathView->shown().points.size()), tr("経路・スキャン")},
        {ResultTab::Properties, loaded && properties, 0, tr("物性")},
        {ResultTab::Surface, loaded && (data.format == "CUBE" || data.format == "MOLDEN"), 0,
         tr("CUBE / 等値面")},
        {ResultTab::Log, loaded && !data.log.isEmpty(), 0, tr("元ファイル")},
    };
    for (const auto &spec : specs) {
        const int idx = tabIndex(spec.id);
        if (idx < 0)
            continue;
        details->setTabVisible(idx, spec.visible);
        details->setTabText(idx,
                            spec.count > 0 ? QString("%1 %2").arg(spec.name).arg(spec.count) : spec.name);
    }
    details->setTabVisible(tabIndex(ResultTab::Spectroscopy),
                           loaded &&
                               (!data.shielding.isEmpty() || !data.raman.isEmpty() || !data.ecd.isEmpty() ||
                                !data.ord.isEmpty() || data.epr.gshiftPpt.has_value()));
    details->setTabVisible(
        tabIndex(ResultTab::PropertyGeometry),
        loaded && (data.format == "CUBE" || data.dipole.has_value() || data.polarizability.has_value()));
}

void ResultsPanel::showOverview() {
    ResultOverviewContext ctx;
    ctx.modeKinds = vibrationsView->kinds();
    ctx.pathPointCount = int(pathView->shown().points.size());
    for (int i = 0; i < files->count(); ++i)
        if (const auto key = files->itemData(i).toString(); !key.isEmpty())
            ctx.files.append({files->itemText(i), key, i == files->currentIndex()});
    ctx.tabOf = [this](const QString &key) -> ResultOverviewTabLink {
        static const QHash<QString, ResultTab> map{
            {"energies", ResultTab::Energies},       {"orbitals", ResultTab::Orbitals},
            {"vibrations", ResultTab::Vibrations},   {"optimization", ResultTab::Optimization},
            {"excitations", ResultTab::Excitations}, {"path", ResultTab::Path},
            {"properties", ResultTab::Properties},   {"surface", ResultTab::Surface}};
        const auto it = map.constFind(key);
        if (it == map.constEnd())
            return {};
        const int idx = tabIndex(*it);
        if (idx < 0)
            return {};
        return {idx, details->isTabVisible(idx), details->tabText(idx)};
    };
    overviewView->setResult(data, ctx);
}

void ResultsPanel::showOutcome() {
    const auto outcome = resultOutcome(data);
    banner->setVisible(outcome == "incomplete" || outcome == "error");
    if (banner->isHidden())
        return;
    const bool failed = outcome == "error";
    if (banner->property("tone").toString() != (failed ? "bad" : "warn")) {
        banner->setProperty("tone", failed ? "bad" : "warn");
        repolishAll(banner);
    }
    const ChromeColors c(palette());
    bannerIcon->setPixmap(lineIcon("warning", failed ? c.bad : c.candidateText).pixmap(QSize(20, 20)));
    bannerTitle->setText(failed ? tr("NWChemのエラーを検出しました")
                                : tr("NWChemの正常終了の記録がありません"));
    bannerText->setText(
        failed ? tr("%1。詳細は「概要」のメッセージとログで確認してください。").arg(data.status)
               : tr("実行中・中断・途中までのログの可能性があります。%1実行中なら「再読込」で"
                    "更新します。")
                     .arg(resultOptimizationConverged(data).value_or(false) ? tr("最適化は収束しています。")
                                                                            : QString()));
}

void ResultsPanel::showContext() {
    const int i = presentation.frame(), mode = presentation.mode();
    const auto &modeKinds = vibrationsView->kinds();
    int page = 0;
    QString title, detail;
    if (presentation.showingMode() && mode >= 0 && mode < data.modes.size()) {
        page = 2;
        const auto &m = data.modes[mode];
        title = tr("モード %1 · %2 cm⁻¹").arg(mode + 1).arg(fixed(m.frequency, 1));
        detail = presentation.animation() == ResultAnimation::Mode
                     ? tr("再生中 · 振幅 %1 Å").arg(fixed(presentation.amplitude(), 2))
                     : tr("基準構造");
        if (modeKinds.value(mode) == ResultModeKind::Rigid)
            detail += tr(" · 並進・回転");
        else if (imaginaryMode(modeKinds.value(mode)))
            detail += tr(" · 虚振動");
        modeLabel->setText(title);
    } else if (data.format == "MOLDEN" && data.orbitalBasis && !data.orbitals.isEmpty() &&
               (data.frames.size() <= 1 || i == data.orbitalFrame)) {
        page = 1;
        if (data.selectedOrbital >= 0 && data.selectedOrbital < data.orbitals.size() &&
            i == data.orbitalFrame) {
            const auto &o = data.orbitals[data.selectedOrbital];
            title = tr("%1 · %2 %3番")
                        .arg(frontierName(data.orbitals, data.selectedOrbital), o.spin,
                             orbitalNumberText(data, data.selectedOrbital));
            detail = tr("%1 eV · 等値 ±%2").arg(fixed(o.energy * HartreeToEv, 3), real(data.isovalue));
        } else {
            title = tr("分子軌道");
            detail = data.orbitalError.isEmpty() ? tr("軌道を選ぶと等値面を表示します")
                                                 : data.orbitalError.section('\n', 0, 0).left(80);
        }
    } else if (data.format == "CUBE" && !data.frames.isEmpty()) {
        title = data.datasets.isEmpty() ? QString("CUBE")
                                        : tr("CUBE · データ %1").arg(data.datasets.value(data.dataset));
        detail = tr("等値 ±%1 · 格子 %2 × %3 × %4")
                     .arg(real(data.isovalue))
                     .arg(data.grid[0])
                     .arg(data.grid[1])
                     .arg(data.grid[2]);
    } else if (i >= 0 && i < data.frames.size()) {
        title = data.frames.size() > 1 ? tr("構造 %1 / %2%3")
                                             .arg(i + 1)
                                             .arg(data.frames.size())
                                             .arg(i == data.frames.size() - 1 ? tr("（最後）") : QString())
                                       : tr("構造");
        detail = data.frames[i].label;
    }
    contextChip->setVisible(!title.isEmpty());
    if (contextTitle->text() != title)
        contextTitle->setText(title);
    if (contextDetail->text() != detail)
        contextDetail->setText(detail);
    contextDetail->setVisible(!detail.isEmpty());
    if (dock->currentIndex() != page)
        dock->setCurrentIndex(page);
}

QString ResultsPanel::message() const {
    const auto shown = status->toPlainText();
    return shown.isEmpty() ? summary : shown;
}

QString ResultsPanel::briefSummary() const {
    return resultBriefSummary(data);
}

void ResultsPanel::openTransitionOrbital(const QString &spin, int number) {
    if (loading())
        return;
    const auto molden = jobMolden();
    if (const int index = molden.isEmpty() ? -1 : files->findData(molden); index >= 0) {
        pendingOrbital = {QFileInfo(QDir(folder).filePath(molden)).absoluteFilePath(), spin, number};
        files->setCurrentIndex(index);
        return;
    }
    for (int i = 0; i < data.orbitals.size(); ++i)
        if (data.orbitals[i].spin == spin && data.orbitals[i].number == number) {
            details->setCurrentIndex(tabIndex(ResultTab::Orbitals));
            orbitalsView->selectRow(i);
            return;
        }
}

void ResultsPanel::showArrows() {
    const int n = presentation.mode();
    if (!arrows->isChecked() || !presentation.showingMode() || n < 0 || n >= data.modes.size() ||
        data.modes[n].displacement.size() != data.vibrationGeometry.atomCount() ||
        presentation.animation() != ResultAnimation::None || presentation.displaced()) {
        view->setArrows({});
        return;
    }
    double longest = 0;
    for (const auto &v : data.modes[n].displacement)
        longest = std::max(longest, v.norm());
    QVector<std::pair<Vec, Vec>> list;
    for (int i = 0; i < data.vibrationGeometry.atomCount() && longest > 0; ++i)
        list.append({data.vibrationGeometry.atomAt(i).position,
                     data.modes[n].displacement.value(i) / longest * 3 * presentation.amplitude()});
    view->setArrows(list);
}

void ResultsPanel::exportMode(bool images) {
    const int n = presentation.mode();
    if (loading() || n < 0 || n >= data.modes.size() || data.modes[n].displacement.isEmpty())
        fail(tr("振動モードを選択してください。"));
    stopAnimation();
    const auto saved = presentation;
    const auto restore = qScopeGuard([&] {
        presentation = saved;
        showPresentation();
    });
    if (images)
        presentation.selectMode(data, n);
    QString target;
    const bool written = exportResultMode(
        this, uiContext, view, data, n, presentation.amplitude(), images, folder,
        [&](double phase) {
            presentation.setPhase(phase);
            showPresentation();
        },
        &target);
    if (written && images)
        uiContext.showMessage(tr("振動の%n枚の画像を書き出しました: %1", nullptr, 24).arg(target), 8000);
}

void ResultsPanel::exportImage() {
    if (loading() || data.frames.isEmpty())
        fail(tr("表示する構造がありません。"));
    const auto path = exportResultImage(this, uiContext, view, folder);
    if (!path.isEmpty())
        uiContext.showMessage(tr("画像を保存しました: %1").arg(path), 8000);
}

void ResultsPanel::exportFrames() {
    if (loading() || data.frames.size() < 2)
        fail(tr("構造列がありません。"));
    QVector<int> list;
    for (const auto &point : pathView->shown().points)
        if (point.frame >= 0 && point.frame < data.frames.size())
            list << point.frame;
    if (list.size() < 2) {
        list.clear();
        for (int i = 0; i < data.frames.size(); ++i)
            list << i;
    }
    stopAnimation();
    const auto saved = presentation;
    const auto restore = qScopeGuard([&] {
        presentation = saved;
        showPresentation();
    });
    QString target;
    if (exportResultFrames(this, uiContext, view, folder, list, [&](int idx) { selectFrame(idx); }, &target))
        uiContext.showMessage(tr("%n構造を書き出しました: %1", nullptr, int(list.size())).arg(target), 8000);
}

void ResultsPanel::showPresentation() {
    const auto playing = presentation.animation();
    if (playing == ResultAnimation::None)
        animation.stop();
    else {
        const int interval = playing == ResultAnimation::Frames ? 180 : 40;
        if (!animation.isActive() || animation.interval() != interval)
            animation.start(interval);
    }
    const auto onAccent = ChromeColors(palette()).onAccent;
    const auto button = [&](QPushButton *b, ResultAnimation kind, const QString &idle) {
        const bool active = playing == kind;
        const auto tip = active ? tr("再生を停止") : idle;
        b->setIcon(lineIcon(active ? "pause" : "play", onAccent));
        b->setToolTip(tip);
        b->setAccessibleName(tip);
    };
    button(playFrames, ResultAnimation::Frames, tr("構造列を再生"));
    button(playMode, ResultAnimation::Mode, tr("選択したモードを再生"));
    {
        const QSignalBlocker amplitudeGuard(amplitude);
        amplitude->setValue(presentation.amplitude());
    }
    vibrationsView->setSelectedMode(presentation.mode(), true);
    showGeometry();
    updateActions();
}

void ResultsPanel::showGeometry(bool animationTick) {
    if (animationTick && presentation.showingMode()) {
        measurement->setDocument(presentation.visibleGeometry(data));
        return;
    }
    const int i = presentation.frame();
    if (!presentation.showingMode() && i >= 0 && i < data.frames.size())
        ensureFrameBonds(data.frames[i]);
    {
        const QSignalBlocker guard(frame);
        frame->setValue(i + 1);
    }
    measurement->setDocument(presentation.visibleGeometry(data));
    view->setSurface(!presentation.showingMode() && (data.format != "MOLDEN" || i == data.orbitalFrame)
                         ? data.surface
                         : QVector<SurfaceTriangle>{});
    timeline->setCurrent(i);
    vibrationsView->setSelectedMode(presentation.mode(), false);
    frameEnergy->setText(std::isfinite(frameEnergies.value(i, NAN))
                             ? QString("ΔE %1 kcal/mol").arg(fixed(frameEnergies[i], 2))
                             : QString("ΔE —"));
    showArrows();
    showContext();
}

const Document &ResultsPanel::displayedGeometry() const {
    if (loading())
        fail(tr("読込完了後に操作してください。"));
    return presentation.referenceGeometry(data);
}

void ResultsPanel::saveGeometry(const QString &path) const {
    uiContext.checkMcpPath(path);
    writeFile(path, displayedGeometry().xyz().toUtf8());
}

void ResultsPanel::applyStructure() {
    const auto result = displayedGeometry();
    std::pair<double, double> moved;
    editorContext.edit(
        tr("計算結果の構造を適用"), [&](Document &d) { moved = applyResultGeometry(d, result); }, true);
    if (!editorContext.hasCandidate())
        fail(tr("編集中の分子と結果の座標は同じです。"));
    workspace.showSetting(SettingTarget::Molecule);
    uiContext.showMessage(tr("結果の構造を候補にしました（RMSD %1 Å、最大変位 %2 Å）。「変更を確定」"
                             "で適用します。")
                              .arg(moved.first, 0, 'f', 4)
                              .arg(moved.second, 0, 'f', 4),
                          15000);
}

void ResultsPanel::prepareRecalculation(const QString &task) {
    emit recalculationRequested(QFileInfo(data.source).absolutePath(), displayedGeometry(), task);
}
} // namespace mf
