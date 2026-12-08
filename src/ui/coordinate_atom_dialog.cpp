// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/coordinate_atom_dialog.h"
#include "editing/coordinates.h"
#include "editing/operations.h"
#include "editing/peptide.h"
#include "foundation/error.h"
#include "foundation/i18n.h"
#include "model/elements.h"
#include "ui/periodic_table.h"
#include "ui/theme.h"
#include <QtWidgets>
#include <charconv>
#include <cmath>

namespace mf {
namespace {
QByteArray quantizedPosition(const Vec &p) {
    char text[3 * 340];
    char *end = text;
    for (int axis = 0; axis < 3; ++axis) {
        if (axis)
            *end++ = ',';
        end = std::to_chars(end, text + sizeof text, p[axis] + 0., std::chars_format::fixed, 10).ptr;
    }
    return QByteArray(text, end - text);
}
} // namespace

std::optional<Atom> askCoordinateAtom(QWidget *parent, const Document &current, CoordinateUnit unit) {
    QDialog dialog(parent);
    dialog.setObjectName("coordinateAtomDialog");
    dialog.setWindowTitle(tr("座標を指定して原子を追加"));
    dialog.setMinimumWidth(480);
    dialog.setStyleSheet(chromeRules(R"(
        QToolButton { border: 1px solid @line; border-radius: 5px; background: @base; color: @text; }
        QToolButton:hover { background: @hover; }
        QToolButton:checked { background: @accent; border-color: @accent; color: @onAccent; font-weight: bold; }
        QLabel[note="true"] { color: @muted; }
    )",
                                     dialog.palette()));
    auto *layout = new QVBoxLayout(&dialog);
    layout->setSpacing(8);
    // A muted explanation, indented under the check box it explains.
    const auto note = [](const QString &text, bool indented = false) {
        auto *label = new QLabel(text);
        label->setWordWrap(true);
        label->setProperty("note", true);
        if (indented)
            label->setContentsMargins(24, 0, 0, 0);
        return label;
    };
    const auto heading = [&](const QString &text) {
        auto *label = new QLabel(text);
        auto font = label->font();
        font.setBold(true);
        label->setFont(font);
        layout->addSpacing(4);
        layout->addWidget(label);
    };
    auto *hint = new QLabel(tr("1原子を末尾（%1 番）に追加します。結合や水素の補完は「1 分子」で行えます。")
                                .arg(current.atomCount() + 1));
    hint->setWordWrap(true);
    layout->addWidget(hint);
    heading(tr("元素"));
    auto *symbol = new QComboBox;
    symbol->setObjectName("coordinateAtomElement");
    for (const auto &e : elements())
        symbol->addItem(e.symbol);
    symbol->addItems({"D", "T"});
    symbol->setCurrentIndex(-1);
    auto *common = new QGridLayout;
    common->setSpacing(6);
    QList<QToolButton *> quick;
    const QStringList symbols{"H", "C", "N", "O", "F", "P", "S", "Cl", "Br", "I", "D", "T"};
    for (int i = 0; i < symbols.size(); ++i) {
        auto *b = new QToolButton;
        b->setObjectName("coordinateAtomQuick" + symbols[i]);
        b->setText(symbols[i]);
        b->setCheckable(true);
        b->setMinimumHeight(30);
        b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        common->addWidget(b, i / 6, i % 6);
        QObject::connect(b, &QToolButton::clicked, &dialog,
                         [symbol, s = symbols[i]] { symbol->setCurrentText(s); });
        quick << b;
    }
    layout->addLayout(common);
    auto *otherRow = new QHBoxLayout;
    auto *periodic = new QPushButton(tr("周期表から選ぶ…"));
    periodic->setObjectName("coordinateAtomPeriodicTable");
    otherRow->addWidget(periodic);
    otherRow->addWidget(symbol);
    auto *elementName = new QLabel;
    elementName->setObjectName("coordinateAtomName");
    otherRow->addWidget(elementName, 1);
    layout->addLayout(otherRow);
    QObject::connect(periodic, &QPushButton::clicked, &dialog, [&] {
        PeriodicTableDialog table(symbol->currentText(), {}, &dialog);
        if (table.exec() == QDialog::Accepted && !table.selectedElement().isEmpty())
            symbol->setCurrentText(table.selectedElement());
    });
    heading(tr("位置 / %1").arg(unit == CoordinateUnit::Bohr ? "Bohr" : "Å"));
    auto *positionRow = new QHBoxLayout;
    QList<QLineEdit *> xyz;
    for (int i = 0; i < 3; ++i) {
        auto *label = new QLabel(QString("XYZ")[i]);
        auto *field = new QLineEdit;
        field->setObjectName(QString("coordinateAtom") + QString("XYZ")[i]);
        field->setPlaceholderText("0.0");
        field->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        field->setAccessibleName(
            QString("%1 / %2").arg(QString("XYZ")[i]).arg(unit == CoordinateUnit::Bohr ? "Bohr" : "Å"));
        label->setBuddy(field);
        positionRow->addWidget(label);
        positionRow->addWidget(field, 1);
        xyz << field;
    }
    layout->addLayout(positionRow);
    auto *nearest = new QLabel;
    nearest->setObjectName("coordinateAtomNearest");
    nearest->setWordWrap(true);
    layout->addWidget(nearest);
    heading(tr("質量（省略可）"));
    auto *mass = new QLineEdit;
    mass->setObjectName("coordinateAtomMass");
    mass->setPlaceholderText(tr("既定"));
    layout->addWidget(mass);
    layout->addWidget(note(tr("整数＝質量数（例: 13 = ¹³C）、小数＝amu、空欄＝既定値")));
    layout->addSpacing(4);
    auto *ghost = new QCheckBox(tr("ゴースト原子"));
    layout->addWidget(ghost);
    layout->addWidget(note(tr("NWChemではbq元素として出力します。基底の割当が別途必要です。"), true));
    auto *fixed = new QCheckBox(tr("固定原子"));
    layout->addWidget(fixed);
    layout->addWidget(note(tr("座標編集・削除を禁止し、NWChemのconstraints fix atomへ出力します。"), true));
    auto *error = new QLabel;
    error->setWordWrap(true);
    auto errorPalette = error->palette();
    errorPalette.setColor(QPalette::WindowText, errorColor(errorPalette));
    error->setPalette(errorPalette);
    layout->addWidget(error);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("1原子を追加"));
    layout->addWidget(buttons);

    std::optional<Atom> atom;
    const auto places = atomPlaces(current);
    const auto validate = [&](bool fullCheck) {
        atom.reset();
        // The nearest atom as soon as X, Y and Z are numbers, before an element is chosen too.
        nearest->clear();
        int closest = -1;
        double distance = 0;
        try {
            const Vec p =
                coordinateAtom("H", {xyz[0]->text(), xyz[1]->text(), xyz[2]->text()}, "", unit).position;
            for (int i = 0; i < current.atomCount(); ++i)
                if (const double r = (current.atomAt(i).position - p).norm(); closest < 0 || r < distance) {
                    closest = i;
                    distance = r;
                }
            if (closest >= 0) {
                const auto &a = current.atomAt(closest);
                const auto place = places.value(a.id);
                const auto number = QString::number(closest + 1);
                nearest->setText((place.isEmpty()
                                      ? tr("最も近い原子は %1%2、%3 Å").arg(a.element, number)
                                      : tr("最も近い原子は %1%2（%3）、%4 Å").arg(a.element, number, place))
                                     .arg(distance, 0, 'f', 3));
            }
        } catch (const std::exception &) {
        }
        try {
            auto entered =
                coordinateAtom(symbol->currentText(), {xyz[0]->text(), xyz[1]->text(), xyz[2]->text()},
                               mass->text(), unit, ghost->isChecked(), fixed->isChecked());
            if (!entered.position.allFinite() || entered.position.cwiseAbs().maxCoeff() > 1e6 ||
                !std::isfinite(entered.mass) || entered.mass < 0 || entered.isotope < 0 ||
                entered.radical < 0)
                fail(tr("原子の座標・属性が不正です。"));
            if (closest >= 0 && distance < 1e-8 &&
                quantizedPosition(current.atomAt(closest).position) == quantizedPosition(entered.position))
                fail(tr("2つの原子が同じ位置に重なっています。"));
            if (entered.isotope && (entered.isotope < element(entered.element).number || entered.mass > 0))
                fail(tr("同位体の指定が不正です。"));
            if (fullCheck) {
                Document next = current;
                next.addAtom(entered);
                const auto errors = next.validate();
                if (!errors.isEmpty())
                    fail(errors.join('\n'));
            }
            atom = entered;
            error->clear();
        } catch (const std::exception &e) {
            error->setText(QString::fromUtf8(e.what()));
        }
        buttons->button(QDialogButtonBox::Ok)->setEnabled(atom.has_value());
    };
    const auto lightValidate = [&] { validate(false); };
    const auto chosen = [&] {
        const auto s = symbol->currentText();
        for (auto *b : std::as_const(quick))
            b->setChecked(b->text() == s);
        elementName->setText(s == "D"      ? tr("重水素")
                             : s == "T"    ? tr("三重水素")
                             : s.isEmpty() ? QString()
                                           : element(s).name());
        validate(false);
    };
    for (auto *field : xyz)
        QObject::connect(field, &QLineEdit::textChanged, &dialog, lightValidate);
    QObject::connect(mass, &QLineEdit::textChanged, &dialog, lightValidate);
    QObject::connect(symbol, &QComboBox::currentIndexChanged, &dialog, chosen);
    QObject::connect(ghost, &QCheckBox::toggled, &dialog, lightValidate);
    QObject::connect(fixed, &QCheckBox::toggled, &dialog, lightValidate);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        validate(true);
        if (atom)
            dialog.accept();
    });
    validate(false);
    if (dialog.exec() != QDialog::Accepted)
        return std::nullopt;
    return atom;
}
} // namespace mf
