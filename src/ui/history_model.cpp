// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/history_model.h"
#include "foundation/i18n.h"
#include "model/units.h"
#include "nwchem/nwchem_execution.h"
#include "nwchem/run_record.h"
#include "ui/run_progress.h"
#include "ui/theme.h"
#include <QFontDatabase>
#include <QFontMetrics>
#include <QPainter>
#include <QStyle>
#include <algorithm>
#include <cmath>

namespace mf {
namespace {
constexpr HistoryEnergyUnit unitsTable[]{{"kcal", "kcal/mol", HartreeToKcal, 2},
                                         {"kj", "kJ/mol", HartreeToKj, 2},
                                         {"ev", "eV", HartreeToEv, 4},
                                         {"hartree", "Eh", 1, 8}};

QFont scaledFont(QFont f, double factor) {
    if (f.pointSizeF() > 0)
        f.setPointSizeF(f.pointSizeF() * factor);
    else if (f.pixelSize() > 0)
        f.setPixelSize(std::max(1, qRound(f.pixelSize() * factor)));
    return f;
}

void paintPill(QPainter *p, const QRect &cell, const QString &text, const QString &kind, const QFont &font,
               const ChromeColors &c) {
    const auto colors = pillColors(kind, c);
    auto small = scaledFont(font, .88);
    small.setBold(true);
    const QFontMetrics metrics(small);
    const int w = std::min(metrics.horizontalAdvance(text) + 18, cell.width()), h = metrics.height() + 6;
    const QRectF pill(cell.left() + .5, cell.center().y() - h / 2. + .5, w - 1, h - 1);
    p->setRenderHint(QPainter::Antialiasing);
    p->setPen(colors.line == colors.background ? QPen(Qt::NoPen) : QPen(colors.line, 1));
    p->setBrush(colors.background);
    p->drawRoundedRect(pill, h / 2., h / 2.);
    p->setFont(small);
    p->setPen(colors.text);
    p->drawText(pill, Qt::AlignCenter, metrics.elidedText(text, Qt::ElideRight, w - 10));
}

QString listTime(const QDateTime &t, bool underDay) {
    const auto local = t.toLocalTime();
    return local.toString(underDay                                             ? "HH:mm"
                          : local.date().year() == QDate::currentDate().year() ? "M/d HH:mm"
                                                                               : "yyyy/M/d HH:mm");
}
} // namespace

const HistoryEnergyUnit *historyEnergyUnits(int *count) {
    if (count)
        *count = int(std::size(unitsTable));
    return unitsTable;
}

std::pair<QString, QString> historyStateLabel(const HistoryEntry &e, bool owned) {
    const auto presence = historyPresence(e, owned);
    return {historyStateName(e, owned), presence == HistoryPresence::Orphaned  ? QString("orphan")
                                        : presence == HistoryPresence::Unknown ? QString("unknown")
                                                                               : runStateKind(e.status)};
}

QStringList historyStateFilterNames() {
    return {tr("すべて"), tr("実行中"), tr("終了", "state"), tr("停止・失敗"), tr("保存のみ", "state")};
}

HistorySort historySortOf(int column) {
    switch (column) {
    case StateColumn:
        return HistorySort::State;
    case NameColumn:
        return HistorySort::Name;
    case LevelColumn:
        return HistorySort::Level;
    case TaskColumn:
        return HistorySort::Task;
    case CreatedColumn:
        return HistorySort::Created;
    case DurationColumn:
        return HistorySort::Duration;
    case EnergyColumn:
        return HistorySort::Energy;
    case DeltaColumn:
        return HistorySort::Delta;
    default:
        return HistorySort::Memo;
    }
}

QString historyHartree(double value, int digits) {
    return QString::number(value, 'f', digits).replace('-', "−");
}

QString historySignedNumber(double value, int digits) {
    const auto text = QString::number(std::abs(value), 'f', digits);
    if (text.toDouble() == 0)
        return text;
    return (value > 0 ? "+" : "−") + text;
}

QString historyLevelText(const HistoryEntry &e) {
    return e.level.isEmpty() ? QString("—") : e.level;
}

QLocale historyDateLocale() {
    return english() ? QLocale(QLocale::English, QLocale::UnitedStates)
                     : QLocale(QLocale::Japanese, QLocale::Japan);
}

QString historyDayTitle(const QDate &day) {
    if (!day.isValid())
        return tr("作成日時なし");
    const auto today = QDate::currentDate();
    const auto date = historyDateLocale().toString(
        day, day.year() == today.year() ? tr("M月d日（ddd）") : tr("yyyy年M月d日（ddd）"));
    return day == today               ? tr("今日 · %1").arg(date)
           : day == today.addDays(-1) ? tr("昨日 · %1").arg(date)
                                      : date;
}

QString historyDayAndTime(const QDateTime &t) {
    const auto local = t.toLocalTime();
    return historyDateLocale().toString(local, local.date().year() == QDate::currentDate().year()
                                                   ? tr("M月d日（ddd）HH:mm")
                                                   : tr("yyyy年M月d日（ddd）HH:mm"));
}

QString historyEnergySource(const HistoryEntry &e) {
    const auto summary = RunRecord(e.manifest).summary();
    if (!summary.energy)
        return tr("ログ末尾の最後の値");
    const auto &source = summary.energySource;
    return source == "frequency_reference" ? tr("振動数の参照構造")
           : source == "bsse_corrected"    ? tr("BSSE補正後")
                                           : tr("最後のtask");
}

QSize HistoryJobDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const {
    const int line = option.fontMetrics.height();
    const auto first = index.siblingAtColumn(StateColumn);
    const int height = first.data(HistoryGroupRole).toBool()          ? line + 14
                       : first.data(HistoryKindRole) == "placeholder" ? 4 * line
                                                                      : 2 * line + 14;
    return {QStyledItemDelegate::sizeHint(option, index).width(), height};
}

void HistoryJobDelegate::paint(QPainter *p, const QStyleOptionViewItem &option,
                               const QModelIndex &index) const {
    const ChromeColors c(option.palette);
    const auto first = index.siblingAtColumn(StateColumn);
    p->save();
    if (first.data(HistoryGroupRole).toBool()) {
        p->fillRect(option.rect, c.window);
        p->setPen(c.line);
        p->drawLine(option.rect.bottomLeft(), option.rect.bottomRight());
        auto bold = option.font;
        bold.setBold(true);
        const QRect r = option.rect.adjusted(14, 0, -14, 0);
        const auto title = index.data().toString();
        p->setFont(bold);
        p->setPen(c.text);
        p->drawText(r, Qt::AlignVCenter | Qt::AlignLeft, title);
        p->setFont(option.font);
        p->setPen(c.muted);
        p->drawText(r.adjusted(QFontMetrics(bold).horizontalAdvance(title) + 10, 0, 0, 0),
                    Qt::AlignVCenter | Qt::AlignLeft, index.data(HistoryDetailRole).toString());
        p->restore();
        return;
    }
    if (first.data(HistoryKindRole) == "placeholder") {
        p->setPen(c.muted);
        p->drawText(option.rect.adjusted(14, 0, -14, 0), Qt::AlignCenter | Qt::TextWordWrap,
                    index.data().toString());
        p->restore();
        return;
    }
    QStyleOptionViewItem base = option;
    initStyleOption(&base, index);
    base.text.clear();
    option.widget->style()->drawControl(QStyle::CE_ItemViewItem, &base, p, option.widget);
    p->setPen(c.hover);
    p->drawLine(option.rect.bottomLeft(), option.rect.bottomRight());
    const QRect r = option.rect.adjusted(index.column() == StateColumn ? 14 : 6, 0, -6, 0);
    const auto text = index.data().toString(), detail = index.data(HistoryDetailRole).toString();
    auto font = option.font;
    const auto small = scaledFont(font, .9);
    auto mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    if (font.pointSizeF() > 0)
        mono.setPointSizeF(font.pointSizeF() * .95);
    else if (font.pixelSize() > 0)
        mono.setPixelSize(std::max(1, qRound(font.pixelSize() * .95)));
    const auto elided = [&](const QFont &f, const QString &s, int width) {
        return QFontMetrics(f).elidedText(s, Qt::ElideRight, width);
    };
    switch (index.column()) {
    case StateColumn:
        if (option.state & QStyle::State_Selected)
            p->fillRect(QRect(option.rect.left(), option.rect.top(), 3, option.rect.height()), c.accent);
        paintPill(p, r, text, index.data(HistoryKindRole).toString(), font, c);
        break;
    case NameColumn: {
        font.setBold(true);
        const int line = QFontMetrics(font).height(), below = QFontMetrics(small).height();
        p->setFont(font);
        p->setPen(c.text);
        p->drawText(QRect(r.left(), r.center().y() - line, r.width(), line), Qt::AlignLeft | Qt::AlignVCenter,
                    elided(font, text, r.width()));
        p->setFont(small);
        p->setPen(c.muted);
        p->drawText(QRect(r.left(), r.center().y() + 1, r.width(), below), Qt::AlignLeft | Qt::AlignVCenter,
                    elided(small, detail, r.width()));
        break;
    }
    case EnergyColumn: {
        const int suffix = detail.isEmpty() ? 0 : QFontMetrics(small).horizontalAdvance(detail) + 5;
        p->setFont(small);
        p->setPen(c.muted);
        p->drawText(r, Qt::AlignRight | Qt::AlignVCenter, detail);
        p->setFont(mono);
        p->setPen(text == "—" ? c.muted : c.text);
        p->drawText(r.adjusted(0, 0, -suffix, 0), Qt::AlignRight | Qt::AlignVCenter, text);
        break;
    }
    case DeltaColumn: {
        const auto kind = index.data(HistoryKindRole).toString();
        if (kind != "reference" && kind != "delta") {
            p->setFont(small);
            p->setPen(c.muted);
            p->drawText(r, Qt::AlignLeft | Qt::AlignVCenter,
                        elided(small, detail.isEmpty() ? text : detail, r.width()));
            break;
        }
        auto bold = mono;
        bold.setBold(true);
        const int number = std::min(QFontMetrics(bold).horizontalAdvance("+0000.00"), r.width() / 2);
        p->setFont(bold);
        p->setPen(c.text);
        p->drawText(QRect(r.left(), r.top(), number, r.height()), Qt::AlignRight | Qt::AlignVCenter, text);
        const QRect rest(r.left() + number + 10, r.top(), r.width() - number - 10, r.height());
        if (kind == "reference") {
            paintPill(p, rest, tr("基準"), "reference", font, c);
            break;
        }
        const QRectF track(rest.left(), rest.center().y() - 4, rest.width(), 8);
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(Qt::NoPen);
        p->setBrush(c.segment);
        p->drawRoundedRect(track, 4, 4);
        if (const double fraction = index.data(HistoryBarRole).toDouble(); fraction > 0) {
            p->setBrush(c.accent);
            p->drawRoundedRect(QRectF(track.left(), track.top(), std::max(6., track.width() * fraction), 8),
                               4, 4);
        }
        break;
    }
    case DurationColumn:
        p->setPen(index.data(HistoryKindRole) == "running" ? c.accentText : text == "—" ? c.muted : c.text);
        p->drawText(r, Qt::AlignRight | Qt::AlignVCenter, text);
        break;
    case LevelColumn:
        if (!detail.isEmpty()) {
            const int line = QFontMetrics(font).height(), below = QFontMetrics(small).height();
            p->setPen(c.text);
            p->drawText(QRect(r.left(), r.center().y() - line, r.width(), line),
                        Qt::AlignLeft | Qt::AlignVCenter, elided(font, text, r.width()));
            p->setFont(small);
            p->setPen(c.muted);
            p->drawText(QRect(r.left(), r.center().y() + 1, r.width(), below),
                        Qt::AlignLeft | Qt::AlignVCenter, elided(small, detail, r.width()));
            break;
        }
        [[fallthrough]];
    default:
        p->setPen(index.column() == MemoColumn || text == "—" ? c.muted : c.text);
        p->drawText(r, Qt::AlignLeft | Qt::AlignVCenter, elided(font, text, r.width()));
    }
    p->restore();
}

HistoryModel::HistoryModel(QObject *parent, QStringList headerTitles)
    : QAbstractItemModel(parent), titles(std::move(headerTitles)) {}

void HistoryModel::show(QVector<Job> nextJobs, QVector<Day> nextDays, const Context &next) {
    beginResetModel();
    jobs = std::move(nextJobs);
    days = std::move(nextDays);
    context = next;
    endResetModel();
}

void HistoryModel::setNarrow(bool on) {
    if (context.narrow == on)
        return;
    context.narrow = on;
    const auto changed = [this](const QModelIndex &parent) {
        if (const int rows = rowCount(parent); rows > 0)
            emit dataChanged(index(0, LevelColumn, parent), index(rows - 1, LevelColumn, parent));
    };
    if (days.isEmpty())
        changed({});
    for (int day = 0; day < days.size(); ++day)
        changed(index(day, 0));
}

void HistoryModel::update(const HistoryEntry &e) {
    const auto at = find(e.directory);
    if (!at.isValid())
        return;
    jobs[days.isEmpty() ? at.row() : days[at.parent().row()].first + at.row()].entry = e;
    emit dataChanged(at, at.siblingAtColumn(HistoryColumnCount - 1));
}

QModelIndex HistoryModel::find(const QString &directory) const {
    for (int i = 0; !directory.isEmpty() && i < jobs.size(); ++i) {
        if (jobs[i].entry.directory != directory)
            continue;
        for (int day = 0; day < days.size(); ++day)
            if (i < days[day].first + days[day].count)
                return index(i - days[day].first, 0, index(day, 0));
        return index(i, 0);
    }
    return {};
}

bool HistoryModel::spanned(int row) const {
    return jobs.isEmpty() ? row == 0 : !days.isEmpty();
}

const HistoryModel::Job *HistoryModel::job(const QModelIndex &index) const {
    if (!index.isValid() || jobs.isEmpty())
        return nullptr;
    if (index.internalId() == 0)
        return days.isEmpty() ? &jobs[index.row()] : nullptr;
    return &jobs[days[int(index.internalId()) - 1].first + index.row()];
}

QModelIndex HistoryModel::index(int row, int column, const QModelIndex &parent) const {
    if (!hasIndex(row, column, parent))
        return {};
    return createIndex(row, column, parent.isValid() ? quintptr(parent.row() + 1) : quintptr(0));
}

QModelIndex HistoryModel::parent(const QModelIndex &child) const {
    if (!child.isValid() || child.internalId() == 0)
        return {};
    return createIndex(int(child.internalId()) - 1, 0, quintptr(0));
}

int HistoryModel::rowCount(const QModelIndex &parent) const {
    if (!parent.isValid())
        return jobs.isEmpty()   ? int(!context.placeholder.isEmpty())
               : days.isEmpty() ? int(jobs.size())
                                : int(days.size());
    if (parent.internalId() == 0 && parent.column() == 0 && !jobs.isEmpty() && !days.isEmpty())
        return days[parent.row()].count;
    return 0;
}

int HistoryModel::columnCount(const QModelIndex &) const {
    return HistoryColumnCount;
}

QVariant HistoryModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole || section < 0 ||
        section >= HistoryColumnCount)
        return QAbstractItemModel::headerData(section, orientation, role);
    return section == DeltaColumn && context.unit ? QString("ΔE / ") + context.unit->label : titles[section];
}

