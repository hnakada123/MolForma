// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/coordinates_panel.h"
#include "editing/chemistry.h"
#include "editing/peptide.h"
#include "foundation/files.h"
#include "foundation/structure_file.h"
#include "io/structure_io.h"
#include "model/geometry.h"
#include "model/settings.h"
#include "nwchem/nwchem_config.h"
#include "nwchem/nwchem_geometry.h"
#include "ui/chrome_layouts.h"
#include "ui/coordinate_atom_dialog.h"
#include "ui/editor_context.h"
#include "ui/line_icons.h"
#include "ui/settings_widgets.h"
#include "ui/structure_import.h"
#include "ui/theme.h"
#include <QtWidgets>
#include <algorithm>

namespace mf {
namespace {
// The structure files that "構造を読み込む…" and a drop on the tab read as a replacement candidate.
const QStringList structureSuffixes{"xyz", "mol", "sdf", "pdb", "ent", "cif", "mmcif"};
// Takes the width left over in its row of a FlowLayout; hidden, it takes none.
QWidget *gap() {
    auto *w = new QWidget;
    w->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    return w;
}
// Three faint atoms joined by bonds, above the text of the empty table.
QPixmap emptyPicture(const ChromeColors &c) {
    QPixmap pixmap(QSize(112, 112));
    pixmap.setDevicePixelRatio(2);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(c.line, 3, Qt::SolidLine, Qt::RoundCap));
    for (const QPointF end : {QPointF(28, 12), QPointF(12, 43), QPointF(44, 43)})
        p.drawLine(QPointF(28, 30), end);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(210, 63, 49, 140));
    p.drawEllipse(QPointF(28, 11), 7, 7);
    p.setBrush(QColor(69, 76, 84, 140));
    p.drawEllipse(QPointF(28, 30), 8, 8);
    p.setPen(QPen(c.muted, 1.5));
    p.setBrush(c.base);
    p.drawEllipse(QPointF(12, 43), 5, 5);
    p.drawEllipse(QPointF(44, 43), 5, 5);
    return pixmap;
}
} // namespace

