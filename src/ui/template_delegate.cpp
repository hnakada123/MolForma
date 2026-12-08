// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/template_delegate.h"
#include "editing/library.h"
#include "foundation/i18n.h"
#include "model/document.h"
#include "ui/theme.h"
#include <QApplication>
#include <QCryptographicHash>
#include <QFontMetrics>
#include <QListView>
#include <QPainter>
#include <QSet>
#include <QWidget>
#include <algorithm>

namespace mf {
namespace {
const QSize thumbnailSize(60, 44);
constexpr int minimumTile = 70;

bool fullWidth(const QModelIndex &index) {
    if (index.data(TemplateDelegate::HeadingRole).toBool() ||
        !index.data(TemplateDelegate::ElementRole).toString().isEmpty())
        return index.data(TemplateDelegate::HeadingRole).toBool();
    const auto v = index.data(TemplateDelegate::TemplateRole);
    return !v.isValid() || v.value<Template>().isEmpty();
}
// The width a row of tiles may use: the list's viewport less the spacing at both ends, and less
// the room QListView keeps for a vertical scroll bar when it wraps items into rows.
int rowWidth(const QStyleOptionViewItem &option) {
    const auto *view = qobject_cast<const QListView *>(option.widget);
    if (!view)
        return 228;
    const int bar = view->style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, view);
    return std::max(minimumTile, view->viewport()->width() - 2 * view->spacing() - bar - 3);
}
QFont smaller(QFont font, double factor) {
    if (font.pointSizeF() > 0)
        font.setPointSizeF(font.pointSizeF() * factor);
    else
        font.setPixelSize(std::max(1, qRound(font.pixelSize() * factor)));
    return font;
}

QIcon elementThumbnail(const Element &e, const QFont &font, qreal ratio) {
    QPixmap pixmap(qRound(thumbnailSize.width() * ratio), qRound(thumbnailSize.height() * ratio));
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF tile(10, 3, 40, 38);
    const auto color = toColor(e.color);
    painter.setPen(QPen(color.lightness() > 225 ? QColor("#cbd5e1") : color.darker(125), 1));
    painter.setBrush(color);
    painter.drawRoundedRect(tile, 8, 8);
    QFont symbolFont(font);
    symbolFont.setPixelSize(20);
    symbolFont.setWeight(QFont::DemiBold);
    painter.setFont(symbolFont);
    painter.setPen(color.lightness() < 135 ? QColor(Qt::white) : QColor("#1e293b"));
    painter.drawText(tile, Qt::AlignCenter, e.symbol);
    painter.end();
    return QIcon(pixmap);
}

QByteArray templateIconKey(const Template &t, qreal ratio) {
    if (!t.isCustom())
        return t.id.toUtf8() + '/' + QByteArray::number(ratio);
    // Include contents so reloading a custom part with the same ID updates its icon.
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const auto feed = [&](const auto &value) {
        hash.addData(QByteArrayView(reinterpret_cast<const char *>(&value), sizeof(value)));
    };
    const auto idBytes = t.id.toUtf8();
    hash.addData(idBytes);
    const qint32 na = int(t.atoms.size()), nb = int(t.bonds.size()), nc = int(t.connections.size());
    feed(na);
    feed(nb);
    feed(nc);
    for (const auto &a : t.atoms) {
        const auto el = a.element.toUtf8();
        const qint32 len = int(el.size());
        feed(len);
        hash.addData(el);
        const double coords[3] = {a.position.x(), a.position.y(), a.position.z()};
        feed(coords);
    }
    for (const auto &b : t.bonds) {
        const qint32 ends[2] = {b.a, b.b};
        feed(ends);
    }
    for (int c : t.connections) {
        const qint32 idx = c;
        feed(idx);
    }
    return "custom/" + hash.result().toHex() + '/' + QByteArray::number(ratio);
}

QIcon thumbnail(const Template &t, qreal ratio) {
    QPixmap pixmap(qRound(thumbnailSize.width() * ratio), qRound(thumbnailSize.height() * ratio));
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    if (t.atoms.isEmpty())
        return QIcon(pixmap);
    // Pick the two most informative coordinate axes when the template lies in an XZ or YZ plane.
    double lo[3] = {t.atoms.first().position.x(), t.atoms.first().position.y(), t.atoms.first().position.z()};
    double hi[3] = {lo[0], lo[1], lo[2]};
    for (const auto &a : t.atoms) {
        for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], a.position[k]);
            hi[k] = std::max(hi[k], a.position[k]);
        }
    }
    const double span[3] = {hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]};
    int axisA = 0, axisB = 1;
    if (span[2] > 1e-3 && std::min(span[0], span[1]) < 0.25 * span[2]) {
        if (span[0] < span[1]) {
            axisA = 1;
            axisB = 2;
        } else {
            axisA = 0;
            axisB = 2;
        }
    }
    QVector<QPointF> points;
    points.reserve(t.atoms.size());
    QPointF center;
    for (const auto &a : t.atoms) {
        const QPointF point(a.position[axisA], a.position[axisB]);
        points << point;
        center += point;
    }
    center /= points.size();
    const qreal scale = 35. / std::max({span[axisA], span[axisB], 1.});
    for (auto &point : points)
        point = (point - center) * scale + QPointF(30, 22);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(QColor("#94a3b8"), 1));
    for (const auto &bond : t.bonds)
        if (bond.a >= 0 && bond.a < points.size() && bond.b >= 0 && bond.b < points.size())
            painter.drawLine(points[bond.a], points[bond.b]);
    QSet<int> connections(t.connections.begin(), t.connections.end());
    for (int i = 0; i < t.atoms.size(); ++i) {
        if (t.atoms[i].element == "H")
            continue;
        painter.setBrush(QColor(connections.contains(i) ? "#16a34a" : "#475569"));
        painter.drawEllipse(points[i], 3, 3);
    }
    painter.end();
    return QIcon(pixmap);
}
} // namespace

