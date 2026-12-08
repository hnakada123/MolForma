// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/calculation_panel.h"
#include "foundation/i18n.h"
#include "model/geometry.h"
#include "nwchem/nwchem.h"
#include "nwchem/nwchem_advanced.h"
#include "nwchem/nwchem_config.h"
#include "ui/calculation_basis_dialog.h"
#include "ui/calculation_details_view.h"
#include "ui/calculation_neb_controller.h"
#include "ui/calculation_presets.h"
#include "ui/calculation_summary.h"
#include "ui/chrome_layouts.h"
#include "ui/diagnostics_list.h"
#include "ui/editor_context.h"
#include "ui/line_icons.h"
#include "ui/settings_widgets.h"
#include "ui/theme.h"
#include <QtWidgets>
#include <algorithm>
#include <cmath>

namespace mf {
namespace {
QLabel *caption(const QString &text) {
    auto *label = captionLabel(text);
    label->setWordWrap(true);
    return label;
}
// The label of a form row, after a dot while its setting differs from the default. The dot keeps
// its room when hidden, so labels do not move.
QString marked(const QString &text, bool changed, const QColor &accent) {
    return QString("<span style=\"color:%1\">●</span>&nbsp;%2")
        .arg(changed ? accent.name() : QString("transparent"), text.toHtmlEscaped());
}
// The internal coordinate of the ordered selection in the editor, with its current value.
std::pair<AtomIds, double> selectedCoordinate(EditorContext &editorContext, const AtomIds &selection) {
    if (selection.size() < 2 || selection.size() > 4)
        fail(tr("「1 分子」で2〜4原子を順に選択してください（距離・角度・二面角）。"));
    return {selection, measure(editorContext.document(), selection)};
}
} // namespace

CalculationPanel::CalculationPanel(EditorContext &editorServices, UiServices &uiServices,
                                   WorkspaceActions &workspaceActions, QWidget *parent)
    : QWidget(parent), editorContext(editorServices), uiContext(uiServices), workspace(workspaceActions) {
    setObjectName("calculationTab");
    setAttribute(Qt::WA_StyledBackground);
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    // Presets, search and the filter of changed settings.
    auto *toolbar = new QFrame;
    toolbar->setObjectName("calculationToolbar");
    toolbar->setProperty("toolbar", true);
    auto *tools = new FlowLayout(toolbar, 8, 6);
    tools->setContentsMargins(12, 8, 12, 8);
    outer->addWidget(toolbar);
    auto *presetButton = new QPushButton(tr("プリセット"));
    presetButton->setObjectName("calculationPresets");
    presetButton->setIcon(lineIcon("preset"));
    presetButton->setToolTip(
        tr("組込み・登録したプリセットを適用します。項目のツールチップに変わる条件を表示します。"));
    tools->addWidget(presetButton);
    auto *storeButton = new QPushButton(tr("現在の条件を登録…"));
    storeButton->setObjectName("calculationStorePreset");
    tools->addWidget(storeButton);
    presetMenuController = new CalculationPresetMenu(
        presetButton, storeButton, editorContext, uiContext, this, fieldOrder, labels,
        [this](const QString &key, const QJsonValue &val) { return valueText(key, val); }, busy);
    tools->addWidget(expandingGap());
    search = new QLineEdit;
    search->setObjectName("calculationSearch");
    search->setProperty("search", true);
    search->setPlaceholderText(tr("設定を検索（項目名・NWChemキーワード）"));
    search->setClearButtonEnabled(true);
    search->addAction(lineIcon("search"), QLineEdit::LeadingPosition);
    search->setFixedWidth(280);
    tools->addWidget(search);
    // All rows or the changed ones, and the reset of everything.
    changeFilter = new QComboBox;
    changeFilter->setObjectName("calculationChangeFilter");
    changeFilter->addItem(tr("すべての項目"), "all");
    changeFilter->addItem(tr("既定から変更した項目のみ"), "changed");
    changeFilters = new ChoiceButtons(changeFilter, ChoiceButtons::Segments, {tr("すべて"), tr("変更済み")});
    changeFilters->setObjectName("calculationChangeFilters");
    tools->addWidget(changeFilters);
    connect(changeFilter, &QComboBox::currentIndexChanged, this, [this] {
        filterRows();
        followScroll();
    });
    resetAll = new QPushButton(tr("すべて既定へ"));
    resetAll->setObjectName("calculationResetAll");
    resetAll->setIcon(lineIcon("reset"));
    resetAll->setToolTip(
        tr("この画面の条件と詳細設定を既定に戻します（計算名・タイトル・座標の単位・追加入力と、"
           "電荷・多重度は保持）。「元に戻す」で戻せます。"));
    tools->addWidget(resetAll);
    connect(resetAll, &QPushButton::clicked, this, [this] {
        QStringList keys;
        for (const auto &key : changedKeys(nwchemSettings(editorContext.document())))
            if (!QStringList{"start", "title", "geometry_units"}.contains(key))
                keys << key;
        reset(keys, tr("計算条件をすべて既定に戻す"), {"*"});
    });

    // A pending candidate or a running worker: the form waits.
    banner = new QFrame;
    banner->setObjectName("calculationBanner");
    banner->setProperty("banner", true);
    auto *bannerRow = new QHBoxLayout(banner);
    bannerRow->setContentsMargins(12, 6, 12, 6);
    message = new QLabel;
    message->setObjectName("calculationMessage");
    message->setWordWrap(true);
    bannerRow->addWidget(message, 1);
    banner->hide();
    outer->addWidget(banner);
    // A calculation that goes on from another job, and the way back to an ordinary one.
    restartBanner = new QFrame;
    restartBanner->setObjectName("calculationRestartBanner");
    restartBanner->setProperty("banner", true);
    auto *restartRow = new QHBoxLayout(restartBanner);
    restartRow->setContentsMargins(12, 6, 12, 6);
    restartMessage = new QLabel;
    restartMessage->setObjectName("calculationRestartMessage");
    restartMessage->setWordWrap(true);
    restartMessage->setTextFormat(Qt::PlainText);
    restartRow->addWidget(restartMessage, 1);
    auto *release = new QPushButton(tr("再開を解除"));
    release->setObjectName("calculationRestartRelease");
    release->setToolTip(tr("再開元のデータベースを使わず、表示中の構造から新しい計算として実行します。"));
    restartRow->addWidget(release);
    connect(release, &QPushButton::clicked, this, [this] { change("restart", QJsonObject()); });
    restartBanner->hide();
    outer->addWidget(restartBanner);
    labels["restart"] = tr("再開元");

    auto *body = new QHBoxLayout;
    body->setSpacing(0);
    outer->addLayout(body, 1);
    navColumn = new QFrame;
    navColumn->setObjectName("calculationNav");
    navColumn->setFixedWidth(english() ? 264 : 224); // English names and notes are wider.
    auto *navLayout = new QVBoxLayout(navColumn);
    navLayout->setContentsMargins(6, 10, 6, 10);
    navLayout->setSpacing(8);
    nav = new NavList;
    nav->setObjectName("calculationSections");
    navLayout->addWidget(nav, 1);
    auto *legend =
        caption(tr("「変更 n」は既定から変えた項目の数、薄い字はこの計算で使わないセクションです。"));
    legend->setContentsMargins(10, 0, 6, 0);
    navLayout->addWidget(legend);
    body->addWidget(navColumn);
    scroll = new QScrollArea;
    scroll->setObjectName("calculationScroll");
    scroll->setProperty("canvas", true);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setMinimumWidth(380);
    formWidget = new QWidget;
    formWidget->setObjectName("calculationForm");
    formWidget->setProperty("canvas", true);
    auto *forms = new QVBoxLayout(formWidget);
    forms->setContentsMargins(16, 16, 16, 16);
    forms->setSpacing(12);
    scroll->setWidget(formWidget);
    body->addWidget(scroll, 1);
    connect(scroll->verticalScrollBar(), &QScrollBar::valueChanged, this, &CalculationPanel::followScroll);
    connect(nav, &QListWidget::itemClicked, this,
            [this](QListWidgetItem *item) { showSection(item->data(Qt::UserRole).toString()); });
    connect(nav, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
        if (item)
            showSection(item->data(Qt::UserRole).toString());
    });

    detailsView = new CalculationDetailsView(editorContext, this, busy, this);
    connect(detailsView, &CalculationDetailsView::detailChangeRequested, this,
            &CalculationPanel::changeDetail);
    connect(detailsView, &CalculationDetailsView::filterRefreshRequested, this,
            &CalculationPanel::filterRows);
    connect(detailsView, &CalculationDetailsView::showInputLineRequested, this,
            [this](int line) { workspace.showInputLine(line); });