CoordinatesPanel::CoordinatesPanel(EditorContext &editorServices, UiServices &uiServices,
                                   WorkspaceActions &workspaceActions, QWidget *parent)
    : QWidget(parent), editorContext(editorServices), uiContext(uiServices), workspace(workspaceActions) {
    setObjectName("coordinatesTab");
    setAcceptDrops(true);
    // Commands, the selection (or the candidate), the table and a footer, under the 3D view of
    // "1 分子" or in its place.
    auto *ll = new QVBoxLayout(this);
    ll->setContentsMargins(0, 0, 0, 0);
    ll->setSpacing(0);
    auto *toolbar = new QFrame;
    toolbar->setObjectName("coordinateToolbar");
    toolbar->setProperty("toolbar", true);
    auto *tools = new FlowLayout(toolbar, 8, 6);
    tools->setContentsMargins(12, 8, 12, 8);
    ll->addWidget(toolbar);
    // Replacing the structure (a candidate to confirm), then adding one atom.
    auto *structure = new QPushButton(tr("構造"));
    structure->setObjectName("coordinateStructure");
    structure->setIcon(lineIcon("import"));
    structure->setToolTip(tr("構造ファイル・XYZで今の構造を置き換える候補を作るか、原子を並べ替えるか、"
                             "全原子を削除します。"));
    auto *structureMenu = new QMenu(structure);
    structureMenu->setObjectName("coordinateStructureMenu");
    structureMenu->setToolTipsVisible(true);
    const auto structureAction = [&](const QString &text, const QString &name, const QString &icon,
                                     const QString &tip, const std::function<void()> &action) {
        auto *a = structureMenu->addAction(lineIcon(icon), text);
        a->setObjectName(name);
        a->setToolTip(tip);
        connect(a, &QAction::triggered, this, [this, action] { attempt(action); });
        editActions << a;
    };
    structureAction(tr("構造ファイルを読み込む…"), "coordinateImport", "import",
                    tr("XYZ・MOL・SDF・PDB・mmCIFを読み込み、今の構造を置き換える候補を作ります。"),
                    [this] { importFile(); });
    structureAction(tr("XYZを貼り付けて置き換え…"), "coordinatePaste", "paste",
                    tr("クリップボードのXYZ（Å）で今の構造を置き換える候補を作ります。"),
                    [this] { pasteXyz(); });
    // The order of the atoms, as the table and the NWChem geometry list them.
    auto *sortMenu = structureMenu->addMenu(lineIcon("sort"), tr("原子を並べ替え"));
    sortMenu->setObjectName("coordinateSortMenu");
    for (const auto &[text, mode] : {std::pair{tr("元素順"), "element"},
                                     {tr("残基順"), "residue"},
                                     {tr("選択した原子を先頭へ"), "selected"}}) {
        auto *a = sortMenu->addAction(text);
        a->setObjectName(QString("coordinateSort_") + mode);
        connect(a, &QAction::triggered, this,
                [this, mode = QString(mode)] { attempt([this, mode] { emit sortRequested(mode); }); });
        editActions << a;
    }
    connect(sortMenu, &QMenu::aboutToShow, this, [this] {
        findChild<QAction *>("coordinateSort_selected")
            ->setEnabled(editable() && !editorContext.selection().isEmpty());
    });
    structureMenu->addSeparator();
    structureAction(tr("全原子を削除"), "coordinateClear", "delete",
                    tr("すべての原子を削除する候補を作ります。"), [this] {
                        editorContext.edit(
                            tr("全原子を削除"), [](Document &d) { d.removeAtoms(d.atomIds()); }, true);
                    });
    structure->setMenu(structureMenu);
    tools->addWidget(structure);
    editControls << structure;
    button(tools, tr("原子を追加…"), "coordinateAdd", "plus", [this] { addAtom(); }, true);
    tools->addWidget(gap());
    filter = new QLineEdit;
    filter->setObjectName("coordinateFilter");
    filter->setPlaceholderText(tr("原子・元素・残基で絞り込み"));
    filter->setToolTip(tr("番号つきの原子名（C14）、元素、残基（GLY 2）で表の行を絞り込みます。"));
    filter->setClearButtonEnabled(true);
    filter->addAction(lineIcon("search"), QLineEdit::LeadingPosition);
    filter->setFixedWidth(160);
    tools->addWidget(filter);
    connect(filter, &QLineEdit::textChanged, this, [this] { applyFilter(); });
    attributes = new QPushButton(tr("属性の列"));
    attributes->setObjectName("coordinateAttributeColumns");
    attributes->setCheckable(true);
    attributes->setToolTip(tr("形式電荷・不対電子・原子名の列を表示して編集します。"));
    attributes->setChecked(uiContext.preference(Preference::coordinateAttributes, false).toBool());
    tools->addWidget(attributes);
    connect(attributes, &QPushButton::toggled, this, [this](bool on) {
        uiContext.setPreference(Preference::coordinateAttributes, on);
        for (const int column : {CoordinateChargeColumn, CoordinateRadicalColumn, CoordinateNameColumn})
            table->setColumnHidden(column, !on);
    });
    auto *unitBox = new QWidget;
    auto *unitRowLayout = new QHBoxLayout(unitBox);
    unitRowLayout->setContentsMargins(0, 0, 0, 0);
    unitRowLayout->addWidget(new QLabel(tr("単位")));
    units = new QComboBox;
    units->setToolTip(tr("表に表示する座標の単位です（NWChem入力の単位は「2 計算条件」で設定します）。"));
    units->setObjectName("coordinateUnits");
    units->addItems({"Å", "Bohr"});
    unitRowLayout->addWidget(units);
    tools->addWidget(unitBox);
    connect(units, &QComboBox::currentIndexChanged, this, [this] { refresh(); });
    // The geometry as an NWChem fragment (in the unit of the input) or as XYZ (always Å).
    exportButton = new QPushButton(tr("書き出し"));
    exportButton->setObjectName("coordinateExport");
    exportButton->setIcon(lineIcon("export"));
    exportButton->setToolTip(tr("座標と固定原子のNWChem入力断片か、XYZ（常にÅ）をコピー・保存します。"));
    auto *exportMenu = new QMenu(exportButton);
    exportMenu->setObjectName("coordinateExportMenu");
    exportMenu->setToolTipsVisible(true);
    const auto exportAction = [&](const QString &text, const QString &name, bool xyz, bool save) {
        auto *a = exportMenu->addAction(lineIcon(save ? "export" : "copy"), text);
        a->setObjectName(name);
        connect(a, &QAction::triggered, this, [this, xyz, save] { attempt([&] { exportText(xyz, save); }); });
        exportActions << a;
        return a;
    };
    exportAction(tr("NWChem座標ブロックをコピー"), "copyNwchemGeometry", false, false);
    exportAction(tr("NWChem座標ブロックを書き出す…"), "saveNwchemGeometry", false, true);
    exportMenu->addSeparator();
    exportAction(tr("XYZ（Å）をコピー"), "coordinateCopyXyz", true, false)
        ->setToolTip(tr("ゴーストは@元素、質量は第5列で書き出します（MolFormaの拡張）。"));
    exportAction(tr("XYZ（Å）を書き出す…"), "coordinateSaveXyz", true, true);
    for (auto *a : exportActions.mid(0, 2))
        a->setToolTip(tr("geometryブロックと固定原子のconstraintsです。電荷・基底・手法・taskと点電荷は"
                         "含みません。入力全体は「入力プレビュー」で確かめます。"));
    exportButton->setMenu(exportMenu);
    connect(exportMenu, &QMenu::aboutToShow, this, &CoordinatesPanel::refreshExport);
    tools->addWidget(exportButton);
    message = new QLabel;
    message->setObjectName("coordinateMessage");
    message->setWordWrap(true);
    message->setContentsMargins(12, 6, 12, 6);
    auto messagePalette = message->palette();
    messagePalette.setColor(QPalette::WindowText, errorColor(messagePalette));
    message->setPalette(messagePalette);
    message->hide();
    ll->addWidget(message);

    // The selection, and its measurement while the 3D view is hidden; a candidate replaces it. What
    // can be done to the selection is in the pages at the right of "1 分子", next to the table.
    selectionBar = new QFrame;
    selectionBar->setObjectName("coordinateSelectionBar");
    auto *bar = new FlowLayout(selectionBar, 8, 6);
    bar->setContentsMargins(12, 6, 12, 6);
    bar->setUniformRows(true);
    ll->addWidget(selectionBar);
    selectionHint =
        new ElidedLabel(tr("原子名か3D画面の原子をクリックして選択します（Shift／Ctrl＋クリックで追加）。"));
    selectionHint->setObjectName("coordinateSelectionHint");
    selectionHint->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed); // Elided only when narrow.
    bar->addWidget(selectionHint);
    selectionTitle = new QLabel;
    selectionTitle->setObjectName("coordinateSelectionTitle");
    selectionItems << selectionTitle;
    for (int i = 0; i < 3; ++i) {
        auto *chip = new QLabel;
        chip->setObjectName(QString("coordinateSelectionAtom%1").arg(i));
        chip->setProperty("chip", true);
        chip->setTextFormat(Qt::RichText);
        chips << chip;
        selectionItems << chip;
    }
    moreAtoms = new QLabel;
    measurement = new QLabel;
    measurement->setObjectName("coordinateMeasurement");
    selectionItems << moreAtoms << measurement << gap();
    for (auto *item : std::as_const(selectionItems))
        bar->addWidget(item);
    auto *deselect = new QToolButton;
    deselect->setObjectName("coordinateDeselect");
    deselect->setIcon(lineIcon("close"));
    deselect->setToolTip(tr("選択を解除"));
    bar->addWidget(deselect);
    connect(deselect, &QToolButton::clicked, this, [this] { editorContext.setSelection({}); });
    selectionItems << deselect;
    auto *candidateIcon = new QLabel;
    candidateIcon->setObjectName("coordinateCandidateIcon");
    auto *candidateTitle = new QLabel(tr("候補の座標を表示中"));
    candidateTitle->setObjectName("coordinateCandidateTitle");
    auto *candidateHint = new QLabel(tr("確定するまで表は編集できません"));
    auto *changeFilter = new QFrame;
    changeFilter->setObjectName("coordinateChangeFilter");
    changeFilter->setProperty("choice", "segments");
    auto *changeRow = new QHBoxLayout(changeFilter);
    changeRow->setContentsMargins(2, 2, 2, 2);
    changeRow->setSpacing(2);
    auto *changeGroup = new QButtonGroup(this);
    for (auto **b : {&showAll, &showChanged}) {
        *b = new QToolButton;
        (*b)->setCheckable(true);
        changeRow->addWidget(*b);
        changeGroup->addButton(*b);
    }
    showAll->setObjectName("coordinateShowAll");
    showAll->setChecked(true);
    showChanged->setObjectName("coordinateShowChanged");
    showChanged->setToolTip(tr("今の構造から追加・移動する原子の行だけを表示します。"));
    connect(changeGroup, &QButtonGroup::buttonClicked, this, [this] { applyFilter(); });
    compareNote = new QLabel;
    compareNote->setObjectName("coordinateCompareNote");
    candidateItems << candidateIcon << candidateTitle << candidateHint << gap() << changeFilter
                   << compareNote;
    for (auto *item : std::as_const(candidateItems))
        bar->addWidget(item);

    // The table, or what to do while there are no atoms.
    tablePages = new QStackedWidget;
    ll->addWidget(tablePages, 1);
    table = new QTableView;
    table->setObjectName("coordinateTable");
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table->setSortingEnabled(false);
    table->setShowGrid(false);
    table->setAlternatingRowColors(true);
    table->setFrameShape(QFrame::NoFrame);
    table->setMinimumWidth(360);
    table->verticalHeader()->setDefaultSectionSize(30);
    const QStringList titles{tr("原子"), "X / Å",        "Y / Å",        "Z / Å",
                             tr("質量"), tr("ゴースト"), tr("固定"),     tr("残基 · 名前"),
                             tr("変化"), tr("形式電荷"), tr("不対電子"), tr("原子名")};
    const QStringList tips{
        tr("元素記号を編集します（D・T、@Cでゴースト）。表示は3D画面と同じ番号つきの原子名です。"),
        {},
        {},
        {},
        tr("整数＝質量数、小数＝amu、空欄＝既定値"),
        tr("NWChemではbq元素として出力します。基底の割当が別途必要です。"),
        tr("座標編集・削除を禁止し、NWChemのconstraints fix atomへ出力します。"),
        tr("残基と、その中での原子名"),
        tr("候補で今の構造から追加・移動する原子"),
        tr("水素補完などの構造準備に使う形式電荷です。計算の全電荷は「2 計算条件」で設定します。"),
        tr("原子のラジカル属性です。計算のスピン多重度は「2 計算条件」で設定します。"),
        tr("PDB・残基で使う原子名です（例: CA）。")};
    model = new CoordinateModel(
        this,
        [this](AtomId id, CoordinateColumn column, const QString &text) {
            const auto unit = tableUnit();
            attempt([&] {
                editorContext.edit(tr("座標表を編集"),
                                   [=](Document &d) { setCoordinateCell(d, id, column, text, unit); });
            });
        },
        titles, tips);
    table->setModel(model);
    // Four rows at least: the 3D view above it gives way first.
    table->setMinimumHeight(table->horizontalHeader()->sizeHint().height() + 4 * 30 +
                            table->horizontalScrollBar()->sizeHint().height());
    auto *header = table->horizontalHeader();
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setSectionResizeMode(CoordinatePlaceColumn, QHeaderView::Stretch);
    header->moveSection(header->visualIndex(CoordinatePlaceColumn), 1);
    header->moveSection(header->visualIndex(CoordinateChangeColumn), 0);
    const QHash<int, int> widths{
        {CoordinateAtomColumn, 92},    {CoordinateXColumn, 132},     {CoordinateYColumn, 132},
        {CoordinateZColumn, 132},      {CoordinateMassColumn, 92},   {CoordinateGhostColumn, 72},
        {CoordinateFixedColumn, 56},   {CoordinateChangeColumn, 76}, {CoordinateChargeColumn, 76},
        {CoordinateRadicalColumn, 76}, {CoordinateNameColumn, 76}};
    for (auto it = widths.begin(); it != widths.end(); ++it)
        table->setColumnWidth(it.key(), it.value());
    table->setItemDelegateForColumn(CoordinateAtomColumn,
                                    new CoordinateDelegate(table, CoordinateDelegate::AtomCell));
    for (int column = CoordinateXColumn; column <= CoordinateZColumn; ++column)
        table->setItemDelegateForColumn(column, new CoordinateDelegate(table));
    table->setItemDelegateForColumn(CoordinateMassColumn,
                                    new CoordinateDelegate(table, CoordinateDelegate::MassCell));
    for (const int column : {CoordinateChargeColumn, CoordinateRadicalColumn, CoordinateNameColumn})
        table->setColumnHidden(column, !attributes->isChecked());
    tablePages->addWidget(table);
    connect(table->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        if (busy)
            return;
        QList<bool> marked(model->rowCount(), false);
        for (const auto &range : table->selectionModel()->selection())
            for (int row = range.top(); row <= range.bottom(); ++row)
                marked[row] = true;
        AtomIds ids;
        for (int row = 0; row < model->rowCount(); ++row)
            if (marked[row])
                ids << model->id(row);
        // Retain click order from the molecule view when adding table rows.
        const QSet<AtomId> rows(ids.begin(), ids.end());
        AtomIds ordered;
        QSet<AtomId> kept;
        for (AtomId id : editorContext.selection())
            if (rows.contains(id) && !kept.contains(id)) {
                ordered << id;
                kept.insert(id);
            }
        for (AtomId id : ids)
            if (!kept.contains(id))
                ordered << id;
        editorContext.setSelection(ordered);
    });
    auto *empty = new QWidget;
    empty->setObjectName("coordinateEmpty");
    // Not counted in the panel's minimum height (that of the table): the view above keeps its room.
    empty->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Ignored);
    auto *emptyLayout = new QGridLayout(empty);
    emptyLayout->setContentsMargins(24, 24, 24, 24);
    auto *card = new QFrame;
    card->setObjectName("coordinateEmptyCard");
    card->setMaximumWidth(560);
    auto *cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(32, 28, 32, 28);
    cardLayout->setSpacing(12);
    auto *picture = new QLabel;
    picture->setObjectName("coordinateEmptyPicture");
    picture->setAlignment(Qt::AlignCenter);
    cardLayout->addWidget(picture);
    auto *emptyTitle = new QLabel(tr("原子がありません"));
    emptyTitle->setObjectName("coordinateEmptyTitle");
    emptyTitle->setAlignment(Qt::AlignCenter);
    cardLayout->addWidget(emptyTitle);
    auto *emptyText = new QLabel(tr("構造ファイルを読み込むか、XYZを貼り付けて始めます。"
                                    "読み込んだ構造は候補として表示し、確定すると反映します。"));
    emptyText->setWordWrap(true);
    emptyText->setAlignment(Qt::AlignCenter);
    cardLayout->addWidget(emptyText);
    auto *emptyActions = new QHBoxLayout;
    emptyActions->addStretch();
    button(
        emptyActions, tr("構造を読み込む…"), "coordinateEmptyImport", "import", [this] { importFile(); },
        true)
        ->setProperty("primary", true);
    button(emptyActions, tr("XYZを貼り付け…"), "coordinateEmptyPaste", "paste", [this] { pasteXyz(); }, true);
    button(emptyActions, tr("原子を追加…"), "coordinateEmptyAdd", "plus", [this] { addAtom(); }, true);
    emptyActions->addStretch();
    cardLayout->addLayout(emptyActions);
    auto *emptyNote = new QLabel(
        tr("XYZ・MOL・SDF・PDB（.ent）・mmCIF（.cif）のファイルは、ここへドロップしても読み込めます。"
           "部品やアミノ酸配列から組み立てるときは左のパレットを使います。"));
    emptyNote->setObjectName("coordinateEmptyNote");
    emptyNote->setWordWrap(true);
    emptyNote->setAlignment(Qt::AlignCenter);
    cardLayout->addWidget(emptyNote);
    emptyLayout->addWidget(card, 0, 0, Qt::AlignCenter);
    tablePages->addWidget(empty);

    auto *footer = new QFrame;
    footer->setObjectName("coordinateFooter");
    auto *footerRow = new QHBoxLayout(footer);
    footerRow->setContentsMargins(12, 6, 12, 6);
    footerRow->setSpacing(16);
    footerRow->addWidget(
        new ElidedLabel(tr("ダブルクリックかF2で編集、Enterで確定。質量は整数＝質量数、小数＝amu、"
                           "空欄＝既定値。XYZの入出力は常にÅです。")),
        1);
    count = new QLabel;
    count->setObjectName("coordinateCount");
    footerRow->addWidget(count);
    ll->addWidget(footer);
}