Qt::ItemFlags HistoryModel::flags(const QModelIndex &index) const {
    if (!index.isValid())
        return Qt::NoItemFlags;
    return job(index) ? Qt::ItemIsEnabled | Qt::ItemIsSelectable : Qt::ItemIsEnabled;
}

QVariant HistoryModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid())
        return {};
    const auto *j = job(index);
    if (!j) {
        if (index.column() != StateColumn)
            return {};
        if (jobs.isEmpty())
            return role == Qt::DisplayRole   ? QVariant(context.placeholder)
                   : role == HistoryKindRole ? QVariant("placeholder")
                                             : QVariant();
        const auto &day = days[index.row()];
        return role == Qt::DisplayRole     ? QVariant(day.title)
               : role == HistoryDetailRole ? QVariant(day.detail)
               : role == HistoryGroupRole  ? QVariant(true)
                                           : QVariant();
    }
    const auto &e = j->entry;
    const int column = index.column();
    if (role == HistoryDirectoryRole)
        return e.directory;
    if (role == Qt::ToolTipRole) {
        if (column == MemoColumn && !e.memo.isEmpty())
            return e.memo;
        return historyStatus(e.status, j->owned, e.orphaned) + "\n" + displayPath(e.directory) +
               (e.warnings.isEmpty() ? "" : "\n" + e.warnings.join('\n'));
    }
    const auto &unit = *context.unit;
    switch (column) {
    case StateColumn: {
        const auto [label, kind] = historyStateLabel(e, j->owned);
        return role == Qt::DisplayRole   ? QVariant(label)
               : role == HistoryKindRole ? QVariant(kind)
                                         : QVariant();
    }
    case NameColumn:
        return role == Qt::DisplayRole     ? QVariant(e.name)
               : role == HistoryDetailRole ? QVariant(e.formula.isEmpty() ? tr("組成不明") : e.formula)
                                           : QVariant();
    case LevelColumn:
        return role == Qt::DisplayRole ? QVariant(historyLevelText(e))
               : role == HistoryDetailRole && context.narrow
                   ? QVariant(e.task.isEmpty() ? QString("—") : e.task)
                   : QVariant();
    case TaskColumn:
        return role == Qt::DisplayRole ? QVariant(e.task.isEmpty() ? QString("—") : e.task) : QVariant();
    case CreatedColumn:
        return role == Qt::DisplayRole
                   ? QVariant(e.created.isValid() ? listTime(e.created, !days.isEmpty()) : QString("—"))
                   : QVariant();
    case DurationColumn:
        return role == Qt::DisplayRole   ? QVariant(e.seconds < 0 ? QString("—") : elapsedClock(e.seconds))
               : role == HistoryKindRole ? QVariant(j->owned ? "running" : "")
                                         : QVariant();
    case EnergyColumn:
        return role == Qt::DisplayRole ? QVariant(e.energy ? historyHartree(*e.energy) : QString("—"))
               : role == HistoryDetailRole
                   ? QVariant(e.energy ? historyEnergyMethod(e.energyMethod) : QString())
                   : QVariant();
    case DeltaColumn:
        if (!j->delta)
            return role == Qt::DisplayRole     ? QVariant("—")
                   : role == HistoryDetailRole ? QVariant(j->note)
                                               : QVariant();
        return role == Qt::DisplayRole   ? QVariant(historySignedNumber(*j->delta * unit.factor, unit.digits))
               : role == HistoryKindRole ? QVariant(e.directory == context.reference ? "reference" : "delta")
               : role == HistoryBarRole
                   ? QVariant(context.largest > 0 ? std::abs(*j->delta) / context.largest : 0.)
                   : QVariant();
    case MemoColumn:
        return role == Qt::DisplayRole ? QVariant(e.memo) : QVariant();
    default:
        return {};
    }
}
} // namespace mf