    nav->addHeading(tr("主な条件"));
    auto *basic = group("basic", tr("基本設定"));
    buttons(basic, tr("計算目的"), "task", true,
            {tr("一点エネルギー"), tr("勾配"), tr("構造最適化"), tr("振動数"), tr("最適化 → 振動数"),
             tr("遷移状態探索"), tr("遷移状態 → 振動数"), "IRC", tr("座標スキャン"), "NEB"});
    buttons(basic, tr("電子状態の手法"), "method", false, {"HF", "DFT", "MP2", "CCSD", "CCSD(T)"});
    choice(basic, tr("DFT汎関数"), "functional");
    auto *customXc = new QLineEdit;
    customXc->setObjectName("nwchem_xc_custom");
    customXc->setPlaceholderText(tr("例: xpbe96 0.75 cpbe96 1.0 hfexch 0.25"));
    customXc->setToolTip(tr("DFTブロックの xc 行です。汎関数で「任意のxc指定」を選んだときに使います。"));
    fields["xc_custom"] = customXc;
    addRow(basic, "xc_custom", tr("任意のxc"), customXc);
    connect(customXc, &QLineEdit::editingFinished, this,
            [this, customXc] { change("xc_custom", customXc->text().simplified()); });
    choice(basic, tr("DFT分散補正"), "dispersion");
    choice(basic, tr("基底関数"), "basis");
    choice(basic, tr("d・f関数の形式"), "basis_functions");
    elementBases = new QTableWidget(0, 2);
    elementBases->setObjectName("nwchem_basis_overrides");
    elementBases->setHorizontalHeaderLabels({tr("元素"), tr("基底")});
    elementBases->verticalHeader()->hide();
    elementBases->horizontalHeader()->setStretchLastSection(true);
    elementBases->setSelectionMode(QAbstractItemView::NoSelection);
    elementBases->setToolTip(
        tr("元素ごとに別の基底を指定します（例: 金属だけdef2-TZVP）。「共通」は上の基底関数です。"));
    addRow(basic, "basis_overrides", tr("元素別の基底"), elementBases);
    pastedBasis = new QLabel;
    pastedBasis->setObjectName("calculationPastedBasis");
    pastedBasis->setWordWrap(true);
    auto *paste = new QPushButton(tr("貼り付け…"));
    paste->setObjectName("calculationPasteBasis");
    paste->setToolTip(
        tr("ライブラリにない基底・ECPを、NWChemの形式（Basis Set ExchangeでNWChemを選んだもの）で"
           "貼り付けます。貼り付けた元素はその基底を使います。"));
    connect(paste, &QPushButton::clicked, this, [this] { uiContext.safe([this] { pasteBasis(); }); });
    auto *pastedRow = new QWidget;
    auto *pastedLayout = new QHBoxLayout(pastedRow);
    pastedLayout->setContentsMargins(0, 0, 0, 0);
    pastedLayout->addWidget(pastedBasis, 1);
    pastedLayout->addWidget(paste);
    addRow(basic, "basis_custom", tr("貼り付けた基底・ECP"), pastedRow);
    // The ECP shares the row (and the dialog) of the basis.
    labels["ecp_custom"] = tr("貼り付けたECP");
    rows["ecp_custom"] = pastedRow;
    sectionOf["ecp_custom"] = "basic";
    sections.last().keys << "ecp_custom";
    help(basic, tr("基底の対応元素を検査します。def2系のRb以降にはdef2-ECP、LANL2DZのNa以降には"
                   "LANL2DZ ECPを自動指定します。"));

