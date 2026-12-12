// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/edit_page.h"
#include "editing/coordinates.h"
#include "editing/operations.h"
#include "editing/peptide.h"
#include "foundation/i18n.h"
#include "model/elements.h"
#include "model/settings.h"
#include "ui/chrome_layouts.h"
#include "ui/settings_widgets.h"
#include "ui/theme.h"
#include <QtWidgets>

namespace mf {
namespace {
QString value(QComboBox *b) {
    return b->currentData().toString();
}
Vec fields(QDoubleSpinBox *const *spins) {
    return {spins[0]->value(), spins[1]->value(), spins[2]->value()};
}
QString atomName(const Document &d, AtomId id) {
    return d.atom(id).element + QString::number(d.indexOf(id) + 1);
}
} // namespace

EditPage::EditPage(EditorContext &editorServices, UiServices &uiServices, QWidget *parent)
    : PropertyPage(editorServices, uiServices, parent) {
    auto *outer = form();
    // A pending candidate atom by atom, then the selection in click order, above the edit pages.
    candidateCard = new QFrame;
    candidateCard->setObjectName("candidateCard");
    auto *changes = new QVBoxLayout(candidateCard);
    changes->setContentsMargins(10, 8, 10, 10);
    changes->setSpacing(6);
    auto *changesTitle = new QLabel(tr("変更候補の内容"));
    auto bold = changesTitle->font();
    bold.setBold(true);
    changesTitle->setFont(bold);
    changes->addWidget(changesTitle);
    candidateChanges = new QLabel;
    candidateChanges->setObjectName("candidateChanges");
    candidateChanges->setTextFormat(Qt::RichText);
    candidateChanges->setWordWrap(true);
    changes->addWidget(candidateChanges);
    auto *changesNote = new QLabel(tr("確定するまで分子は変わりません。確定後も Ctrl+Z で戻せます。"));
    changesNote->setWordWrap(true);
    changes->addWidget(changesNote);
    candidateCard->hide();
    outer->addRow(candidateCard);

    auto *card = new QFrame;
    card->setObjectName("selectionCard");
    card->setProperty("card", true);
    auto *cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(10, 8, 10, 10);
    cardLayout->setSpacing(6);
    selectionTitle = new QLabel;
    selectionTitle->setObjectName("selectionTitle");
    selectionTitle->setFont(bold);
    cardLayout->addWidget(selectionTitle);
    selectionList = new QLabel;
    selectionList->setObjectName("selectionList");
    selectionList->setTextFormat(Qt::RichText);
    selectionList->setWordWrap(true);
    cardLayout->addWidget(selectionList);
    auto *cardButtons = new FlowLayout(nullptr, 6, 6); // Wraps in a narrow column.
    auto *clearSelection = new QPushButton(tr("選択解除"));
    clearSelection->setObjectName("clearSelection");
    connect(clearSelection, &QPushButton::clicked, this, [this] { editorContext.setSelection({}); });
    enableWithSelection(clearSelection, 1);
    cardButtons->addWidget(clearSelection);
    auto *deleteSelection = new QPushButton(tr("選択原子を削除"));
    deleteSelection->setObjectName("deleteSelection");
    deleteSelection->setToolTip(
        tr("選択した原子を削除する候補を作ります（Delete）。確定するまで元に戻せます。"));
    connect(deleteSelection, &QPushButton::clicked, this,
            [this] { uiContext.safe([this] { emit deleteRequested(requireSelection()); }); });
    enableWithSelection(deleteSelection, 1);
    cardButtons->addWidget(deleteSelection);
    // Refining only the selection, as "全体整形" above the view refines the whole molecule.
    auto *refineSelection = new QPushButton(tr("局所整形"));
    refineSelection->setObjectName("refineSelectionButton");
    refineSelection->setToolTip(tr("力場で選択原子だけを動かして整え、候補として表示します。"));
    connect(refineSelection, &QPushButton::clicked, this, [this] {
        uiContext.safe([this] { editorContext.runWorker("refine", {}, requireSelection()); });
    });
    enableWithSelection(refineSelection, 1);
    cardButtons->addWidget(refineSelection);
    cardLayout->addLayout(cardButtons);
    keepSelection = new QCheckBox(tr("編集後に選択維持"));
    keepSelection->setObjectName("keepSelection");
    keepSelection->setToolTip(tr("オフでは、編集を確定するたびに選択を解除します。"));
    keepSelection->setChecked(uiContext.preference(Preference::keepSelection, true).toBool());
    cardLayout->addWidget(keepSelection);
    deleteTerminate = new QCheckBox(tr("削除後に水素で終端化"));
    deleteTerminate->setObjectName("deleteTerminate");
    deleteTerminate->setChecked(true);
    deleteTerminate->setToolTip(
        tr("すべての削除（Delete・ツールバー・削除ツール・右クリック）に適用します。削除した原子"
           "だけに付いていた水素も一緒に削除します。"));
    cardLayout->addWidget(deleteTerminate);
    outer->addRow(card);

    // The atoms and bonds under the selection; transformations and attributes on pages of their own.
    auto *f = outer;
    QStringList symbols;
    for (const auto &e : elements())
        symbols << e.symbol;
    section(f, QT_TR_NOOP("元素"));
    elementBox = choices(f, tr("追加・変更する元素"), symbols);
    elementBox->setCurrentIndex(elementBox->findData("C"));
    elementBox->setObjectName("elementSelector");
    elementBox->setToolTip(
        tr("「配置」ツールで置く原子・配位中心の元素、「元素を変更」で選択原子に設定する元素です。"
           "パレットで原子・配位中心を選ぶと連動します。"));
    enableWithSelection(
        button(f, tr("選択原子をこの元素に変更"),
               [this] { emit replaceElementsRequested(requireSelection(), value(elementBox)); }),
        1);
    // In a card like the rest of the page: how the 3D view colors the atoms.
    auto *color =
        choices(f, tr("3D画面の色分け"), {tr("元素"), tr("残基"), tr("鎖"), tr("二次構造"), tr("単色")},
                {"element", "residue", "chain", "secondary", "uniform"});
    color->setObjectName("moleculeColorMode");
    color->setToolTip(
        tr("残基: 残基ごとに色を変えます。鎖: たんぱく質・核酸の残基を鎖ごとの色にし、配位子・イオン・水は"
           "元素の色のままにします。二次構造: αヘリックス・βシート・ループ・核酸ごとに色分けします。"
           "単色: すべての原子を下の「色」で選んだ色にします。"));
    // The color of "単色": one of a few, or any from the color dialog.
    static constexpr std::pair<const char *, const char *> palette[] = {
        {QT_TR_NOOP("赤"), "#c8323c"}, {QT_TR_NOOP("橙"), "#e8822a"},   {QT_TR_NOOP("黄"), "#e3c13b"},
        {QT_TR_NOOP("緑"), "#4a9e52"}, {QT_TR_NOOP("水色"), "#5ab4d6"}, {QT_TR_NOOP("青"), "#3f6fb5"},
        {QT_TR_NOOP("紫"), "#8a5aa8"}, {QT_TR_NOOP("灰色"), "#9a9a9a"}};
    const auto swatch = [](const QColor &c) {
        QPixmap pixmap(14, 14);
        pixmap.fill(c);
        return QIcon(pixmap);
    };
    auto *uniform = new QComboBox;
    uniform->setObjectName("moleculeUniformColor");
    for (const auto &[name, hex] : palette)
        uniform->addItem(swatch(QColor(hex)), translated(name), QString(hex));
    uniform->addItem(tr("その他の色…"));
    uniform->setEnabled(false);
    uniform->setProperty("chosen", 0);
    currentUniformColor = QColor(palette[0].second);
    f->addRow(tr("色"), uniform);
    connect(color, &QComboBox::currentIndexChanged, this, [this, color, uniform] {
        uniform->setEnabled(value(color) == "uniform");
        emit colorModeChanged(value(color));
    });
    connect(uniform, &QComboBox::currentIndexChanged, this, [this, uniform](int index) {
        if (const QColor c(uniform->itemData(index).toString()); c.isValid()) {
            uniform->setProperty("chosen", index);
            currentUniformColor = c;
            emit uniformColorChanged(c);
        }
    });
    // "その他の色…" asks for a color, which an item before it then holds; cancelling keeps the last one.
    connect(uniform, &QComboBox::activated, this, [this, uniform, swatch](int index) {
        if (index != uniform->count() - 1)
            return;
        const int chosen = uniform->property("chosen").toInt();
        const auto c =
            QColorDialog::getColor(QColor(uniform->itemData(chosen).toString()), this, tr("単色の色"));
        if (!c.isValid()) {
            uniform->setCurrentIndex(chosen);
            return;
        }
        int custom = uniform->count() - 2;
        if (!uniform->itemData(custom, Qt::UserRole + 1).toBool()) {
            uniform->insertItem(++custom, QString());
            uniform->setItemData(custom, true, Qt::UserRole + 1);
        }
        uniform->setItemIcon(custom, swatch(c));
        uniform->setItemText(custom, c.name());
        uniform->setItemData(custom, c.name());
        uniform->setCurrentIndex(custom);
    });

    // The coordinate table, when shown, edits the same values.
    positionCard = section(f, QT_TR_NOOP("座標（1原子）"));
    for (int i = 0; i < 3; ++i) {
        positionFields[i] = number(f, QString("XYZ")[i] + QString(" / Å"));
        positionFields[i]->setObjectName(QString("atomPosition") + QString("XYZ")[i]);
        positionFields[i]->setSpecialValueText("—");
        enableWithSelection(positionFields[i], 1, 1);
    }
    enableWithSelection(button(f, tr("座標を適用"),
                               [this] {
                                   auto id = requireSelection(1).first();
                                   Vec p = fields(positionFields);
                                   editorContext.edit(tr("座標を変更"), [=](Document &d) {
                                       transform(d, {id}, Mat::Identity(), p - d.atom(id).position);
                                   });
                               }),
                        1, 1);
    enableWithSelection(button(f, tr("選択原子を原点へ"),
                               [this] {
                                   auto ids = requireSelection(1);
                                   editorContext.edit(tr("原点へ移動"), [=](Document &d) { orient(d, ids); });
                                   emit moved();
                               }),
                        1, 1);
    section(f, QT_TR_NOOP("配置・結合"));
    auto *depth = number(f, tr("配置平面の奥行き / Å"));
    depth->setToolTip(
        tr("空白をクリックして原子・部品を置く平面の、画面奥行き方向の位置です（0: 画面中心）。"));
    connect(depth, &QDoubleSpinBox::valueChanged, this, &EditPage::depthChanged);
    bondKind = choices(f, tr("結合種類"),
                       {tr("単結合"), tr("二重結合"), tr("三重結合"), tr("芳香族"), tr("配位（供与→中心）"),
                        tr("結合を削除")},
                       {"single", "double", "triple", "aromatic", "dative", "none"});
    enableWithSelection(button(f, tr("選択した2原子を結合"),
                               [this] {
                                   auto ids = requireSelection(2);
                                   emit bondAtomsRequested(ids[0], ids[1], value(bondKind));
                               }),
                        2, 2);
    auto *side = button(f, tr("結合の片側を選択"), [this] {
        auto ids = requireSelection(2);
        editorContext.setSelection(editorContext.displayDocument().bondSide(ids[0], ids[1]));
    });
    side->setToolTip(tr("2原子の結合で分子を切り分け、後に選んだ原子の側をすべて選択します。"));
    enableWithSelection(side, 2, 2);
}

void EditPage::refresh(const AtomChanges &changes) {
    const bool candidate = editorContext.hasCandidate();
    candidateCard->setVisible(candidate);
    if (!candidate)
        return;
    const auto &committed = editorContext.document();
    const auto &d = editorContext.displayDocument();
    const ChromeColors chrome(palette());
    const auto marker = [](const QColor &color, const QString &mark) {
        return QString("<span style=\"color:%1\"><b>%2</b></span>").arg(color.name(), mark);
    };
    // The first 8 changes are described; the rest are only counted.
    QStringList lines;
    const int total = changes.removed.size() + changes.added.size() + (changes.moved.isEmpty() ? 0 : 1);
    const auto full = [&] { return lines.size() >= 8; };
    const auto line = [&](const QColor &color, const QString &mark, const QString &name,
                          const QString &text) {
        lines << QString("%1&nbsp; <b>%2</b>&nbsp; %3")
                     .arg(marker(color, mark), name.toHtmlEscaped(), text.toHtmlEscaped());
    };
    for (const auto &a : changes.removed) {
        if (full())
            break;
        const auto place = atomPlace(committed, a.id);
        line(chrome.bad, "×", atomName(committed, a.id),
             place.isEmpty() ? tr("削除", "change") : tr("%1　削除").arg(place));
    }
    for (const auto &a : d.atoms()) {
        if (full())
            break;
        if (changes.added.contains(a.id)) {
            QString partner;
            for (AtomId n : d.neighbors(a.id))
                if (committed.contains(n)) {
                    partner = atomName(committed, n);
                    break;
                }
            line(chrome.good, "○", a.element,
                 partner.isEmpty() ? tr("追加", "change") : tr("%1 に結合　追加").arg(partner));
        }
    }
    if (!changes.moved.isEmpty() && !full())
        line(chrome.candidateText, "○", tr("%n 原子", nullptr, changes.moved.size()), tr("移動", "change"));
    if (total > lines.size())
        lines << tr("ほか %n 件", nullptr, total - int(lines.size()));
    candidateChanges->setText(lines.join("<br>"));
}

void EditPage::refreshSelection() {
    const auto &d = editorContext.displayDocument();
    const auto &selected = editorContext.selection();
    AtomIds shown;
    for (AtomId id : selected)
        if (d.contains(id))
            shown << id;
    const int count = int(shown.size());
    selectionTitle->setText(shown.isEmpty() ? tr("選択なし") : tr("選択 %n 原子", nullptr, count));
    if (shown.isEmpty())
        selectionList->setText(tr("3D画面で原子をクリックして選択します。Shift／Ctrl＋クリックで順に追加し、"
                                  "2〜4原子で距離・角度・二面角を測定します。"));
    else {
        QStringList rows;
        for (int n = 0; n < std::min<int>(count, 8); ++n) {
            const auto place = atomPlace(d, shown[n]);
            rows << QString("<b>%1</b>&nbsp; %2%3")
                        .arg(n + 1)
                        .arg(atomName(d, shown[n]))
                        .arg(place.isEmpty() ? QString() : "&nbsp;&nbsp;" + place.toHtmlEscaped());
        }
        if (count > 8)
            rows << tr("ほか %n 原子", nullptr, count - 8);
        selectionList->setText(rows.join("<br>"));
    }
    if (selected.size() == 1 && d.contains(selected.first())) {
        const auto &a = d.atom(selected.first());
        for (int i = 0; i < 3; ++i)
            positionFields[i]->setValue(a.position[i]);
    } else {
        for (auto *field : positionFields)
            field->setValue(field->minimum());
    }
    if (selected.size() == 2)
        if (auto b = d.bond(selected[0], selected[1]))
            bondKind->setCurrentIndex(bondKind->findData(bondKindName(b->kind)));
}

void EditPage::setPositionVisible(bool visible) {
    if (positionCard)
        positionCard->setVisible(visible);
}

void EditPage::applyChromeStyle() {
    if (candidateCard)
        candidateCard->setStyleSheet(chromeRules(R"(
            #candidateCard { background: @candidate; border: 1px solid @candidateLine; border-radius: 8px; }
            QLabel { color: @candidateText; }
        )",
                                                 palette()));
}

bool EditPage::keepsSelection() const {
    return keepSelection && keepSelection->isChecked();
}

bool EditPage::terminatesOnDelete() const {
    return deleteTerminate && deleteTerminate->isChecked();
}

QString EditPage::selectedElement() const {
    return value(elementBox);
}

void EditPage::setSelectedElement(const QString &symbol) {
    if (elementBox)
        elementBox->setCurrentIndex(elementBox->findData(symbol));
}

QString EditPage::selectedBondKind() const {
    return value(bondKind);
}

QColor EditPage::uniformColor() const {
    return currentUniformColor;
}
} // namespace mf