QPushButton *CoordinatesPanel::button(QLayout *layout, const QString &text, const QString &name,
                                      const QString &icon, const std::function<void()> &action,
                                      bool editing) {
    auto *b = new QPushButton(text);
    b->setObjectName(name);
    if (!icon.isEmpty())
        b->setIcon(lineIcon(icon));
    layout->addWidget(b);
    if (editing)
        editControls << b;
    connect(b, &QPushButton::clicked, this, [this, action] { attempt(action); });
    return b;
}

void CoordinatesPanel::showAttributes() {
    emit tableRequested();
    attributes->setChecked(true);
    table->scrollTo(model->index(std::max(0, table->currentIndex().row()), CoordinateChargeColumn));
}

bool CoordinatesPanel::editable() const {
    return editorContext.editable();
}

CoordinateUnit CoordinatesPanel::tableUnit() const {
    return units->currentIndex() == 1 ? CoordinateUnit::Bohr : CoordinateUnit::Angstrom;
}

CoordinateUnit CoordinatesPanel::exportUnit() const {
    return nwchemConfig(editorContext.displayDocument()).geometryUnits;
}

void CoordinatesPanel::attempt(const std::function<void()> &action) {
    message->clear();
    message->hide();
    try {
        action();
    } catch (const std::exception &e) {
        // Restore rejected cells immediately; there is no hidden draft to export.
        refresh();
        message->setText(tr("%1\n操作は反映されていません。").arg(QString::fromUtf8(e.what())));
        message->show();
    }
}

