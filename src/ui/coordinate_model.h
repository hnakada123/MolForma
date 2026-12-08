// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "editing/coordinates.h"
#include "editing/operations.h"
#include "model/document.h"
#include <QAbstractTableModel>
#include <QColor>
#include <QHash>
#include <QIcon>
#include <QStyledItemDelegate>
#include <functional>
namespace mf {
// Columns by their number in the table model. The residue column is shown second and the change
// column first (moved header sections), so cells keep their numbers for MCP clients.
enum CoordinateTableColumn {
    CoordinateAtomColumn,
    CoordinateXColumn,
    CoordinateYColumn,
    CoordinateZColumn,
    CoordinateMassColumn,
    CoordinateGhostColumn,
    CoordinateFixedColumn,
    CoordinatePlaceColumn,
    CoordinateChangeColumn,
    // The atom attributes, shown with "属性の列".
    CoordinateChargeColumn,
    CoordinateRadicalColumn,
    CoordinateNameColumn,
    CoordinateColumnCount
};

// Cells of the coordinate table. The atom cell holds the element and shows the atom as the 3D view
// labels it ("C14"), with a lock when the atom is fixed. Coordinates read at a glance with six
// decimals, right aligned; editing a cell shows and keeps the full value, so an unchanged cell
// never rounds the geometry. A blank mass reads "既定".
class CoordinateDelegate : public QStyledItemDelegate {
  public:
    enum Kind { AtomCell, CoordinateCell, MassCell };
    explicit CoordinateDelegate(QObject *parent = nullptr, Kind kind = CoordinateCell)
        : QStyledItemDelegate(parent), kind(kind) {}
    QString displayText(const QVariant &value, const QLocale &locale) const override;
    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;

  protected:
    void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const override;

  private:
    Kind kind;
};

// The rows of the coordinate table: the atoms of the document shown, with each cell computed when
// the view asks for it, so that a refresh costs the visible cells only. Editing a cell or its check
// box calls `edit` with the atom, the document column and the text ("1" / "0" for a check).
class CoordinateModel : public QAbstractTableModel {
  public:
    struct View {
        Document document;
        AtomChanges changes; // Of a candidate against the committed document.
        QHash<AtomId, QString> places;
        CoordinateUnit unit = CoordinateUnit::Angstrom;
        bool editable = true;
        QColor muted, good, changed;
    };
    using Edit = std::function<void(AtomId id, CoordinateColumn column, const QString &text)>;
    CoordinateModel(QObject *parent, Edit edit, QStringList titles, QStringList tips);
    void show(View view);
    void clearIcons(); // After a change of theme.
    AtomId id(int row) const;
    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;

  private:
    View shown;
    Edit edit;
    QStringList titles, tips;
    // Icons of the atom cells by element ("@C" for a ghost), and of the change column ("#added").
    mutable QHash<QString, QIcon> icons;
    QIcon atomDot(const Atom &atom) const;
    QIcon mark(const QString &kind) const;
};
} // namespace mf
