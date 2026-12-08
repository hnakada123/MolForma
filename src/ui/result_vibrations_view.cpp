// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/result_vibrations_view.h"
#include "foundation/i18n.h"
#include "results/spectrum.h"
#include "ui/editor_context.h"
#include "ui/result_charts.h"
#include "ui/result_detail.h"
#include "ui/theme.h"
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace mf {
using namespace result_detail;
namespace {
// The IR intensity of a mode as a bar behind its value, relative to the strongest mode.
class IntensityDelegate : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override {
        const auto share = index.data(Qt::UserRole);
        if (share.isValid() && !(option.state & QStyle::State_Selected)) {
            const ChromeColors c(option.palette);
            const QRectF r = QRectF(option.rect).adjusted(4, option.rect.height() - 7, -4, -3);
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing);
            painter->setPen(Qt::NoPen);
            painter->setBrush(c.hover);
            painter->drawRoundedRect(r, 2, 2);
            painter->setBrush(c.accent);
            painter->drawRoundedRect(
                QRectF(r.left(), r.top(), std::max(2., r.width() * share.toDouble()), r.height()), 2, 2);
            painter->restore();
        }
        QStyledItemDelegate::paint(painter, option, index);
    }
};
} // namespace

ResultVibrationsView::ResultVibrationsView(UiServices &uiContext, QWidget *parent) : QWidget(parent) {
    auto *vl = new QVBoxLayout(this);
    modeSummary = new QLabel;
    modeSummary->setObjectName("resultsModeSummary");
    modeSummary->setWordWrap(true);
    vl->addWidget(modeSummary);
    auto *irRow = new QHBoxLayout;
    vl->addLayout(irRow);
    auto *irTitle = new QLabel(tr("IRスペクトル（棒をクリックするとそのモードを表示）"));
    irRow->addWidget(irTitle, 1);
    irWidth = new QDoubleSpinBox;
    irWidth->setObjectName("resultsIrWidth");
    irWidth->setRange(1, 200);
    irWidth->setValue(20);
    irWidth->setPrefix(tr("半値全幅 "));
    irWidth->setSuffix(" cm⁻¹");
    irRow->addWidget(irWidth);
    irSpectrum = new ChartView;
    irSpectrum->setObjectName("resultsIrSpectrum");
    irSpectrum->setReversedX(true);
    irSpectrum->setCursor(Qt::PointingHandCursor);
    vl->addWidget(irSpectrum, 1);
    modes = table({tr("振動数 / cm⁻¹"), tr("IR強度 / km mol⁻¹"), tr("種類")}, "resultsModes");
    modes->setItemDelegateForColumn(1, new IntensityDelegate(modes));
    vl->addWidget(modes, 1);
    showRigid = new QCheckBox(tr("並進・回転のモードも表示"));
    showRigid->setObjectName("resultsShowRigid");
    showRigid->setToolTip(tr("振動数がほぼ0の並進・回転（3N−6個以外）は既定で一覧から省きます。"));
    vl->addWidget(showRigid);
    connect(showRigid, &QCheckBox::toggled, this, [this](bool on) {
        for (int i = 0; i < modes->rowCount(); ++i)
            modes->setRowHidden(i, !on && modeKinds.value(i) == ResultModeKind::Rigid);
    });
    auto *modeHint = new QLabel(tr(
        "モードを選ぶと3Dビューに基準構造を表示し、下の操作で再生・書き出しできます。負の振動数は虚振動です。"
        "振幅は表示用に規格化した最大変位で、アニメーションの速さは実際の振動数を表しません。振動数の絶対値が"
        "最も小さい3N−6個以外（直線分子は3N−5個以外）を並進・回転とみなし、IRスペクトル（ローレンツ関数で表示"
        "用に広げた曲線）から除きます。"));
    modeHint->setWordWrap(true);
    vl->addWidget(modeHint);
    connect(irWidth, &QDoubleSpinBox::valueChanged, this, &ResultVibrationsView::widthChanged);
    connect(irSpectrum, &ChartView::stickClicked, this, [this](int series, int index) {
        if (series == 1 && index >= 0 && index < irModes.size())
            emit modeActivated(irModes[index]);
    });
    connect(modes, &QTableWidget::currentCellChanged, this,
            [this](int row) { emit modeCurrentChanged(row); });
    connect(modes, &QTableWidget::cellClicked, this, [this](int row) { emit modeActivated(row); });
    setFigureExport(irSpectrum, uiContext, this);
}