void CoordinatesPanel::refresh() {
    if (busy)
        return;
    QScopedValueRollback guard(busy, true);
    const auto &d = editorContext.displayDocument();
    const bool candidate = editorContext.hasCandidate();
    const auto changes = candidate ? atomChanges(editorContext.document(), d) : AtomChanges{};
    const ChromeColors colors(palette());
    model->show({d, changes, atomPlaces(d), tableUnit(), editable(), colors.muted, colors.good,
                 colors.candidateText});
    table->setColumnHidden(CoordinateChangeColumn, !candidate);
    if (!candidate)
        showAll->setChecked(true);
    showAll->setText(tr("すべて %1").arg(d.atomCount()));
    showChanged->setText(tr("変化あり %1").arg(changes.added.size() + changes.moved.size()));
    compareNote->setText(
        changes.byOrder ? tr("原子の順番で今の構造と比べています（0.001 Å未満の差は同じ位置）") : QString());
    tablePages->setCurrentIndex(d.isEmpty() && !candidate ? 1 : 0);
    selectionBar->setVisible(tablePages->currentIndex() == 0);
    filter->setEnabled(!d.isEmpty());
    for (auto *control : std::as_const(editControls))
        control->setEnabled(editable());
    for (auto *action : std::as_const(editActions))
        action->setEnabled(editable());
    refreshExport();
    applyFilter();
    refreshSelection();
}

