// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/result_surface_view.h"
#include "foundation/i18n.h"
#include "ui/chrome_layouts.h"
#include "ui/result_detail.h"
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSlider>
#include <cmath>

namespace mf {
using namespace result_detail;

ResultSurfaceView::ResultSurfaceView(QWidget *parent) : QWidget(parent) {
    auto *sf = new FormLayout(this);
    isovalueEdit = new QLineEdit("0.03");
    isovalueEdit->setObjectName("resultsIsovalue");
    sf->addRow(tr("等値（ファイルの単位）"), isovalueEdit);
    dataset = new QComboBox;
    dataset->setObjectName("resultsDataset");
    sf->addRow(tr("CUBEデータ"), dataset);
    applyIso = new QPushButton(tr("等値面を再生成"));
    applyIso->setObjectName("resultsApplyIso");
    sf->addRow(applyIso);
    combineCube = new QPushButton(tr("CUBEの差・和を作る…"));
    combineCube->setObjectName("resultsCombineCubes");
    combineCube->setToolTip(tr("表示中のCUBEと同じ格子のCUBEを係数付きで足し合わせ（ρ(AB) − ρ(A) − ρ(B) "
                               "などの差電子密度）、新しいCUBEとして保存して表示します。"));
    sf->addRow(combineCube);
    positive = new QCheckBox(tr("正の面（赤）"));
    negative = new QCheckBox(tr("負の面（青）"));
    positive->setChecked(true);
    negative->setChecked(true);
    sf->addRow(positive);
    sf->addRow(negative);
    opacity = new QSlider(Qt::Horizontal);
    opacity->setRange(20, 255);
    opacity->setValue(150);
    sf->addRow(tr("不透明度"), opacity);
    auto *surfaceHint = new QLabel(tr("CUBEとMOLDEN軌道の正負・不透明度を変更できます。CUBEの値の意味は生成"
                                      "条件で確認してください。MOLDENの軌道と等値は「軌道」で選択します。"));
    surfaceHint->setWordWrap(true);
    sf->addRow(surfaceHint);

    connect(combineCube, &QPushButton::clicked, this, &ResultSurfaceView::combineCubesRequested);
    connect(applyIso, &QPushButton::clicked, this, [this] {
        bool ok = false;
        const double n = isovalueEdit->text().toDouble(&ok);
        if (!ok || !std::isfinite(n) || n <= 0 || n > 1e6) {
            emit errorOccurred(tr("等値は0より大きい有限の数で指定してください。"));
            return;
        }
        emit applyIsoRequested(n, dataset->currentIndex());
    });
    const auto emitStyle = [this] {
        emit surfaceStyleChanged(positive->isChecked(), negative->isChecked(), opacity->value());
    };
    connect(positive, &QCheckBox::toggled, this, emitStyle);
    connect(negative, &QCheckBox::toggled, this, emitStyle);
    connect(opacity, &QSlider::valueChanged, this, emitStyle);
}

void ResultSurfaceView::setResult(const ResultData &data) {
    dataset->clear();
    for (int n : data.datasets)
        dataset->addItem(QString::number(n));
    dataset->setCurrentIndex(data.dataset);
    isovalueEdit->setText(real(data.isovalue));
}

void ResultSurfaceView::setCubeControlsEnabled(bool enabled) {
    applyIso->setEnabled(enabled);
    combineCube->setEnabled(enabled);
    dataset->setEnabled(enabled);
}

double ResultSurfaceView::isovalue(bool *ok) const {
    return isovalueEdit->text().toDouble(ok);
}
} // namespace mf