    auto *electronic = group("electronic", tr("電荷・スピン"));
    integer(electronic, tr("全電荷"), "charge");
    integer(electronic, tr("スピン多重度 2S+1"), "multiplicity");
    choice(electronic, tr("参照波動関数"), "reference");
    reference = new QLabel;
    reference->setObjectName("calculationReference");
    reference->setProperty("muted", true);
    electronic->addRow(QString(), reference);
    rowKeys[reference] = "reference";
    formalCharge = new QPushButton;
    formalCharge->setObjectName("calculationFormalCharge");
    electronic->addRow(QString(), formalCharge);
    rowKeys[formalCharge] = "charge";
    connect(formalCharge, &QPushButton::clicked, this,
            [this] { change("charge", editorContext.document().expectedCharge()); });
    fragments = new QTableWidget(0, 3);
    fragments->setObjectName("nwchem_fragment_guess");
    fragments->setHorizontalHeaderLabels({tr("フラグメントの原子"), tr("電荷"), tr("多重度")});
    fragments->verticalHeader()->hide();
    fragments->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    fragments->setSelectionBehavior(QAbstractItemView::SelectRows);
    fragments->setMaximumHeight(130);
    fragments->setToolTip(
        tr("フラグメントごとに分子軌道を先に計算し、全体の初期軌道にします（多核錯体など）。"
           "電荷・多重度はセルで編集します。"));
    addRow(electronic, "fragment_guess", tr("フラグメント初期軌道"), fragments);
    auto *fragmentButtons = new QWidget;
    auto *fragmentRow = new QHBoxLayout(fragmentButtons);
    fragmentRow->setContentsMargins(0, 0, 0, 0);
    for (const auto &[text, name, rest] :
         {std::tuple{tr("選択中の原子を追加"), "calculationAddFragment", false},
          std::tuple{tr("残りの原子を追加"), "calculationAddFragmentRest", true}}) {
        auto *b = new QPushButton(text);
        b->setObjectName(name);
        fragmentRow->addWidget(b);
        connect(b, &QPushButton::clicked, this, [this, rest] { addFragment(rest); });
    }
    auto *removeFragment = new QPushButton(tr("削除"));
    removeFragment->setObjectName("calculationRemoveFragment");
    fragmentRow->addWidget(removeFragment);
    fragmentRow->addStretch();
    electronic->addRow(QString(), fragmentButtons);
    rowKeys[fragmentButtons] = "fragment_guess";
    help(electronic,
         tr("フラグメント初期軌道: 全原子をフラグメントに分け、それぞれの電荷・多重度で分子軌道を計算して"
            "から全体を計算します。不対電子の合計が全体と同じ組（閉殻どうし、高スピン）に使えます。"));
    connect(removeFragment, &QPushButton::clicked, this, [this] {
        const int row = fragments->currentRow();
        auto list = nwchemSettings(editorContext.document())["fragment_guess"].toArray();
        if (row < 0 || row >= list.size())
            return;
        list.removeAt(row);
        change("fragment_guess", list);
    });
    connect(fragments, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (busy || item->column() == 0)
            return;
        auto list = nwchemSettings(editorContext.document())["fragment_guess"].toArray();
        if (item->row() >= list.size())
            return;
        bool ok;
        const int value = QLocale().toInt(item->text().trimmed(), &ok);
        if (!ok || (item->column() == 2 && value < 1)) {
            refresh();
            return;
        }
        auto fragment = list[item->row()].toObject();
        fragment[item->column() == 1 ? "charge" : "multiplicity"] = value;
        list[item->row()] = fragment;
        change("fragment_guess", list);
    });

    auto *convergence = group("convergence", tr("SCF・電子相関"));
    integer(convergence, tr("SCF最大反復"), "scf_maxiter");
    choice(convergence, tr("SCF収束"), "scf_convergence");
    buttons(convergence, tr("DFT積分グリッド"), "grid", false);
    choice(convergence, tr("相対論ハミルトニアン"), "relativistic");
    flag(convergence, tr("RI-J（Coulomb項のフィッティング、DFT）"), "ri_j");
    flag(convergence, tr("相関計算で内殻を凍結（freeze atomic）"), "freeze_core");
    integer(convergence, tr("CC最大反復"), "cc_maxiter");
    auto *opt = group(NwchemSection::Optimization, tr("最適化・振動数"));
    integer(opt, tr("最適化最大反復"), "opt_maxiter");
    choice(opt, tr("最適化収束"), "opt_convergence");
    flag(opt, tr("数値Hessianを使用"), "numerical_frequencies");
    help(opt, tr("MP2・ROHF・ECP・溶媒・相対論・RI-Jの振動数は数値Hessianを自動選択します。"
                 "固定原子・ゴースト・外部点電荷を含む振動数解析は未対応です。"));

    nav->addHeading(tr("計算目的に応じて"));
    auto *path = group(NwchemSection::Path, tr("IRC・スキャン・NEB"));
    integer(path, tr("IRCの点数（各方向）"), "irc_points");
    real(path, tr("IRCの刻み幅 / amu½·Bohr"), "irc_stride");
    choice(path, tr("IRCの方向"), "irc_direction");
    scanCoordinate = new QLabel;
    scanCoordinate->setObjectName("calculationScanCoordinate");
    auto *scanAtoms = new QPushButton(tr("選択中の原子を設定"));
    scanAtoms->setObjectName("calculationScanAtoms");
    scanAtoms->setToolTip(tr("「1 分子」で2〜4原子を順に選ぶと、距離・角度・二面角をスキャンします。"
                             "後に選んだ原子の側を動かします。"));
    auto *scanRow = new QWidget;
    auto *scanLayout = new QHBoxLayout(scanRow);
    scanLayout->setContentsMargins(0, 0, 0, 0);
    scanLayout->addWidget(scanCoordinate, 1);
    scanLayout->addWidget(scanAtoms);
    addRow(path, "scan_atoms", tr("スキャン座標"), scanRow);
    connect(scanAtoms, &QPushButton::clicked, this, [this] { setScanCoordinate(false); });
    real(path, tr("開始値（Å・°）"), "scan_start");
    real(path, tr("終了値（Å・°）"), "scan_end");
    integer(path, tr("点の数"), "scan_steps");
    scanCoordinate2 = new QLabel;
    scanCoordinate2->setObjectName("calculationScanCoordinate2");
    auto *scanAtoms2 = new QPushButton(tr("選択中の原子を設定"));
    scanAtoms2->setObjectName("calculationScanAtoms2");
    scanAtoms2->setToolTip(
        tr("2つ目の座標を設定すると、2つの座標の組合せの格子（2次元スキャン）を計算します。"));
    auto *clearScan2 = new QPushButton(tr("解除"));
    clearScan2->setObjectName("calculationScanClear2");
    auto *scanRow2 = new QWidget;
    auto *scanLayout2 = new QHBoxLayout(scanRow2);
    scanLayout2->setContentsMargins(0, 0, 0, 0);
    scanLayout2->addWidget(scanCoordinate2, 1);
    scanLayout2->addWidget(scanAtoms2);
    scanLayout2->addWidget(clearScan2);
    addRow(path, "scan2_atoms", tr("スキャン座標2（2次元）"), scanRow2);
    connect(scanAtoms2, &QPushButton::clicked, this, [this] { setScanCoordinate(true); });
    connect(clearScan2, &QPushButton::clicked, this, [this] { change("scan2_atoms", QJsonArray()); });
    real(path, tr("座標2の開始値（Å・°）"), "scan2_start");
    real(path, tr("座標2の終了値（Å・°）"), "scan2_end");
    integer(path, tr("座標2の点の数"), "scan2_steps");
    flag(path, tr("各点で他の座標を最適化（緩和スキャン）"), "scan_relaxed");
    integer(path, tr("NEBの像の数（両端を含む）"), "neb_beads");
    real(path, tr("NEBのばね定数（kbeads）/ a.u."), "neb_spring");
    integer(path, tr("NEBの最大ステップ数"), "neb_maxiter");
    real(path, tr("NEBの刻み幅（stepsize）"), "neb_stepsize");
    nebController = new CalculationNebController(editorContext, uiContext, busy);
    connect(nebController, &CalculationNebController::loaded, this, &CalculationPanel::nebEndLoaded);
    connect(nebController, &CalculationNebController::loadFailed, this, &CalculationPanel::nebEndLoadFailed);
    connect(nebController, &CalculationNebController::resultStructureRequested, this,
            &CalculationPanel::resultStructureRequested);
    addRow(path, "neb_end", tr("NEBの終点"), nebController);
    help(path, tr("IRCは遷移状態の構造から反応経路を追跡します（既定は両方向）。NWChemは経路の長さが"
                  "1 amu½·Bohrを超えるまで極小に着いたと判定しないため、短い側は点の数の上限で"
                  "「mepgs: could not optimize」となって止まり、残りの方向は計算されません。そのときは"
                  "「IRCの方向」で残りの方向だけを計算します。結果は「結果ビューア」の「経路・スキャン」"
                  "に表示します。"));
    help(path, tr("NEBは「1 分子」の構造を始点、ここで設定した構造を終点とし、その間を直線で結んだ像から"
                  "経路を最適化します。始点と終点は同じ原子を同じ順番で持つ構造にします（終点は始点に"
                  "重ね合わせて記録します）。経路の最高点から遷移状態探索へ進めます。"));

    auto *constrained = group(NwchemSection::Constraints, tr("内部座標の拘束・追加"));
    constraints = new QTableWidget(0, 3);
    constraints->setObjectName("nwchem_constraints");
    constraints->setHorizontalHeaderLabels({tr("座標"), tr("値（Å・°）"), tr("固定")});
    constraints->verticalHeader()->hide();
    constraints->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    constraints->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    constraints->setSelectionBehavior(QAbstractItemView::SelectRows);
    constraints->setMaximumHeight(130);
    constrained->addRow(constraints);
    rowKeys[constraints] = "constraints";
    rows["constraints"] = constraints;
    labels["constraints"] = tr("内部座標の拘束・追加");
    sectionOf["constraints"] = sections.last().key;
    sections.last().keys << "constraints";
    auto *constraintButtons = new QWidget;
    auto *constraintRow = new QHBoxLayout(constraintButtons);
    constraintRow->setContentsMargins(0, 0, 0, 0);
    auto *addConstraintButton = new QPushButton(tr("選択中の2〜4原子を追加"));
    addConstraintButton->setObjectName("calculationAddConstraint");
    auto *removeConstraint = new QPushButton(tr("削除"));
    removeConstraint->setObjectName("calculationRemoveConstraint");
    constraintRow->addWidget(addConstraintButton);
    constraintRow->addWidget(removeConstraint);
    constraintRow->addStretch();
    constrained->addRow(constraintButtons);
    rowKeys[constraintButtons] = "constraints";
    help(constrained,
         tr("距離・角度・二面角を指定値に固定して最適化します（NWChemのzcoord）。「固定」を外すと"
            "値を固定せず、NWChemが自動で作る内部座標に加えます（自由なねじれを明示するなど）。"
            "固定原子・ゴーストとは併用できません。"));
    connect(addConstraintButton, &QPushButton::clicked, this, &CalculationPanel::addConstraint);
    connect(removeConstraint, &QPushButton::clicked, this, [this] {
        const int row = constraints->currentRow();
        auto list = nwchemSettings(editorContext.document())["constraints"].toArray();
        if (row < 0 || row >= list.size())
            return;
        list.removeAt(row);
        change("constraints", list);
    });
    connect(constraints, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (busy || item->column() == 0)
            return;
        auto list = nwchemSettings(editorContext.document())["constraints"].toArray();
        if (item->row() >= list.size())
            return;
        if (item->column() == 2) {
            auto c = list[item->row()].toObject();
            if (item->checkState() == Qt::Checked)
                c.remove("free");
            else
                c["free"] = true;
            list[item->row()] = c;
            change("constraints", list);
            return;
        }
        bool ok;
        const double value = QLocale().toDouble(item->text(), &ok);
        auto c = list[item->row()].toObject();
        if (!ok || !std::isfinite(value)) {
            refresh();
            return;
        }
        c["value"] = value;
        list[item->row()] = c;
        change("constraints", list);
    });

    auto *followup = group(NwchemSection::Followup, tr("後続の一点計算"));
    flag(followup, tr("最適化後に別の手法・基底で一点エネルギーを計算"), "followup");
    choice(followup, tr("手法"), "followup_method");
    choice(followup, tr("DFT汎関数"), "followup_functional");
    choice(followup, tr("DFT分散補正"), "followup_dispersion");
    choice(followup, tr("基底関数（全元素）"), "followup_basis");

    auto *counterpoise = group(NwchemSection::Bsse, tr("BSSE補正"));
    flag(counterpoise, tr("単量体ごとのcounterpoise補正（BSSE）"), "bsse");
    monomers = new QLabel;
    monomers->setObjectName("calculationMonomers");
    monomers->setProperty("muted", true);
    monomers->setWordWrap(true);
    counterpoise->addRow(QString(), monomers);
    rowKeys[monomers] = "bsse";

    nav->addHeading(tr("追加の計算"));
    auto *properties = group("properties", tr("物性"));
    flag(properties, tr("Mulliken電荷"), "prop_mulliken");
    flag(properties, tr("ESP・RESP電荷"), "prop_esp");
    flag(properties, tr("NMR遮蔽定数（GIAO）"), "prop_nmr");
    flag(properties, tr("NMRのJ結合（スピン–スピン結合定数、DFT）"), "prop_spinspin");
    choice(properties, tr("J結合を求める原子の組"), "spinspin_pairs");
    flag(properties, tr("静的分極率"), "prop_polarizability");
    flag(properties, tr("通常ラマン（閉殻DFTの振動数計算）"), "prop_raman");
    flag(properties, tr("ESRのg・Aテンソル（二重項DFT・ZORA）"), "prop_epr");
    real(properties, tr("ラマン励起波長 / nm"), "raman_wavelength_nm");
    flag(properties, tr("静電ポテンシャルのCUBE"), "prop_esp_grid");
    flag(properties, tr("電場の大きさのCUBE"), "prop_efield_grid");
    real(properties, tr("物性格子の余白 / Å"), "property_grid_padding");
    integer(properties, tr("物性格子の各軸の点数"), "property_grid_points");
    flag(properties, tr("ORD（GIAO・閉殻HF/DFT）"), "prop_ord");
    real(properties, tr("ORD開始波長 / nm"), "ord_start_nm");
    real(properties, tr("ORD終了波長 / nm"), "ord_end_nm");
    integer(properties, tr("ORD波長点数"), "ord_points");
    help(properties, tr("最後の計算（後続の一点計算があればその条件）の後に計算します。"
                        "結果は「結果ビューア」の「物性」に表示します。"));

    auto *excited = group(NwchemSection::Excited, tr("励起状態（TDDFT）"));
    flag(excited, tr("TDDFTで励起エネルギー・振動子強度を計算"), "tddft");
    integer(excited, tr("励起状態の数（nroots）"), "tddft_roots");
    flag(excited, tr("三重項も計算（閉殻）"), "tddft_triplets");
    flag(excited, tr("Tamm–Dancoff近似（TDA / cis）"), "tddft_tda");
    flag(excited, tr("ECDの旋光強度（cdspectrum）"), "tddft_cdspectrum");
    integer(excited, tr("最適化する励起状態（構造最適化）"), "tddft_root");
    help(excited,
         tr("DFTの一点エネルギーと構造最適化で使えます。構造最適化では、指定した番号の励起状態の構造を"
            "最適化します（励起状態の最適化）。結果は「結果ビューア」の「励起状態」に表示します。"));

    nav->addHeading(tr("環境・出力"));
    auto *environment = group("environment", tr("周囲の環境"));
    buttons(environment, tr("溶媒モデル"), "solvent", false, {tr("気相"), "COSMO", "SMD"});
    choice(environment, tr("溶媒"), "solvent_name");
    auto *dielectric = new QDoubleSpinBox;
    dielectric->setObjectName("nwchem_dielectric");
    const auto dielectricSpec = nwchemSettingSpec("dielectric");
    dielectric->setRange(dielectricSpec.minimum, dielectricSpec.maximum);
    dielectric->setDecimals(dielectricSpec.decimals);
    dielectric->setKeyboardTracking(false);
    fields["dielectric"] = dielectric;
    addRow(environment, "dielectric", tr("比誘電率（例: 水 78.4）"), dielectric);
    labels["dielectric"] = tr("比誘電率");
    connect(dielectric, &QDoubleSpinBox::valueChanged, this, [this](double n) { change("dielectric", n); });
    flag(environment, tr("「1 分子」の外部点電荷を含める"), "include_point_charges");

    // Only detailed options: the movecs, the scratch and permanent folders, MOLDEN and CUBE.
    auto *orbitalFiles = group("orbitals", tr("軌道・出力ファイル"));
    help(orbitalFiles,
         tr("分子軌道の形を「結果ビューア」の「軌道」で表示するには、下の「MOLDENファイルを出力」を"
            "オンにします。電子密度・軌道の格子データはCUBEファイルで出力します。"));

    auto *output = group("output", tr("入力ファイル"));
    for (const auto &key : {"start", "title"}) {
        auto *line = new QLineEdit;
        line->setObjectName(QString("nwchem_") + key);
        fields[key] = line;
        addRow(output, key, QString(key) == "start" ? tr("計算名（英数字）") : tr("タイトル"), line);
        connect(line, &QLineEdit::editingFinished, this, [this, line, key] { change(key, line->text()); });
    }
    // The memory is set in "3 実行設定" with the processes it is multiplied by.
    memoryState = new QLabel;
    memoryState->setObjectName("calculationMemoryState");
    auto *memoryLink = linkButton(tr("3 実行設定で変更"), "calculationMemoryLink");
    connect(memoryLink, &QPushButton::clicked, this,
            [this] { workspace.showSetting(SettingTarget::Execution, "memory_mb"); });
    auto *memoryRow = readOnlyRow(memoryState, memoryLink);
    output->addRow(tr("メモリ"), memoryRow);
    rows["memory_mb"] = memoryRow;
    rowKeys[memoryRow] = "memory_mb";
    sectionOf["memory_mb"] = "output";
    choice(output, tr("座標の出力単位"), "geometry_units");

    auto *extra = group("extra", tr("追加入力（上級者向け）"));
    help(extra, tr("MolFormaが扱わないNWChemの指示を、検査せずにそのまま入力へ加えます。"
                   "task shell・pythonブロックは使用できません。"));
    for (auto **edit : {&extraInput, &extraTasks}) {
        *edit = new QPlainTextEdit;
        (*edit)->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        (*edit)->setMaximumHeight(90);
        (*edit)->setLineWrapMode(QPlainTextEdit::NoWrap);
        // Unchecked input can start programs through NWChem: protected like the executable.
        (*edit)->setProperty("mcpExecutionSetting", true);
    }
    extraInput->setObjectName("nwchem_extra_input");
    extraTasks->setObjectName("nwchem_extra_tasks");
    extraInput->setPlaceholderText(tr("例: set cphf:maxiter 50"));
    extraTasks->setPlaceholderText(tr("例: task dft property"));
    addRow(extra, "extra_input", tr("タスクの前"), extraInput);
    addRow(extra, "extra_tasks", tr("入力の末尾"), extraTasks);
    labels["extra_input"] = tr("追加入力（タスクの前）");
    labels["extra_tasks"] = tr("追加入力（入力の末尾）");
    auto *applyExtra = new QPushButton(tr("追加入力を適用"));
    applyExtra->setObjectName("calculationApplyExtra");
    applyExtra->setProperty("mcpExecutionSetting", true);
    extra->addRow(QString(), applyExtra);
    rowKeys[applyExtra] = "extra_input";
    connect(applyExtra, &QPushButton::clicked, this, [this] {
        const auto before = extraInput->toPlainText(), after = extraTasks->toPlainText();
        if (busy || !editorContext.editable())
            return;
        uiContext.safe([&] {
            editorContext.edit(tr("NWChemの追加入力を変更"), [&](Document &d) {
                auto s = d.data()["nwchem"].toObject();
                s["extra_input"] = before;
                s["extra_tasks"] = after;
                d.setDataEntry("nwchem", s);
            });
        });
    });
    forms->addStretch();
    // The detailed options under the fields of their sections; open where they are all there is.
    addDetails("convergence", {"scf", "dft", "correlation"}, false);
    addDetails(nwchemSectionKey(NwchemSection::Optimization), {"driver", "frequency"}, false);
    addDetails("environment", {"cosmo"}, false);
    addDetails("orbitals", {"files", "visualization"}, true);

    // The calculation in brief, its checks, the detail chosen last and what differs from the defaults;
    // scrolled when the window is too short for all of them.
    auto *railScroll = new QScrollArea;
    railScroll->setObjectName("calculationRailScroll");
    railScroll->setWidgetResizable(true);
    railScroll->setFrameShape(QFrame::NoFrame);
    railScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    railScroll->setFixedWidth(340);
    auto *rail = new QWidget;
    rail->setObjectName("calculationRail");
    auto *railLayout = new QVBoxLayout(rail);
    railLayout->setContentsMargins(0, 16, 16, 16);
    railLayout->setSpacing(12);
    railScroll->setWidget(rail);
    body->addWidget(railScroll);
    summaryCard = new CalculationSummary("calculation", tr("この計算"), [this](const QString &link) {
        if (link == "memory")
            workspace.showSetting(SettingTarget::Execution, "memory_mb");
    });
    railLayout->addWidget(summaryCard);

    validationCard = new StatusCard;
    validationCard->setObjectName("calculationCheck");
    validationCard->headline()->setObjectName("calculationStatus");
    auto *checkLayout = validationCard->body();
    passed = new QLabel(tr("分子・計算条件・詳細設定の検証を通過しました。"));
    passed->setObjectName("calculationChecksPassed");
    passed->setProperty("muted", true);
    passed->setWordWrap(true);
    checkLayout->addWidget(passed);
    validation = new DiagnosticsList;
    validation->setObjectName("calculationValidation");
    validation->setFrameShape(QFrame::NoFrame);
    validation->setFitContents(220);
    checkLayout->addWidget(validation);
    connect(validation, &DiagnosticsList::diagnosticClicked, this,
            [this](const QString &setting, SettingTarget target) { workspace.showSetting(target, setting); });
    connect(validation, &DiagnosticsList::fixRequested, this, &CalculationPanel::applyFix);
    railLayout->addWidget(validationCard);

    railLayout->addWidget(detailsView->inspectorCard());

    auto *changeCard = new SettingsCard(tr("既定から変更した条件"));
    changeCard->setObjectName("calculationChangeCard");
    changeCount = new QLabel;
    changeCount->setObjectName("calculationChangeCount");
    changeCount->setProperty("muted", true);
    changeCard->header()->addWidget(changeCount);
    changes = new QTreeWidget;
    changes->setObjectName("calculationChanges");
    changes->setColumnCount(3);
    changes->setHeaderHidden(true);
    changes->setRootIsDecorated(false);
    changes->setFrameShape(QFrame::NoFrame);
    changes->setSelectionMode(QAbstractItemView::NoSelection);
    changes->setFocusPolicy(Qt::NoFocus);
    changes->setTextElideMode(Qt::ElideRight);
    changes->header()->setStretchLastSection(false);
    changes->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    changes->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    changes->header()->setSectionResizeMode(2, QHeaderView::Fixed);
    changes->setColumnWidth(2, 30);
    changeCard->body()->addWidget(changes, 1);
    connect(changes, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem *item) {
        const auto key = item->data(0, Qt::UserRole).toString();
        workspace.showSetting(nwchemSettingTarget(key), key);
    });
    noChanges = new QLabel(tr("なし（HF / STO-3G・一点エネルギー）"));
    noChanges->setObjectName("calculationNoChanges");
    noChanges->setProperty("muted", true);
    changeCard->body()->addWidget(noChanges);
    railLayout->addWidget(changeCard); // As tall as its rows; the link stays at the bottom.
    railLayout->addStretch(1);
    auto *showPreview = linkButton(tr("4 入力プレビューで確認"), "calculationShowPreview");
    showPreview->setToolTip(tr("生成するNWChem入力の全文を「4 入力プレビュー」で表示します。"));
    auto *previewRow = new QHBoxLayout;
    previewRow->addStretch();
    previewRow->addWidget(showPreview);
    railLayout->addLayout(previewRow);
    connect(showPreview, &QPushButton::clicked, this, [this] { workspace.showInputLine(); });

    // Labels for search in form order, plus any fields with their own rows, then advanced options.
    QStringList completions;
    QSet<QString> seenKeys;
    for (const auto &key : std::as_const(fieldOrder))
        if (labels.contains(key)) {
            completions << labels.value(key);
            seenKeys.insert(key);
        }
    for (auto it = labels.cbegin(); it != labels.cend(); ++it)
        if (!seenKeys.contains(it.key()))
            completions << it.value();
    for (const auto &o : nwchemAdvancedOptions())
        completions << o.label + tr("（詳細）");
    auto *completer = new QCompleter(completions, search);
    completer->setCaseSensitivity(Qt::CaseInsensitive);
    completer->setFilterMode(Qt::MatchContains);
    search->setCompleter(completer);
    connect(completer, qOverload<const QString &>(&QCompleter::activated), this,
            &CalculationPanel::searchSettings);
    connect(search, &QLineEdit::returnPressed, this, [this] { searchSettings(search->text()); });
    nav->setCurrentKey("basic");
}