void CoordinatesPanel::refreshExport() {
    const auto &d = editorContext.displayDocument();
    const bool canEdit = editable();
    bool valid = !d.isEmpty() && canEdit;
    if (valid) {
        try {
            nwchemGeometry(d, exportUnit());
        } catch (const std::exception &) {
            valid = false;
        }
    }
    const auto unit = exportUnit() == CoordinateUnit::Bohr ? "Bohr" : "Å";
    exportActions[0]->setText(tr("NWChem座標ブロックをコピー（%1）").arg(unit));
    exportActions[1]->setText(tr("NWChem座標ブロックを書き出す…（%1）").arg(unit));
    for (int i = 0; i < exportActions.size(); ++i)
        exportActions[i]->setEnabled(i < 2 ? valid : (!d.isEmpty() && canEdit));
    exportButton->setEnabled(!d.isEmpty());
}

void CoordinatesPanel::applyFilter() {
    const auto needle = filter->text().trimmed();
    const bool changedOnly = editorContext.hasCandidate() && showChanged->isChecked();
    const auto text = [this](int row, int column) { return model->index(row, column).data().toString(); };
    for (int row = 0; row < model->rowCount(); ++row) {
        bool shown = !changedOnly || !text(row, CoordinateChangeColumn).isEmpty();
        if (shown && !needle.isEmpty())
            shown = (text(row, CoordinateAtomColumn) + QString::number(row + 1))
                        .contains(needle, Qt::CaseInsensitive) ||
                    text(row, CoordinatePlaceColumn).contains(needle, Qt::CaseInsensitive);
        if (table->isRowHidden(row) == shown)
            table->setRowHidden(row, !shown);
    }
    refreshCount();
}