TemplateDelegate::TemplateDelegate(QObject *parent) : QStyledItemDelegate(parent), icons(512) {}

void TemplateDelegate::initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const {
    QStyledItemDelegate::initStyleOption(option, index);
    const qreal ratio = option->widget ? option->widget->devicePixelRatioF() : 1.;
    const auto symbol = index.data(ElementRole).toString();
    if (!symbol.isEmpty()) {
        const auto key = "element/" + symbol.toUtf8() + '/' + option->font.toString().toUtf8() + '/' +
                         QByteArray::number(ratio);
        auto *icon = icons.object(key);
        if (!icon) {
            icon = new QIcon(elementThumbnail(element(symbol), option->font, ratio));
            icons.insert(key, icon);
        }
        option->icon = *icon;
        option->decorationSize = thumbnailSize;
        option->features |= QStyleOptionViewItem::HasDecoration;
        return;
    }
    const auto t = index.data(TemplateRole).value<Template>();
    if (t.isEmpty())
        return;
    const auto key = templateIconKey(t, ratio);
    auto *icon = icons.object(key);
    if (!icon) {
        icon = new QIcon(thumbnail(t, ratio));
        icons.insert(key, icon);
    }
    option->icon = *icon;
    option->decorationSize = thumbnailSize;
    option->features |= QStyleOptionViewItem::HasDecoration;
}

void TemplateDelegate::paintTile(QPainter *painter, const QStyleOptionViewItem &option,
                                 const QModelIndex &index) const {
    QStyleOptionViewItem styled(option);
    initStyleOption(&styled, index);
    const ChromeColors colors(styled.palette);
    const bool selected = styled.state & QStyle::State_Selected,
               hovered = styled.state & QStyle::State_MouseOver;
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(QPen(selected ? colors.accent : colors.line, selected ? 1.5 : 1));
    painter->setBrush(selected ? colors.tint : hovered ? colors.hover : colors.base);
    painter->drawRoundedRect(QRectF(styled.rect).adjusted(.75, .75, -.75, -.75), 7, 7);
    const QRect icon(styled.rect.center().x() - thumbnailSize.width() / 2, styled.rect.top() + 5,
                     thumbnailSize.width(), thumbnailSize.height());
    styled.icon.paint(painter, icon);
    // The name in up to two lines under the thumbnail, shortened with "…" when longer.
    QFont font = smaller(styled.font, .9);
    const QRect text(styled.rect.left() + 4, icon.bottom() + 3, styled.rect.width() - 8,
                     2 * QFontMetrics(font).height());
    int flags = Qt::AlignHCenter | Qt::AlignTop | Qt::TextWrapAnywhere;
    auto name = index.data().toString();
    // English names break between words; a word wider than the tile gets a smaller font first.
    if (english()) {
        const auto words = name.split(' ', Qt::SkipEmptyParts);
        const auto fits = [&](const QFont &f) {
            return std::ranges::all_of(words, [&](const QString &w) {
                return QFontMetrics(f).horizontalAdvance(w) <= text.width();
            });
        };
        for (double factor = .85; !fits(font) && factor > .7; factor -= .05)
            font = smaller(styled.font, factor);
        if (fits(font))
            flags = Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap;
    }
    const QFontMetrics metrics(font);
    while (name.size() > 1 && metrics.boundingRect(text, flags, name).height() > text.height())
        name = name.left(name.size() - 2) + "…";
    painter->setFont(font);
    painter->setPen(selected ? colors.accentText : colors.text);
    painter->drawText(text, flags, name);
    painter->restore();
}

void TemplateDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option,
                             const QModelIndex &index) const {
    if (tiles && !fullWidth(index)) {
        paintTile(painter, option, index);
        return;
    }
    if (index.data(HeadingRole).toBool()) {
        // A bold group title over a thin rule.
        painter->save();
        QFont font(option.font);
        font.setBold(true);
        painter->setFont(font);
        painter->setPen(option.palette.color(QPalette::Active, QPalette::Text)); // Not greyed out.
        const auto text = option.rect.adjusted(6, 4, -4, -2);
        painter->drawText(
            text, Qt::AlignLeft | Qt::AlignBottom,
            QFontMetrics(font).elidedText(index.data().toString(), Qt::ElideRight, text.width()));
        painter->setPen(option.palette.color(QPalette::Mid));
        painter->drawLine(option.rect.bottomLeft() + QPoint(4, 0), option.rect.bottomRight() - QPoint(4, 0));
        painter->restore();
        return;
    }
    const auto symbol = index.data(ElementRole).toString();
    if (symbol.isEmpty()) {
        QStyledItemDelegate::paint(painter, option, index);
        return;
    }
    QStyleOptionViewItem styled(option);
    initStyleOption(&styled, index);
    const auto *style = styled.widget ? styled.widget->style() : QApplication::style();
    const auto textRect =
        style->subElementRect(QStyle::SE_ItemViewItemText, &styled, styled.widget).adjusted(2, 0, -4, 0);
    styled.text.clear();
    style->drawControl(QStyle::CE_ItemViewItem, &styled, painter, styled.widget);
    const auto &e = element(symbol);
    auto detail = index.data(ElementDetailRole).toString();
    if (detail.isEmpty())
        detail = tr("原子番号 %1").arg(e.number);
    const QFont detailFont = smaller(styled.font, .8);
    const QFontMetrics detailMetrics(detailFont);
    const int height = styled.fontMetrics.height() + detailMetrics.height() + 2;
    const int top = textRect.top() + (textRect.height() - height) / 2;
    const bool selected = styled.state & QStyle::State_Selected;
    const auto group = !(styled.state & QStyle::State_Enabled) ? QPalette::Disabled
                       : styled.state & QStyle::State_Active   ? QPalette::Active
                                                               : QPalette::Inactive;
    painter->save();
    painter->setClipRect(textRect);
    painter->setFont(styled.font);
    painter->setPen(styled.palette.color(group, selected ? QPalette::HighlightedText : QPalette::Text));
    painter->drawText(QRect(textRect.left(), top, textRect.width(), styled.fontMetrics.height()),
                      Qt::AlignLeft | Qt::AlignVCenter,
                      styled.fontMetrics.elidedText(e.name(), Qt::ElideRight, textRect.width()));
    painter->setFont(detailFont);
    painter->setPen(
        styled.palette.color(group, selected ? QPalette::HighlightedText : QPalette::PlaceholderText));
    painter->drawText(QRect(textRect.left(), top + styled.fontMetrics.height() + 2, textRect.width(),
                            detailMetrics.height()),
                      Qt::AlignLeft | Qt::AlignVCenter,
                      detailMetrics.elidedText(detail, Qt::ElideRight, textRect.width()));
    painter->restore();
}

QSize TemplateDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const {
    if (tiles) {
        const int width = rowWidth(option);
        if (index.data(HeadingRole).toBool())
            return {width, option.fontMetrics.height() + 12};
        if (fullWidth(index))
            return {width, std::max(40, option.fontMetrics.height() + 12)};
        const auto *view = qobject_cast<const QListView *>(option.widget);
        const int spacing = view ? view->spacing() : 0;
        const int columns = std::max(1, (width + spacing) / (minimumTile + spacing));
        return {(width - (columns - 1) * spacing) / columns,
                5 + thumbnailSize.height() + 3 + 2 * QFontMetrics(smaller(option.font, .9)).height() + 6};
    }
    if (index.data(HeadingRole).toBool())
        return {220, option.fontMetrics.height() + 10};
    if (!index.data(ElementRole).toString().isEmpty())
        return {220, std::max(48, 2 * option.fontMetrics.height() + 8)};
    // Parts and the other rows (such as "SMILES … から3Dで作成") share the thumbnail height.
    return {220, std::max(48, option.fontMetrics.height() + 8)};
}
} // namespace mf