void CalculationPanel::stopEditing() {
    busy = true;
    nebController->cancelLoad();
}
void CalculationPanel::setNebEndFromFile(const QString &path) {
    nebController->setFromFile(path);
}
void CalculationPanel::setNebEndFromResult() {
    nebController->setFromResult();
}
void CalculationPanel::setNebEndFromResultStructure(const Document &structure) {
    nebController->setFromResultStructure(structure);
}
void CalculationPanel::setNebEndFromCurrent() {
    nebController->setFromCurrent();
}
void CalculationPanel::swapNebEnds() {
    nebController->swapEnds();
}
bool CalculationPanel::loadingNebEnd() const {
    return nebController->loading();
}
void CalculationPanel::cancelNebEndLoad() {
    nebController->cancelLoad();
}

QString CalculationPanel::valueText(const QString &key, const QJsonValue &value) const {
    if (key == "restart") {
        const auto restart = value.toObject();
        const auto mode = restart["mode"].toString();
        return restart.isEmpty() ? tr("なし")
                                 : tr("%1（%2）")
                                       .arg(QFileInfo(restart["job"].toString()).fileName(),
                                            mode == "continue"  ? tr("続きから")
                                            : mode == "hessian" ? tr("Hessianで遷移状態探索")
                                                                : tr("Hessianを再利用"));
    }
    for (const auto &c : nwchemChoices(key))
        if (c.value == value.toString())
            return c.label;
    if (value.isBool())
        return value.toBool() ? tr("オン") : tr("オフ");
    if (value.isDouble())
        return QLocale().toString(value.toDouble());
    if (value.isArray())
        return tr("%n件", nullptr, value.toArray().size());
    if (value.isObject()) {
        QStringList parts;
        const auto object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it)
            parts << it.key() + ": " + it.value().toString();
        return parts.join(tr("、"));
    }
    const auto text = value.toString();
    return text.contains('\n') || text.size() > 40 ? tr("あり（%n文字）", nullptr, text.size()) : text;
}