void CoordinatesPanel::refreshCount() {
    const auto &d = editorContext.displayDocument();
    if (editorContext.hasCandidate()) {
        count->setText(
            tr("候補 %n 原子（今は %1）", nullptr, d.atomCount()).arg(editorContext.document().atomCount()));
        return;
    }
    int hidden = 0;
    for (int row = 0; row < model->rowCount(); ++row)
        hidden += table->isRowHidden(row);
    const auto fixed =
        std::count_if(d.atoms().begin(), d.atoms().end(), [](const Atom &a) { return a.fixed; });
    const int n = d.atomCount();
    count->setText(
        hidden
            ? tr("%n 原子・選択 %1・固定 %2・表示 %3", nullptr, n)
                  .arg(editorContext.selection().size())
                  .arg(fixed)
                  .arg(n - hidden)
            : tr("%n 原子・選択 %1・固定 %2", nullptr, n).arg(editorContext.selection().size()).arg(fixed));
}

void CoordinatesPanel::refreshSelection() {
    QScopedValueRollback guard(busy, true);
    // One selection of row ranges: selecting item by item is quadratic in the selected rows.
    const QSet<AtomId> chosen(editorContext.selection().begin(), editorContext.selection().end());
    const int last = CoordinateColumnCount - 1;
    QItemSelection rows;
    for (int row = 0; row < model->rowCount(); ++row) {
        if (!chosen.contains(model->id(row)))
            continue;
        if (!rows.isEmpty() && rows.last().bottom() == row - 1)
            rows.last() = QItemSelectionRange(rows.last().topLeft(), model->index(row, last));
        else
            rows.select(model->index(row, 0), model->index(row, last));
    }
    table->selectionModel()->select(rows, QItemSelectionModel::ClearAndSelect);
    // Atoms chosen in the 3D view: bring their rows into the table when none of them shows.
    const auto viewport = table->viewport()->rect();
    int first = -1;
    bool visible = false;
    for (const auto &range : std::as_const(rows))
        for (int row = range.top(); !visible && row <= range.bottom(); ++row)
            if (!table->isRowHidden(row)) {
                if (first < 0)
                    first = row;
                visible = table->visualRect(model->index(row, 0)).intersects(viewport);
            }
    if (!visible && first >= 0)
        table->scrollTo(model->index(first, 0), QAbstractItemView::PositionAtTop);
    refreshSelectionBar();
}

