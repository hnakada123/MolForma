// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/coordinate_model.h"
#include "foundation/i18n.h"
#include "model/elements.h"
#include "ui/line_icons.h"
#include "ui/theme.h"
#include <QPainter>
#include <QPalette>
#include <QPixmap>

namespace mf {
namespace {
constexpr int IdRole = Qt::UserRole;
constexpr int FixedRole = Qt::UserRole + 1;

CoordinateColumn documentColumn(int column) {
    return column == CoordinateChargeColumn    ? CoordinateColumn::Charge
           : column == CoordinateRadicalColumn ? CoordinateColumn::Radical
           : column == CoordinateNameColumn    ? CoordinateColumn::Name
                                               : CoordinateColumn(column);
}
bool textColumn(int column) {
    return column <= CoordinateMassColumn || column >= CoordinateChargeColumn;
}
} // namespace

QString CoordinateDelegate::displayText(const QVariant &value, const QLocale &locale) const {
    if (kind == CoordinateCell) {
        bool ok;
        const double number = value.toString().toDouble(&ok);
        if (ok) {
            // A value that rounds to zero reads 0.000000, not -0.000000.
            const auto text = QString::number(number, 'f', 6);
            return text == "-0.000000" ? text.mid(1) : text;
        }
    }
    return QStyledItemDelegate::displayText(value, locale);
}

void CoordinateDelegate::initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const {
    QStyledItemDelegate::initStyleOption(option, index);
    if (kind == CoordinateCell)
        option->displayAlignment = Qt::AlignRight | Qt::AlignVCenter;
    else if (kind == AtomCell) {
        option->text += QString::number(index.row() + 1);
        option->font.setBold(true);
    } else {
        option->displayAlignment = Qt::AlignCenter;
        if (option->text.isEmpty()) {
            option->text = tr("既定");
            for (const auto role : {QPalette::Text, QPalette::HighlightedText})
                option->palette.setColor(role, ChromeColors(option->palette).muted);
        }
    }
}

void CoordinateDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option,
                               const QModelIndex &index) const {
    QStyledItemDelegate::paint(painter, option, index);
    if (kind != AtomCell || !index.data(FixedRole).toBool())
        return;
    const int side = 12;
    lineIcon("lock", ChromeColors(option.palette).muted)
        .paint(painter,
               QRect(option.rect.right() - side - 6, option.rect.center().y() - side / 2, side, side));
}

CoordinateModel::CoordinateModel(QObject *parent, Edit edit, QStringList titles, QStringList tips)
    : QAbstractTableModel(parent), edit(std::move(edit)), titles(std::move(titles)), tips(std::move(tips)) {}

void CoordinateModel::show(View next) {
    if (next.document.atomCount() != shown.document.atomCount()) {
        beginResetModel();
        shown = std::move(next);
        endResetModel();
    } else {
        shown = std::move(next);
        if (rowCount() > 0)
            emit dataChanged(index(0, 0), index(rowCount() - 1, CoordinateColumnCount - 1));
    }
    emit headerDataChanged(Qt::Horizontal, CoordinateXColumn, CoordinateZColumn);
}

void CoordinateModel::clearIcons() {
    icons.clear();
}

AtomId CoordinateModel::id(int row) const {
    return row >= 0 && row < shown.document.atomCount() ? shown.document.atomAt(row).id : AtomId{};
}

int CoordinateModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : shown.document.atomCount();
}

int CoordinateModel::columnCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : CoordinateColumnCount;
}

QVariant CoordinateModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal || section < 0 || section >= CoordinateColumnCount)
        return QAbstractTableModel::headerData(section, orientation, role);
    if (role == Qt::DisplayRole)
        return section >= CoordinateXColumn && section <= CoordinateZColumn
                   ? QString("%1 / %2")
                         .arg(QString("XYZ")[section - CoordinateXColumn])
                         .arg(shown.unit == CoordinateUnit::Bohr ? "Bohr" : "Å")
                   : titles[section];
    if (role == Qt::ToolTipRole)
        return tips[section];
    return {};
}