void CalculationPanel::showField(const QString &key) {
    if (key.startsWith("advanced:")) {
        showDetail(key.mid(9));
        return;
    }
    if (key == "advanced") { // The details as a whole: those changed.
        changeFilter->setCurrentIndex(changeFilter->findData("changed"));
        return;
    }
    QWidget *target = key == "extra_input"   ? static_cast<QWidget *>(extraInput)
                      : key == "extra_tasks" ? static_cast<QWidget *>(extraTasks)
                                             : rows.value(key);
    if (!target)
        return;
    if (changedOnly() && !target->isVisibleTo(formWidget))
        changeFilter->setCurrentIndex(0);
    // Layouts of shown cards settle before the scroll position is taken.
    formWidget->layout()->activate();
    {
        QScopedValueRollback guard(scrolling, true);
        scroll->ensureWidgetVisible(target, 20, 60);
    }
    nav->setCurrentKey(sectionOf.value(key));
    QWidget *focus = target;
    if (auto *btns = dynamic_cast<ChoiceButtons *>(target))
        for (int i = 0; btns->button(i); ++i)
            if (btns->button(i)->isChecked() || !i)
                focus = btns->button(i);
    focus->setFocus(Qt::OtherFocusReason);
}

QString CalculationPanel::sectionTitle(const QString &key) const {
    for (const auto &section : sections)
        if (section.key == sectionOf.value(key))
            return section.title;
    return {};
}

void CalculationPanel::applyFix(const QString &code, const QString &setting) {
    const auto report = validateNwchem(editorContext.document());
    for (const auto &diagnostic : report.diagnostics)
        if (diagnostic.code == code && diagnostic.setting == setting && diagnostic.fix) {
            change(diagnostic.fix->setting, diagnostic.fix->value);
            return;
        }
}

void CalculationPanel::searchSettings(const QString &text) {
    const bool detailed = text.endsWith(tr("（詳細）"));
    const auto query = QString(text).remove(tr("（詳細）")).trimmed();
    if (query.isEmpty())
        return;
    if (!detailed) {
        auto ordered = fieldOrder;
        for (auto it = labels.cbegin(); it != labels.cend(); ++it)
            if (!ordered.contains(it.key()))
                ordered << it.key();
        for (const auto &key : std::as_const(ordered))
            if (labels.value(key).contains(query, Qt::CaseInsensitive)) {
                workspace.showSetting(nwchemSettingTarget(key), key);
                return;
            }
    }
    // A detailed option by its name, then by its NWChem keyword or key.
    for (const auto &o : nwchemAdvancedOptions())
        if (o.label.contains(query, Qt::CaseInsensitive)) {
            showDetail(o.key);
            return;
        }
    for (const auto &o : nwchemAdvancedOptions())
        if ((o.keyword + ' ' + o.key).contains(query, Qt::CaseInsensitive)) {
            showDetail(o.key);
            return;
        }
    uiContext.showMessage(tr("「%1」に一致する設定はありません。").arg(query), 5000);
}

QFormLayout *CalculationPanel::group(const QString &key, const QString &title) {
    auto *card = new SettingsCard(title);
    card->setObjectName("calculationCard_" + key);
    formWidget->layout()->addWidget(card);
    auto *note = new QLabel;
    note->setProperty("muted", true);
    card->header()->insertWidget(1, note);
    auto *resetButton = new QPushButton(tr("このセクションを既定に戻す"));
    resetButton->setObjectName("calculationResetSection_" + key);
    resetButton->setProperty("link", true);
    resetButton->setCursor(Qt::PointingHandCursor);
    resetButton->hide();
    card->header()->addWidget(resetButton);
    connect(resetButton, &QPushButton::clicked, this, [this, key] {
        for (const auto &section : std::as_const(sections))
            if (section.key == key)
                reset(section.keys, {}, detailsView->groupsInSection(key));
    });
    auto *form = new FormLayout;
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(10);
    card->body()->addLayout(form);
    sections << Section{key, title, card, form, {}, note, resetButton, {}};
    nav->addEntry(title, key);
    return form;
}

QFormLayout *CalculationPanel::group(NwchemSection section, const QString &title) {
    auto *form = group(nwchemSectionKey(section), title);
    sections.last().conditional = section;
    return form;
}

void CalculationPanel::addRow(QFormLayout *form, const QString &key, const QString &label, QWidget *field) {
    auto *text = new QLabel;
    text->setTextFormat(Qt::RichText);
    text->setBuddy(field);
    text->setProperty("rowLabel", label);
    fieldLabels[key] = text;
    labels[key] = label;
    rows[key] = field;
    rowKeys[field] = key;
    sectionOf[key] = sections.last().key;
    sections.last().keys << key;
    if (!fieldOrder.contains(key))
        fieldOrder << key;
    form->addRow(text, field);
}

void CalculationPanel::choice(QFormLayout *form, const QString &label, const QString &key) {
    auto *combo = new QComboBox;
    combo->setObjectName("nwchem_" + key);
    for (const auto &c : nwchemChoices(key))
        combo->addItem(c.label, c.value);
    fields[key] = combo;
    addRow(form, key, label, combo);
    connect(combo, &QComboBox::currentIndexChanged, this,
            [this, combo, key] { change(key, combo->currentData().toString()); });
}

void CalculationPanel::buttons(QFormLayout *form, const QString &label, const QString &key, bool chips,
                               const QStringList &texts) {
    auto *combo = new QComboBox;
    combo->setObjectName("nwchem_" + key);
    for (const auto &c : nwchemChoices(key))
        combo->addItem(c.label, c.value);
    fields[key] = combo;
    auto *group = new ChoiceButtons(combo, chips ? ChoiceButtons::Chips : ChoiceButtons::Segments, texts);
    group->setObjectName("calculationChoice_" + key);
    choices << group;
    addRow(form, key, label, group);
    rowKeys[combo] = key;
    connect(combo, &QComboBox::currentIndexChanged, this,
            [this, combo, key] { change(key, combo->currentData().toString()); });
}

void CalculationPanel::integer(QFormLayout *form, const QString &label, const QString &key) {
    auto *spin = new QSpinBox;
    spin->setObjectName("nwchem_" + key);
    const auto &spec = nwchemSettingSpec(key);
    spin->setRange(spec.minimum, spec.maximum);
    spin->setKeyboardTracking(false);
    spin->setMaximumWidth(180);
    fields[key] = spin;
    addRow(form, key, label, spin);
    connect(spin, &QSpinBox::valueChanged, this, [this, key](int n) { change(key, n); });
}

void CalculationPanel::real(QFormLayout *form, const QString &label, const QString &key) {
    auto *spin = new QDoubleSpinBox;
    spin->setObjectName("nwchem_" + key);
    const auto &spec = nwchemSettingSpec(key);
    spin->setRange(spec.minimum, spec.maximum);
    spin->setDecimals(spec.decimals);
    spin->setKeyboardTracking(false);
    spin->setMaximumWidth(180);
    fields[key] = spin;
    addRow(form, key, label, spin);
    connect(spin, &QDoubleSpinBox::valueChanged, this, [this, key](double n) { change(key, n); });
}

void CalculationPanel::flag(QFormLayout *form, const QString &label, const QString &key) {
    auto *check = new QCheckBox(label);
    check->setObjectName("nwchem_" + key);
    fields[key] = check;
    // The check box carries the text; the label column keeps only the mark of a change.
    addRow(form, key, label, check);
    fieldLabels[key]->setProperty("rowLabel", QString());
    connect(check, &QCheckBox::toggled, this, [this, key](bool b) { change(key, b); });
}

void CalculationPanel::help(QFormLayout *form, const QString &text) {
    form->addRow(caption(text));
}