void CoordinatesPanel::refreshSelectionBar() {
    const auto &d = editorContext.displayDocument();
    const bool candidate = editorContext.hasCandidate();
    setStyledProperty(selectionBar, "candidate", candidate);
    // Atoms that a candidate removes are left out until it is confirmed or cancelled.
    AtomIds shown;
    for (AtomId id : editorContext.selection())
        if (d.contains(id))
            shown << id;
    const bool selecting = !candidate && !shown.isEmpty();
    selectionHint->setVisible(!candidate && shown.isEmpty());
    for (auto *w : std::as_const(selectionItems))
        w->setVisible(selecting);
    for (auto *w : std::as_const(candidateItems))
        w->setVisible(candidate);
    compareNote->setVisible(candidate && !compareNote->text().isEmpty());
    if (selecting) {
        const int n = int(shown.size());
        selectionTitle->setText(tr("%n 原子を選択", nullptr, n));
        const ChromeColors colors(palette());
        for (int i = 0; i < chips.size(); ++i) {
            chips[i]->setVisible(i < n);
            if (i >= n)
                continue;
            const int row = d.indexOf(shown[i]);
            const auto &atom = d.atomAt(row);
            auto color = toColor(element(atom.element).color);
            if (color.lightness() > 200) // Hydrogen's white would not show on the chip.
                color = colors.muted;
            const auto place = n <= 2 ? atomPlace(d, atom.id) : QString();
            chips[i]->setText(QString("<span style=\"color:%1\">●</span> <b>%2%3</b>%4")
                                  .arg(color.name(), atom.element)
                                  .arg(row + 1)
                                  .arg(place.isEmpty()
                                           ? QString()
                                           : QString(" <span style=\"color:%1\">%2</span>")
                                                 .arg(colors.muted.name(), place.toHtmlEscaped())));
        }
        moreAtoms->setVisible(n > chips.size());
        moreAtoms->setText(tr("ほか %n 原子", nullptr, n - int(chips.size())));
        QString measured;
        if (n >= 2 && n <= 4 && n == editorContext.selection().size()) {
            try {
                const double m = measure(d, shown);
                measured = QString("%1 %2 %3")
                               .arg(QStringList{tr("距離"), tr("角度"), tr("二面角")}[n - 2])
                               .arg(m, 0, 'f', 4)
                               .arg(n == 2 ? "Å" : "°");
            } catch (const std::exception &e) {
                measured = QString::fromUtf8(e.what());
            }
        }
        measurement->setText(measured);
        // The measurement panel of the 3D view shows it, unless the table is shown in its place.
        measurement->setVisible(!measured.isEmpty() && viewHidden);
    }
    refreshCount();
}

void CoordinatesPanel::addAtom() {
    if (!editable())
        fail(tr("候補を確定・取消し、実行中の整形を終了してください。"));
    const auto base = editorContext.revision();
    const auto atom = askCoordinateAtom(this, editorContext.document(), tableUnit());
    if (!atom)
        return;
    if (base != editorContext.revision() || !editable())
        fail(tr("入力中に分子が変更されました。原子を追加し直してください。"));
    AtomId addedId;
    editorContext.edit(tr("座標から原子を追加"), [&](Document &d) { addedId = d.addAtom(*atom); });
    if (addedId.valid())
        editorContext.setSelection({addedId});
    table->scrollTo(model->index(model->rowCount() - 1, 0));
    emit fitRequested();
}

void CoordinatesPanel::previewStructure(const Document &structure) {
    editorContext.edit(
        tr("座標から構造を読込"), [&](Document &d) { replaceCoordinateStructure(d, structure); }, true);
}

void CoordinatesPanel::pasteXyz() {
    const auto base = editorContext.revision();
    bool ok;
    const QString text = QInputDialog::getMultiLineText(
        this, tr("XYZを貼り付けて置き換え"),
        tr("原子数、コメント、元素 X Y Z（Å）。今の構造を置き換える候補を作ります。"),
        QApplication::clipboard()->text(), &ok);
    if (!ok)
        return;
    if (base != editorContext.revision())
        fail(tr("入力中に分子が変更されました。貼り付けをやり直してください。"));
    previewStructure(xyzStructure(text));
}

void CoordinatesPanel::importFile() {
    const auto base = editorContext.revision();
    const QString path = QFileDialog::getOpenFileName(
        this, tr("構造を読み込んで置換候補を作成"), uiContext.preference(Preference::directory).toString(),
        tr("分子構造 (*.xyz *.mol *.sdf *.pdb *.ent *.cif *.mmcif *.gz)"));
    if (path.isEmpty())
        return;
    if (base != editorContext.revision())
        fail(tr("読込中に分子が変更されました。読込をやり直してください。"));
    importPath(path);
}

void CoordinatesPanel::importPath(const QString &path) {
    uiContext.checkMcpPath(path);
    if (!editable())
        fail(tr("候補を確定・取消し、実行中の整形を終了してから読み込んでください。"));
    const auto base = editorContext.revision();
    const auto options = chooseStructureImport(this, path);
    if (!options)
        return;
    const auto imported = importChosenStructure(path, *options);
    showImportNotes(this, path, imported.notes);
    if (base != editorContext.revision())
        fail(tr("読込中に分子が変更されました。読込をやり直してください。"));
    previewStructure(imported.document);
    uiContext.setPreference(Preference::directory, QFileInfo(path).absolutePath());
}

void CoordinatesPanel::dragEnterEvent(QDragEnterEvent *event) {
    // Structure files become a replacement candidate here; other files (results, projects) go on to
    // the window, which opens them.
    const auto urls = event->mimeData()->urls();
    if (urls.size() == 1 && urls.first().isLocalFile() &&
        structureSuffixes.contains(structureSuffix(urls.first().toLocalFile())))
        event->acceptProposedAction();
    else
        event->ignore();
}