void ResultVibrationsView::setResult(const ResultData &data, const QPalette &pal, int selectedMode) {
    const QSignalBlocker guard(modes);
    modes->setRowCount(data.modes.size());
    modeKinds = resultModeKinds(data);
    const auto counts = resultModeCounts(modeKinds);
    double strongest = 0;
    for (int i = 0; i < data.modes.size(); ++i)
        if (modeKinds[i] != ResultModeKind::Rigid && std::isfinite(data.modes[i].intensity))
            strongest = std::max(strongest, data.modes[i].intensity);
    for (int i = 0; i < data.modes.size(); ++i) {
        const auto &m = data.modes[i];
        const bool rigid = modeKinds[i] == ResultModeKind::Rigid;
        row(modes, i,
            {real(m.frequency), rigid ? QString("—") : real(m.intensity),
             rigid                         ? tr("並進・回転")
             : imaginaryMode(modeKinds[i]) ? tr("虚振動")
                                           : tr("振動", "mode type")});
        if (!rigid && strongest > 0 && std::isfinite(m.intensity))
            modes->item(i, 1)->setData(Qt::UserRole, std::clamp(m.intensity / strongest, 0., 1.));
        if (modeKinds[i] == ResultModeKind::SignificantImaginary)
            modes->item(i, 2)->setForeground(errorColor(pal));
        modes->setRowHidden(i, rigid && !showRigid->isChecked());
    }
    modes->clearSelection();
    modes->setCurrentCell(-1, -1);
    QStringList parts{tr("振動 %n", nullptr, counts.vibrations), resultImaginaryText(counts)};
    if (!data.thermochemistry.isEmpty())
        parts << tr("ゼロ点補正 %1 kcal/mol").arg(fixed(data.thermochemistry.first().zpeKcal.value_or(0), 3));
    if (counts.rigid)
        parts << tr("並進・回転 %1").arg(counts.rigid);
    modeSummary->setText(parts.join(" · "));
    refreshSpectrum(data, selectedMode);
}

void ResultVibrationsView::refreshSpectrum(const ResultData &data, int selectedMode) {
    irModes.clear();
    try {
        double top = 0;
        for (int i = 0; i < data.modes.size(); ++i)
            if (modeKinds.value(i) != ResultModeKind::Rigid && std::isfinite(data.modes[i].intensity))
                top = std::max(top, data.modes[i].frequency);
        const auto values = calculateSpectrum(
            data, {{"kind", "ir"}, {"width", irWidth->value()}, {"minimum", 0.}, {"maximum", top + 200}});
        for (const auto &peak : values.peaks)
            irModes << peak.toObject()["mode"].toInt();
        irSpectrum->setToolTip({});
        irSpectrum->setReversedX(true);
        irSpectrum->setChart(tr("IRスペクトル（表示用）"), tr("波数 / cm⁻¹"), tr("IR強度 / km mol⁻¹"),
                             {{tr("広がり"), values.curve, ChartTone::Muted},
                              {tr("各モード"), values.sticks, ChartTone::Text, true}});
        irSpectrum->setSelectedStick(1, irModes.indexOf(selectedMode));
    } catch (const std::exception &e) {
        irSpectrum->clear();
        irSpectrum->setToolTip(QString::fromUtf8(e.what()));
    }
}

void ResultVibrationsView::setSelectedMode(int mode, bool syncTable) {
    if (syncTable) {
        const QSignalBlocker modeGuard(modes);
        if (modes->currentRow() != mode) {
            if (mode < 0)
                modes->clearSelection();
            modes->setCurrentCell(mode, mode < 0 ? -1 : 0);
        }
    }
    irSpectrum->setSelectedStick(1, irModes.indexOf(mode));
}
} // namespace mf