void CalculationPanel::refreshElementBases(const QJsonObject &s) {
    QStringList symbols;
    for (const auto &a : editorContext.displayDocument().atoms())
        if (!symbols.contains(a.element))
            symbols << a.element;
    std::sort(symbols.begin(), symbols.end(),
              [](const auto &a, const auto &b) { return element(a).number < element(b).number; });
    const auto overrides = s["basis_overrides"].toObject();
    const auto pastedElements = nwchemPastedBasis(s["basis_custom"].toString(), false).elements;
    const QSignalBlocker blocker(elementBases);
    elementBases->setRowCount(symbols.size());
    for (int row = 0; row < symbols.size(); ++row) {
        const auto symbol = symbols[row];
        auto *item = new QTableWidgetItem(symbol);
        item->setFlags(Qt::ItemIsEnabled);
        elementBases->setItem(row, 0, item);
        auto *combo = qobject_cast<QComboBox *>(elementBases->cellWidget(row, 1));
        if (!combo || combo->property("element") != symbol) {
            combo = new QComboBox;
            combo->setObjectName("nwchem_basis_" + symbol);
            combo->setProperty("element", symbol);
            combo->addItem({}, QString());
            for (const auto &c : nwchemChoices("basis"))
                combo->addItem(c.label, c.value);
            elementBases->setCellWidget(row, 1, combo);
            connect(combo, &QComboBox::currentIndexChanged, this, [this, combo, symbol] {
                auto next = nwchemSettings(editorContext.document())["basis_overrides"].toObject();
                if (combo->currentData().toString().isEmpty())
                    next.remove(symbol);
                else
                    next[symbol] = combo->currentData().toString();
                change("basis_overrides", next);
            });
        }
        const QSignalBlocker comboBlocker(combo);
        const bool pasted = pastedElements.contains(symbol);
        combo->setItemText(
            0, pasted ? tr("貼り付けた基底")
                      : tr("共通（%1）").arg(nwchemBasisLabel(QJsonObject{{"basis", s["basis"]}})));
        const int index = pasted ? 0 : combo->findData(overrides[symbol].toString());
        combo->setCurrentIndex(std::max(0, index));
        combo->setEnabled(!pasted);
    }
    int height = elementBases->horizontalHeader()->height() + 2 * elementBases->frameWidth();
    for (int row = 0; row < symbols.size(); ++row)
        height += elementBases->rowHeight(row);
    elementBases->setFixedHeight(std::min(height, 220));
}

void CalculationPanel::refreshConstraintTable(const Document &d, const QJsonObject &s) {
    const auto list = s["constraints"].toArray();
    const QSignalBlocker blocker(constraints);
    constraints->setRowCount(list.size());
    // Update items in place: this also runs from the table's own itemChanged signal.
    const auto cell = [](QTableWidget *table, int row, int column, Qt::ItemFlags flags = {}) {
        auto *item = table->item(row, column);
        if (!item) {
            item = new QTableWidgetItem;
            if (flags)
                item->setFlags(flags);
            table->setItem(row, column, item);
        }
        return item;
    };
    const auto shown = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
    for (int row = 0; row < list.size(); ++row) {
        const auto c = list[row].toObject();
        const bool free = c["free"].toBool();
        cell(constraints, row, 0, shown)->setText(nwchemCoordinateLabel(d, idsFromJson(c["atoms"])));
        auto *value = cell(constraints, row, 1);
        value->setFlags(free ? shown : shown | Qt::ItemIsEditable);
        value->setText(free ? tr("（固定しない）") : QLocale().toString(c["value"].toDouble(), 'f', 4));
        cell(constraints, row, 2, shown | Qt::ItemIsUserCheckable)
            ->setCheckState(free ? Qt::Unchecked : Qt::Checked);
    }
}

void CalculationPanel::refreshScanLabels(const Document &d, const QJsonObject &s) {
    const auto scan = idsFromJson(s["scan_atoms"]), scan2 = idsFromJson(s["scan2_atoms"]);
    scanCoordinate->setText(scan.isEmpty() ? tr("未設定") : nwchemCoordinateLabel(d, scan));
    scanCoordinate2->setText(scan2.isEmpty() ? tr("なし（1次元）") : nwchemCoordinateLabel(d, scan2));
}

void CalculationPanel::refreshFragments(const Document &d, const QJsonObject &s) {
    const QSignalBlocker fragmentBlocker(fragments);
    const auto list = s["fragment_guess"].toArray();
    fragments->setRowCount(list.size());
    const auto cell = [](QTableWidget *table, int row, int column, Qt::ItemFlags flags = {}) {
        auto *item = table->item(row, column);
        if (!item) {
            item = new QTableWidgetItem;
            if (flags)
                item->setFlags(flags);
            table->setItem(row, column, item);
        }
        return item;
    };
    const auto shown = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
    for (int row = 0; row < list.size(); ++row) {
        const auto o = list[row].toObject();
        QMap<QString, int> counts;
        QStringList numbers;
        for (const auto &id : idsFromJson(o["atoms"]))
            if (const int i = d.indexOf(d.resolveAtom(id)); i >= 0) {
                ++counts[d.atomAt(i).element];
                numbers << QString::number(i + 1);
            }
        QString formula;
        for (auto it = counts.begin(); it != counts.end(); ++it)
            formula += it.key() + (it.value() > 1 ? QString::number(it.value()) : QString());
        auto *atoms = cell(fragments, row, 0, shown);
        atoms->setText(tr("%1（%n 原子）", nullptr, int(numbers.size())).arg(formula));
        atoms->setToolTip(numbers.join(", "));
        cell(fragments, row, 1)->setText(QString::number(o["charge"].toInt()));
        cell(fragments, row, 2)->setText(QString::number(o["multiplicity"].toInt(1)));
    }
}

void CalculationPanel::refreshPastedBasisLabel(const QJsonObject &s) {
    const auto basis = nwchemPastedBasis(s["basis_custom"].toString(), false),
               ecp = nwchemPastedBasis(s["ecp_custom"].toString(), true);
    QStringList parts;
    if (!basis.elements.isEmpty())
        parts << tr("基底: %1").arg(basis.elements.join(", "));
    if (!ecp.elements.isEmpty())
        parts << tr("ECP: %1").arg(ecp.elements.join(", "));
    pastedBasis->setText(!basis.error.isEmpty() || !ecp.error.isEmpty() ? tr("読めない行があります")
                         : parts.isEmpty()                              ? tr("なし")
                                                                        : parts.join(tr("、")));
}

void CalculationPanel::refreshMonomers(const Document &d) {
    QStringList parts;
    for (const auto &atoms : nwchemBsseMonomers(d)) {
        QMap<QString, int> counts;
        for (int i : atoms)
            ++counts[d.atomAt(i).element];
        QString formula;
        for (const auto &symbol : counts.keys())
            formula += symbol + (counts[symbol] > 1 ? QString::number(counts[symbol]) : QString());
        parts << formula;
    }
    monomers->setText(parts.size() < 2 ? tr("単量体: 結合していない分子が2個以上必要です。")
                                       : tr("単量体 %1 個: %2（電荷は原子の形式電荷から決めます）")
                                             .arg(parts.size())
                                             .arg(parts.join(tr("、"))));
}

void CalculationPanel::addConstraint() {
    uiContext.safe([&] {
        const auto [ids, value] = selectedCoordinate(editorContext, editorContext.selection());
        const auto &doc = editorContext.document();
        auto list = nwchemSettings(doc)["constraints"].toArray();
        list.append(QJsonObject{{"atoms", idsToJson(doc.externalIds(ids))},
                                {"value", std::round(value * 1e4) / 1e4}});
        change("constraints", list);
    });
}

void CalculationPanel::setScanCoordinate(bool second) {
    uiContext.safe([&] {
        const auto [ids, value] = selectedCoordinate(editorContext, editorContext.selection());
        const double start = std::round(value * 1e4) / 1e4;
        const double end = ids.size() == 2   ? start + 0.5
                           : ids.size() == 3 ? std::min(start + 60, 179.0)
                                             : (start <= 0 ? start + 180 : start - 180);
        if (busy || !editorContext.editable())
            return;
        const QString prefix = second ? "scan2_" : "scan_";
        editorContext.edit(second ? tr("スキャン座標2を設定") : tr("スキャン座標を設定"), [&](Document &d) {
            auto s = d.data()["nwchem"].toObject();
            s[prefix + "atoms"] = idsToJson(d.externalIds(ids));
            s[prefix + "start"] = start;
            s[prefix + "end"] = end;
            s["task"] = "scan";
            d.setDataEntry("nwchem", s);
        });
    });
}

void CalculationPanel::addFragment(bool rest) {
    uiContext.safe([&] {
        if (busy || !editorContext.editable())
            return;
        const auto &d = editorContext.document();
        auto list = nwchemSettings(d)["fragment_guess"].toArray();
        QSet<AtomId> taken;
        for (const auto &value : std::as_const(list))
            for (const auto &id : idsFromJson(value.toObject()["atoms"]))
                if (const AtomId aid = d.resolveAtom(id); aid.valid())
                    taken.insert(aid);
        AtomIds atoms;
        if (rest) {
            for (const auto &a : d.atoms())
                if (!taken.contains(a.id))
                    atoms << a.id;
            if (atoms.isEmpty())
                fail(tr("すべての原子がどれかのフラグメントに含まれています。"));
        } else {
            atoms = editorContext.selection();
            if (atoms.isEmpty())
                fail(tr("フラグメントにする原子を「1 分子」で選択してください。"));
            for (AtomId id : std::as_const(atoms))
                if (taken.contains(id))
                    fail(tr("選択した原子は、すでに別のフラグメントに含まれています。"));
        }
        int charge = 0, electrons = 0;
        for (AtomId id : std::as_const(atoms)) {
            const auto &a = d.atom(id);
            const auto *center = d.findCenter(id);
            charge += center ? center->oxidation : a.charge;
            electrons += element(a.element).number;
        }
        list.append(QJsonObject{{"atoms", idsToJson(d.externalIds(atoms))},
                                {"charge", charge},
                                {"multiplicity", (electrons - charge) % 2 ? 2 : 1}});
        change("fragment_guess", list);
    });
}