void CoordinatesPanel::dropEvent(QDropEvent *event) {
    const auto path = event->mimeData()->urls().value(0).toLocalFile();
    if (path.isEmpty())
        return;
    event->acceptProposedAction();
    // Read after the drop finishes, so the dialogs of what to read do not run inside the drag-and-drop loop.
    QTimer::singleShot(0, this, [this, path] { attempt([&] { importPath(path); }); });
}

QSize CoordinatesPanel::minimumSizeHint() const {
    // The toolbar and the selection bar wrap where the panel is narrow. The splitter beside the 3D view
    // reads the minimum, not the height for width, and would otherwise squeeze the table under them.
    auto size = QWidget::minimumSizeHint();
    if (layout()->hasHeightForWidth())
        size.setHeight(std::max(size.height(), layout()->totalMinimumHeightForWidth(width())));
    return size;
}

void CoordinatesPanel::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    if (event->size().width() != event->oldSize().width())
        updateGeometry(); // The bars may wrap differently: the minimum height follows.
}

void CoordinatesPanel::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    // Shown with "1 分子" or by its layout: catch up with what changed while hidden.
    workspace.refreshPanel(this);
}

void CoordinatesPanel::exportText(bool xyz, bool save) {
    if (!editable())
        fail(tr("候補を確定・取消し、実行中の整形を終了してから出力してください。"));
    const QString text =
        xyz ? editorContext.document().xyz() : nwchemGeometry(editorContext.document(), exportUnit());
    if (!save) {
        QApplication::clipboard()->setText(text);
        uiContext.showMessage(
            xyz ? tr("XYZ（Å）をコピーしました。") : tr("NWChem座標ブロックをコピーしました。"), 5000);
        return;
    }
    QString path = QFileDialog::getSaveFileName(
        this, xyz ? tr("XYZを保存（Å）") : tr("NWChem座標ブロックを保存"),
        xyz ? "molecule.xyz" : "geometry.nw", xyz ? "XYZ (*.xyz)" : "NWChem geometry fragment (*.nw)");
    if (path.isEmpty())
        return;
    const QString suffix = xyz ? ".xyz" : ".nw";
    if (!path.endsWith(suffix, Qt::CaseInsensitive))
        path += suffix;
    uiContext.checkMcpPath(path);
    writeFile(path, text.toUtf8());
}

void CoordinatesPanel::applyChromeStyle() {
    const auto pal = palette();
    const ChromeColors c(pal);
    setStyleSheet(chromeRules(settingsRules() + R"(
        #coordinateSelectionBar, #coordinateFooter, #coordinateEmpty { background: @base; }
        #coordinateSelectionBar { border-bottom: 1px solid @line; }
        #coordinateFooter { border-top: 1px solid @line; }
        #coordinateFooter QLabel, QLabel#coordinateSelectionHint, #coordinateEmptyCard QLabel { color: @muted; }
        QLineEdit#coordinateFilter { border: 1px solid @line; border-radius: 6px; padding: 4px 4px;
                                     background: @base; color: @text; }
        QPushButton#coordinateAttributeColumns:checked { background: @tint; border-color: @accent;
                                                         color: @accentText; font-weight: bold; }
        QLabel#coordinateSelectionTitle, QLabel#coordinateCandidateTitle { font-weight: bold; }
        QLabel[chip="true"] { border: 1px solid @line; border-radius: 11px; padding: 2px 8px; background: @base;
                              color: @text; }
        QLabel#coordinateMeasurement { color: @accentText; font-weight: bold; }
        QToolButton#coordinateDeselect { border: none; border-radius: 6px; padding: 4px; }
        QToolButton#coordinateDeselect:hover { background: @hover; }
        #coordinateSelectionBar[candidate="true"] { background: @candidate; border-bottom: 1px solid @candidateLine; }
        #coordinateSelectionBar[candidate="true"] QLabel { color: @candidateText; }
        #coordinateEmptyCard { border: 1px dashed @line; border-radius: 12px; }
        QLabel#coordinateEmptyTitle { color: @text; font-weight: bold; font-size: 16px; }
    )",
                              pal));
    for (auto *icon : findChildren<QLabel *>("coordinateCandidateIcon"))
        icon->setPixmap(lineIcon("layers", c.candidateText).pixmap(QSize(16, 16)));
    findChild<QLabel *>("coordinateEmptyPicture")->setPixmap(emptyPicture(c));
    // Selected rows in MolForma's tint, whatever the desktop's selection color.
    auto tablePalette = table->palette();
    tablePalette.setColor(QPalette::Highlight, c.tint);
    tablePalette.setColor(QPalette::HighlightedText, c.text);
    table->setPalette(tablePalette);
    model->clearIcons();
    refresh();
}
} // namespace mf