Qt::ItemFlags CoordinateModel::flags(const QModelIndex &index) const {
    if (!index.isValid())
        return Qt::NoItemFlags;
    const auto &atom = shown.document.atomAt(index.row());
    const int col = index.column();
    auto flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
    if (shown.editable && textColumn(col) &&
        !(atom.fixed && col >= CoordinateXColumn && col <= CoordinateZColumn))
        flags |= Qt::ItemIsEditable;
    if (shown.editable && (col == CoordinateGhostColumn || col == CoordinateFixedColumn))
        flags |= Qt::ItemIsUserCheckable;
    return flags;
}

QVariant CoordinateModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid())
        return {};
    const auto &atom = shown.document.atomAt(index.row());
    const int col = index.column();
    const bool added = shown.changes.added.contains(atom.id), moved = shown.changes.moved.contains(atom.id);
    switch (role) {
    case Qt::DisplayRole:
    case Qt::EditRole:
        if (textColumn(col))
            return coordinateText(atom, documentColumn(col), shown.unit);
        if (col == CoordinatePlaceColumn)
            return shown.places.value(atom.id);
        if (col == CoordinateChangeColumn)
            return added ? tr("追加", "atom change") : moved ? tr("移動", "atom change") : QString();
        return {};
    case Qt::CheckStateRole:
        if (col == CoordinateGhostColumn || col == CoordinateFixedColumn)
            return (col == CoordinateGhostColumn ? atom.ghost : atom.fixed) ? Qt::Checked : Qt::Unchecked;
        return {};
    case Qt::DecorationRole:
        if (col == CoordinateAtomColumn)
            return atomDot(atom);
        if (col == CoordinateChangeColumn && (added || moved))
            return mark(added ? "added" : "moved");
        return {};
    case Qt::ForegroundRole:
        if (col == CoordinatePlaceColumn ||
            (atom.fixed && col >= CoordinateXColumn && col <= CoordinateZColumn))
            return QBrush(shown.muted);
        if (col == CoordinateChangeColumn)
            return QBrush(added ? shown.good : shown.changed);
        return {};
    case Qt::ToolTipRole:
        return col >= CoordinateChargeColumn ? tips[col]
               : col == CoordinateMassColumn ? tr("例: 13 = ¹³C、13.003355 = 質量（amu）、空欄 = 既定値")
               : col == CoordinateGhostColumn
                   ? tr("NWChemではbq元素として出力します。基底の割当が別途必要です。")
               : col == CoordinateFixedColumn
                   ? tr("座標編集・削除を禁止し、NWChemのconstraints fix atomへ出力します。")
               : col >= CoordinateXColumn && col <= CoordinateZColumn && atom.fixed
                   ? tr("固定原子は座標を編集できません")
                   : QString();
    case IdRole:
        return shown.document.externalId(atom.id);
    case FixedRole:
        return col == CoordinateAtomColumn ? QVariant(atom.fixed) : QVariant();
    default:
        return {};
    }
}

bool CoordinateModel::setData(const QModelIndex &index, const QVariant &value, int role) {
    if (!index.isValid() ||
        !(flags(index) & (role == Qt::CheckStateRole ? Qt::ItemIsUserCheckable : Qt::ItemIsEditable)))
        return false;
    const int col = index.column();
    if (role == Qt::CheckStateRole)
        edit(id(index.row()), documentColumn(col), value.toInt() == Qt::Checked ? "1" : "0");
    else if (role == Qt::EditRole && textColumn(col))
        edit(id(index.row()), documentColumn(col), value.toString());
    else
        return false;
    return true;
}

QIcon CoordinateModel::atomDot(const Atom &atom) const {
    const auto key = (atom.ghost ? "@" : "") + atom.element;
    if (const auto it = icons.constFind(key); it != icons.constEnd())
        return *it;
    QPixmap pixmap(QSize(28, 28));
    pixmap.setDevicePixelRatio(2);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    const auto color = toColor(element(atom.element).color);
    // A ghost has no nucleus: only the outline.
    p.setPen(QPen(color.darker(160), atom.ghost ? 1.6 : 1));
    p.setBrush(atom.ghost ? QBrush(Qt::NoBrush) : QBrush(color));
    p.drawEllipse(QRectF(2.5, 2.5, 9, 9));
    p.end();
    return *icons.insert(key, QIcon(pixmap));
}

QIcon CoordinateModel::mark(const QString &kind) const {
    auto &icon = icons["#" + kind];
    if (icon.isNull())
        icon = changeIcon(kind);
    return icon;
}
} // namespace mf