void CalculationPanel::pasteBasis() {
    if (busy || !editorContext.editable())
        fail(tr("候補を確定・取消し、整形の終了後に設定してください。"));
    const quint64 rev = editorContext.revision();
    const auto s = nwchemSettings(editorContext.document());
    const auto result = askPastedBasis(this, s["basis_custom"].toString(), s["ecp_custom"].toString());
    if (!result)
        return;
    if (busy || !editorContext.editable())
        fail(tr("候補を確定・取消し、整形の終了後に設定してください。"));
    if (editorContext.revision() != rev)
        return;
    editorContext.edit(tr("基底・ECPを貼り付け"), [&](Document &d) {
        setNwchemSetting(d, "basis_custom", result->first);
        setNwchemSetting(d, "ecp_custom", result->second);
    });
}

void CalculationPanel::change(const QString &key, const QJsonValue &value) {
    if (busy || !editorContext.editable())
        return;
    const auto &current = editorContext.document();
    if (nwchemSettingValue(current, nwchemSettings(current), key) == value)
        return;
    uiContext.safe([&] {
        editorContext.edit(tr("NWChem計算条件を変更"), [&](Document &d) { setNwchemSetting(d, key, value); });
    });
}

void CalculationPanel::changeDetail(const QString &key, const QJsonValue &value) {
    if (busy || !editorContext.editable() || nwchemAdvanced(editorContext.document()).value(key) == value)
        return;
    uiContext.safe([&] {
        editorContext.edit(tr("NWChem詳細設定を変更"),
                           [&](Document &d) { setNwchemAdvanced(d, key, value); });
    });
}

QStringList CalculationPanel::changedKeys(const QJsonObject &s) const {
    QStringList result;
    const auto defaults = nwchemDefaults();
    auto order = fieldOrder; // In the order of the form, then the fields with their own rows.
    for (const auto &key : labels.keys())
        if (!order.contains(key))
            order << key;
    for (const auto &key : order)
        if (defaults.contains(key) && s[key] != defaults[key])
            result << key;
    return result;
}

bool CalculationPanel::changedOnly() const {
    return changeFilter->currentData() == "changed";
}

QWidget *CalculationPanel::readOnlyRow(QLabel *value, QPushButton *link) {
    auto *row = new QWidget;
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);
    layout->addWidget(value);
    layout->addWidget(link);
    layout->addStretch();
    return row;
}

void CalculationPanel::reset(const QStringList &keys, const QString &name, const QStringList &groups) {
    if (busy || !editorContext.editable())
        return;
    const auto defaults = nwchemDefaults();
    const auto changed = changedKeys(nwchemSettings(editorContext.document()));
    const auto a = nwchemAdvanced(editorContext.document());
    QStringList targets, options;
    for (const auto &key : keys)
        if (changed.contains(key) && key != "extra_input" && key != "extra_tasks")
            targets << key;
    for (const auto &o : nwchemAdvancedOptions())
        if (a.contains(o.key) && (groups.contains("*") || groups.contains(o.group)))
            options << o.key;
    if (targets.isEmpty() && options.isEmpty())
        return;
    QString title = name;
    if (title.isEmpty()) {
        QString what = targets.isEmpty() ? detailsView->optionLabel(options[0]) : labels.value(targets[0]);
        if (targets.size() + options.size() > 1) {
            const QString targetSection =
                targets.isEmpty() ? detailsView->sectionOf(options[0]) : sectionOf.value(targets[0]);
            for (const auto &section : std::as_const(sections))
                if (section.key == targetSection)
                    what = section.title;
        }
        title = tr("「%1」を既定に戻す").arg(what);
    }
    uiContext.safe([&] {
        editorContext.edit(title, [&](Document &d) {
            auto s = d.data()["nwchem"].toObject();
            for (const auto &key : targets)
                s[key] = defaults[key];
            d.setDataEntry("nwchem", s);
            for (const auto &key : options)
                setNwchemAdvanced(d, key, QJsonValue::Undefined);
        });
    });
}

void CalculationPanel::showSection(const QString &key) {
    for (const auto &section : std::as_const(sections))
        if (section.key == key) {
            if (!section.card->isVisible() && changedOnly())
                changeFilter->setCurrentIndex(0);
            formWidget->layout()->activate();
            QScopedValueRollback guard(scrolling, true);
            scroll->verticalScrollBar()->setValue(section.card->y() - 16);
            nav->setCurrentKey(key);
            return;
        }
}

void CalculationPanel::followScroll() {
    if (scrolling)
        return;
    const auto *bar = scroll->verticalScrollBar();
    const bool bottom = bar->maximum() > 0 && bar->value() >= bar->maximum();
    QString current;
    for (const auto &section : std::as_const(sections))
        if (section.card->isVisibleTo(formWidget) &&
            (current.isEmpty() || bottom || section.card->y() <= bar->value() + 40))
            current = section.key;
    nav->setCurrentKey(current);
}

void CalculationPanel::filterRows() {
    const bool only = changedOnly();
    const auto &d = editorContext.displayDocument();
    const auto changed = changedKeys(nwchemSettings(d));
    const auto changedSections = detailsView->filterRows(d, only);
    for (const auto &section : std::as_const(sections)) {
        bool any = changedSections.contains(section.key);
        for (int row = 0; row < section.form->rowCount(); ++row) {
            QWidget *w = nullptr;
            for (const auto role : {QFormLayout::FieldRole, QFormLayout::SpanningRole})
                if (auto *item = section.form->itemAt(row, role); item && item->widget())
                    w = item->widget();
            const bool mine = changed.contains(rowKeys.value(w));
            any |= mine;
            section.form->setRowVisible(row, !only || mine);
        }
        section.card->setVisible(!only || any);
    }
}

void CalculationPanel::refreshChanges(const QJsonObject &s) {
    const auto &d = editorContext.displayDocument();
    const auto changed = changedKeys(s);
    const ChromeColors colors(palette());
    for (auto it = fieldLabels.begin(); it != fieldLabels.end(); ++it) {
        const auto text =
            marked(it.value()->property("rowLabel").toString(), changed.contains(it.key()), colors.accent);
        if (it.value()->text() != text)
            it.value()->setText(text);
        it.value()->setToolTip(changed.contains(it.key()) ? tr("既定値から変更しています。") : QString());
    }
    const auto a = nwchemAdvanced(d);
    for (const auto &section : std::as_const(sections)) {
        int count = 0;
        for (const auto &key : section.keys)
            count += changed.contains(key);
        count += detailsView->changedCountInSection(section.key, a);
        const auto use = section.conditional ? nwchemSectionUse(d, *section.conditional) : NwchemSectionUse();
        section.note->setText(use.used               ? QString()
                              : use.reason.isEmpty() ? tr("この計算では使いません")
                                                     : tr("この計算では使いません（%1）").arg(use.reason));
        if (auto *entry = nav->entry(section.key)) {
            entry->setData(NavList::BadgeRole, count ? tr("変更 %1").arg(count) : QString());
            entry->setData(NavList::NoteRole, use.used               ? QString()
                                              : use.reason.isEmpty() ? tr("使わない")
                                                                     : use.reason);
            entry->setData(NavList::MutedRole, !use.used);
            entry->setToolTip(section.note->text());
        }
        section.reset->setVisible(count && section.key != "extra");
    }
    nav->viewport()->update();
    changes->clear();
    const bool canEdit = editorContext.editable();
    for (const auto &key : changed) {
        auto *item = new QTreeWidgetItem(changes, {labels.value(key), valueText(key, s[key])});
        item->setData(0, Qt::UserRole, key);
        item->setToolTip(0, labels.value(key));
        item->setToolTip(1, valueText(key, s[key]));
        item->setForeground(0, colors.muted);
        if (key == "extra_input" || key == "extra_tasks")
            continue;
        auto *b = new QToolButton;
        b->setObjectName("calculationReset_" + key);
        b->setIcon(lineIcon("reset"));
        b->setProperty("flat", true);
        b->setToolTip(tr("「%1」を既定に戻す").arg(labels.value(key)));
        b->setEnabled(canEdit);
        changes->setItemWidget(item, 2, b);
        connect(b, &QToolButton::clicked, this,
                [this, key] { QTimer::singleShot(0, this, [this, key] { reset({key}); }); });
    }
    // The detailed options after the fields, in the order of the sections; held back ones muted.
    int total = changed.size();
    for (const auto &section : std::as_const(sections))
        for (const auto &o : nwchemAdvancedOptions()) {
            if (!a.contains(o.key) || detailsView->sectionOf(o.key) != section.key)
                continue;
            ++total;
            const bool used = nwchemAdvancedApplies(o, d);
            const auto value = used ? CalculationDetailsView::valueText(o, a[o.key])
                                    : tr("%1（保留）").arg(CalculationDetailsView::valueText(o, a[o.key]));
            auto *item = new QTreeWidgetItem(changes, {o.label, value});
            item->setData(0, Qt::UserRole, "advanced:" + o.key);
            item->setToolTip(0, tr("%1（%2の詳細設定）").arg(o.label, section.title));
            item->setToolTip(1, value);
            item->setForeground(0, colors.muted);
            if (!used)
                item->setForeground(1, colors.muted);
            auto *b = new QToolButton;
            b->setObjectName("calculationReset_advanced_" + o.key);
            b->setIcon(lineIcon("reset"));
            b->setProperty("flat", true);
            b->setToolTip(tr("「%1」を既定に戻す").arg(o.label));
            b->setEnabled(canEdit);
            changes->setItemWidget(item, 2, b);
            connect(b, &QToolButton::clicked, this, [this, key = o.key] {
                QTimer::singleShot(0, this, [this, key] { changeDetail(key, QJsonValue::Undefined); });
            });
        }
    changeCount->setText(total ? tr("%n 項目", nullptr, total) : QString());
    const int row = std::max(changes->sizeHintForRow(0), 26);
    changes->setFixedHeight(std::min(changes->topLevelItemCount(), 12) * row + 2 * changes->frameWidth());
    changes->setVisible(total);
    noChanges->setVisible(!total);
    changeFilters->button(1)->setText(tr("変更済み %1").arg(total));
    filterRows();
}

