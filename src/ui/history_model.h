// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "nwchem/history.h"
#include <QAbstractItemModel>
#include <QDate>
#include <QLocale>
#include <QStyledItemDelegate>
#include <QVector>
#include <optional>
#include <utility>

namespace mf {
enum HistoryColumn {
    StateColumn,
    NameColumn,
    LevelColumn,
    TaskColumn,
    CreatedColumn,
    DurationColumn,
    EnergyColumn,
    DeltaColumn,
    MemoColumn,
    HistoryColumnCount
};

enum HistoryRole {
    HistoryDirectoryRole = Qt::UserRole,
    HistoryKindRole = Qt::UserRole + 1,
    HistoryDetailRole = Qt::UserRole + 2,
    HistoryBarRole = Qt::UserRole + 3,
    HistoryGroupRole = Qt::UserRole + 4
};

struct HistoryEnergyUnit {
    const char *key;
    const char *label;
    double factor; // Per Hartree.
    int digits;
};

const HistoryEnergyUnit *historyEnergyUnits(int *count = nullptr);
std::pair<QString, QString> historyStateLabel(const HistoryEntry &e, bool owned);
QStringList historyStateFilterNames();
HistorySort historySortOf(int column);
QString historyHartree(double value, int digits = 8);
QString historySignedNumber(double value, int digits);
QString historyLevelText(const HistoryEntry &e);
QLocale historyDateLocale();
QString historyDayTitle(const QDate &day);
QString historyDayAndTime(const QDateTime &t);
QString historyEnergySource(const HistoryEntry &e);

// The rows of the job list: matching jobs grouped by day (when sorted by creation) or flat, or a
// placeholder line when no job matches.
class HistoryModel : public QAbstractItemModel {
  public:
    struct Job {
        HistoryEntry entry;
        bool owned = false;          // The run of this window.
        std::optional<double> delta; // ΔE / Hartree against the reference.
        QString note;                // Why there is no ΔE.
    };
    struct Day {
        QString title, detail; // The date, and the number of its jobs.
        QDate date;
        int first = 0, count = 0; // Its jobs in the list.
    };
    struct Context {
        const HistoryEnergyUnit *unit = nullptr;
        QString reference;   // The job folder ΔE refers to.
        double largest = 0;  // The largest |ΔE|, the full length of a bar.
        bool narrow = false; // The task under the method, in place of its column.
        QString placeholder; // Shown when no job matches.
    };
    HistoryModel(QObject *parent, QStringList titles);
    void show(QVector<Job> jobs, QVector<Day> days, const Context &context);
    void setNarrow(bool on);
    void update(const HistoryEntry &e);
    QModelIndex find(const QString &directory) const;
    bool spanned(int row) const;
    QModelIndex index(int row, int column, const QModelIndex &parent = {}) const override;
    QModelIndex parent(const QModelIndex &child) const override;
    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;

  private:
    QStringList titles;
    QVector<Job> jobs;
    QVector<Day> days;
    Context context;
    const Job *job(const QModelIndex &index) const;
};

// Custom delegate painting state pills, stacked name/formula, monospace energies, ΔE bars, and day headers.
class HistoryJobDelegate : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;
    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;
};
} // namespace mf