void CalculationPanel::refresh() {
    if (busy)
        return;
    QScopedValueRollback guard(busy, true);
    const auto &d = editorContext.displayDocument();
    const auto s = nwchemSettings(d);
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        const auto value = nwchemSettingValue(d, s, it.key());
        auto *w = it.value();
        const QSignalBlocker blocker(w);
        if (auto *c = qobject_cast<QComboBox *>(w)) {
            syncComboWithFallback(c, int(nwchemChoices(it.key()).size()), value.toVariant().toString());
        } else if (auto *spin = qobject_cast<QSpinBox *>(w))
            spin->setValue(value.toInt());
        else if (auto *spin = qobject_cast<QDoubleSpinBox *>(w))
            spin->setValue(value.toDouble());
        else if (auto *check = qobject_cast<QCheckBox *>(w))
            check->setChecked(value.toBool());
        else if (auto *line = qobject_cast<QLineEdit *>(w)) {
            if (line->text() != value.toString())
                line->setText(value.toString());
        }
    }
    for (auto *group : std::as_const(choices))
        group->sync();
    refreshElementBases(s);
    refreshConstraintTable(d, s);
    refreshScanLabels(d, s);
    refreshFragments(d, s);
    refreshPastedBasisLabel(s);
    nebController->refresh(d, s);
    refreshMonomers(d);
    const bool canEdit = editorContext.editable();
    detailsView->refresh(d, canEdit, palette());
    const auto &cfg = nwchemConfig(d);
    memoryState->setText(tr("%1 MB / MPIプロセス").arg(cfg.memoryMb));
    for (int i = 0; i < 2; ++i) {
        const auto &storedExtra = i ? cfg.extraTasks : cfg.extraInput;
        auto *edit = i ? extraTasks : extraInput;
        if (storedExtra != appliedExtra[i] || edit->toPlainText() == appliedExtra[i]) {
            appliedExtra[i] = storedExtra;
            if (edit->toPlainText() != appliedExtra[i])
                edit->setPlainText(appliedExtra[i]);
        }
    }
    for (auto it = fields.begin(); it != fields.end(); ++it)
        it.value()->setEnabled(nwchemSettingEditable(nwchemSettingSpec(it.key()), s));
    formWidget->setEnabled(canEdit);
    presetMenuController->setEnabled(canEdit);
    resetAll->setEnabled(canEdit);
    message->setText(editorContext.hasCandidate()
                         ? tr("未確定の分子候補を表示しています。確定・取消後に条件を編集できます。")
                     : editorContext.chemistryRunning() ? tr("分子の整形中です。終了後に条件を編集できます。")
                                                        : QString());
    banner->setVisible(!message->text().isEmpty());
    const auto restart = nwchemRestart(s);
    restartBanner->setVisible(!s["restart"].toObject().isEmpty());
    restartMessage->setText(
        restart.mode == "continue"
            ? tr("再開: "
                 "「%1」の続きを計算します。構造・拘束・分子軌道は再開元のデータベースの値を使うため、分子"
                 "の編集は反映できません。")
                  .arg(QFileInfo(restart.job).fileName())
        : restart.mode == "hessian"
            ? tr("再開: "
                 "「%1」の振動数計算のHessianと構造から遷移状態を探索します。分子の編集は反映できません。")
                  .arg(QFileInfo(restart.job).fileName())
        : restart.mode == "reuse"
            ? tr("再開: "
                 "「%1」のHessianを再利用して振動数と熱化学を求め直します。変えられるのは温度（最適化・振"
                 "動数の詳細設定）と同位体・質量です。")
                  .arg(QFileInfo(restart.job).fileName())
            : tr("再開の設定が不正です。"));
    const auto check = validateNwchem(d);
    const QString referenceName = cfg.method == NwchemMethod::Dft && check.reference != "rohf"
                                      ? (check.reference == "rhf" ? "RKS" : "UKS")
                                      : check.reference.toUpper();
    reference->setText(
        cfg.reference == NwchemReference::Auto && !referenceName.isEmpty()
            ? (check.reference == "rhf" ? tr("→ %1（閉殻）") : tr("→ %1（開殻）")).arg(referenceName)
            : QString());
    formalCharge->setText(d.hasCenters()
                              ? tr("配位中心の酸化数と形式電荷の合計（%1）を適用").arg(d.expectedCharge())
                              : tr("原子の形式電荷の合計（%1）を適用").arg(d.formalCharge()));
    summaryCard->update(d, &check);
    const bool ok = check.errors.isEmpty();
    validationCard->setState(ok ? StatusCard::Ok : StatusCard::Error,
                             ok ? (check.warnings.isEmpty() ? tr("入力を生成できます")
                                                            : tr("入力を生成できます（確認 %n 件）", nullptr,
                                                                 check.warnings.size()))
                                : tr("入力を生成できません（エラー %n 件）", nullptr, check.errors.size()));
    validation->setDiagnostics(check.diagnostics);
    validation->setVisible(validation->count());
    passed->setVisible(ok);
    detailsView->updateOutputFiles(d, check);
    refreshChanges(s);
    if (!detailsView->selectedKey().isEmpty())
        detailsView->describeSelected();
}

void CalculationPanel::addDetails(const QString &key, const QStringList &groups, bool open) {
    for (const auto &each : std::as_const(sections))
        if (each.key == key) {
            detailsView->addSectionDetails(key, each.card->body(), groups, open);
            return;
        }
}

void CalculationPanel::openDetails(const QString &key, bool unused) {
    detailsView->openSection(key, unused);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
    formWidget->layout()->activate();
}

void CalculationPanel::showDetail(const QString &key) {
    if (!detailsView->hasDetail(key))
        return;
    const auto &d = editorContext.displayDocument();
    workspace.showPanel(this);
    if (changedOnly() && !nwchemAdvanced(d).contains(key))
        changeFilter->setCurrentIndex(0);
    const QString section = detailsView->sectionOf(key);
    openDetails(section, !nwchemAdvancedApplies(*detailsView->option(key), d));
    {
        QScopedValueRollback guard(scrolling, true);
        scroll->ensureWidgetVisible(detailsView->rowWidget(key), 20, 80);
    }
    nav->setCurrentKey(section);
    detailsView->selectDetail(key);
    detailsView->editorWidget(key)->setFocus(Qt::OtherFocusReason);
}

void CalculationPanel::showDetailGroup(const QString &group) {
    const QString section = detailsView->sectionOfGroup(group);
    if (section.isEmpty())
        return;
    const auto &d = editorContext.displayDocument();
    workspace.showPanel(this);
    if (changedOnly())
        changeFilter->setCurrentIndex(0);
    bool used = false;
    for (const auto &o : nwchemAdvancedOptions())
        used |= o.group == group && nwchemAdvancedApplies(o, d);
    openDetails(section, !used);
    if (auto *heading = detailsView->groupHeading(group)) {
        QScopedValueRollback guard(scrolling, true);
        scroll->verticalScrollBar()->setValue(heading->mapTo(formWidget, QPoint()).y() - 16);
    }
    nav->setCurrentKey(section);
}

void CalculationPanel::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    navColumn->setVisible(width() >= 1040);
}

void CalculationPanel::applyChromeStyle() {
    const auto pal = palette();
    setStyleSheet(chromeRules(settingsRules() + R"(
        #calculationTab, #calculationRailScroll, #calculationRail { background: @window; }
        #calculationNav { background: @base; border: none; border-right: 1px solid @line; }
        QTreeWidget#calculationChanges, QListWidget#calculationValidation { background: transparent; }
        QLabel[detailGroup="true"] { font-weight: bold; padding: 10px 0 3px 8px; }
        QWidget[detailRow="true"] { border-radius: 6px; }
        QWidget[detailRow="true"]:hover { background: @hover; }
        QWidget[detailRow="true"][selected="true"] { background: @tint; }
        QPlainTextEdit#calculationSnippet { background: @window; }
        QLabel[pill] { border-radius: 8px; padding: 1px 7px; font-weight: bold; font-size: 11px; }
        QLabel[pill="applied"] { background: @tint; color: @accentText; }
        QLabel[pill="pending"] { background: @candidate; color: @candidateText; }
        QLabel[pill="error"] { background: @badTint; color: @error; }
    )",
                              pal));
    if (!busy)
        refresh(); // The marks are colored in their markup.
}
} // namespace mf
