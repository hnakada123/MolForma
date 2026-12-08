// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/result_orbitals_view.h"
#include "foundation/i18n.h"
#include "results/molden_orbitals.h"
#include "ui/result_charts.h"
#include "ui/result_detail.h"
#include <QComboBox>
#include <QFileInfo>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QPushButton>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

namespace mf {
using namespace result_detail;

QString orbitalNumberText(const ResultData &data, int index) {
    if (index < 0 || index >= data.orbitals.size())
        return {};
    if (data.orbitals[index].number > 0)
        return QString::number(data.orbitals[index].number);
    const auto &spin = data.orbitals[index].spin;
    int last = 0;
    for (int i = 0; i <= index; ++i)
        if (data.orbitals[i].spin == spin)
            last = data.orbitals[i].number > 0 ? data.orbitals[i].number : last + 1;
    return QString::number(last);
}

ResultOrbitalsView::ResultOrbitalsView(QWidget *parent) : QWidget(parent) {
    auto *ol = new QVBoxLayout(this);
    auto *sourceRow = new QHBoxLayout;
    orbitalSource = new QLabel;
    orbitalSource->setObjectName("resultsOrbitalSource");
    orbitalSource->setWordWrap(true);
    orbitalSource->setTextFormat(Qt::PlainText);
    sourceRow->addWidget(orbitalSource, 1);
    openMolden = new QPushButton(tr("形を表示"));
    openMolden->setObjectName("resultsOpenMolden");
    openMolden->hide();
    sourceRow->addWidget(openMolden, 0, Qt::AlignTop);
    ol->addLayout(sourceRow);
    auto *orbitalViews = new QHBoxLayout;
    levels = new OrbitalLevels;
    levels->setObjectName("resultsOrbitalLevels");
    orbitalViews->addWidget(levels);
    orbitals = table({tr("番号"), tr("軌道", "orbital table column"), tr("対称性"), tr("スピン"),
                      tr("エネルギー / Eh"), tr("占有数")},
                     "resultsOrbitals");
    orbitals->verticalHeader()->hide();
    orbitalViews->addWidget(orbitals, 1);
    ol->addLayout(orbitalViews, 1);
    orbitalOptions = new QGroupBox(tr("等値面の設定"));
    auto *optionGrid = new QGridLayout(orbitalOptions);
    optionGrid->setVerticalSpacing(3);
    orbitalIso = new QLineEdit("0.03");
    orbitalIso->setObjectName("resultsOrbitalIso");
    orbitalGrid = new QSpinBox;
    orbitalGrid->setObjectName("resultsOrbitalGrid");
    orbitalGrid->setRange(16, 100);
    orbitalGrid->setValue(40);
    orbitalGrid->setToolTip(tr("最も長い辺の分割数です。格子間隔は全軸で同じです。"));
    orbitalNorm = new QComboBox;
    orbitalNorm->setObjectName("resultsOrbitalNorm");
    orbitalNorm->addItem(tr("自動判定"), "auto");
    orbitalNorm->addItem(tr("標準MOLDEN（NWChemのNONE / JANPA）"), "standard");
    orbitalNorm->addItem(tr("NWChem（正規化因子を含む係数）"), "nwchem");
    const QList<std::pair<QString, QWidget *>> optionFields{{tr("等値 / bohr⁻³ᐟ²（±）"), orbitalIso},
                                                            {tr("格子分割数（最長辺）"), orbitalGrid},
                                                            {tr("基底係数の正規化"), orbitalNorm}};
    for (int i = 0; i < optionFields.size(); ++i) {
        auto *label = new QLabel(optionFields[i].first);
        label->setBuddy(optionFields[i].second);
        optionGrid->addWidget(label, 0, i);
        optionGrid->addWidget(optionFields[i].second, 1, i);
        optionGrid->setColumnStretch(i, i == 2 ? 2 : 1);
    }
    ol->addWidget(orbitalOptions);
    orbitalStatus = new QLabel;
    orbitalStatus->setObjectName("resultsOrbitalStatus");
    orbitalStatus->setTextFormat(Qt::PlainText);
    orbitalStatus->setWordWrap(true);
    ol->addWidget(orbitalStatus);

    connect(openMolden, &QPushButton::clicked, this,
            [this] { emit openMoldenRequested(orbitals->currentRow()); });
    connect(orbitals, &QTableWidget::cellDoubleClicked, this, [this](int row) {
        if (format == "NWChem" && hasJobMolden)
            emit openMoldenRequested(row);
    });
    connect(orbitals, &QTableWidget::currentCellChanged, this, [this](int row, int, int previousRow, int) {
        if (format != "MOLDEN")
            levels->setSelected(row);
        if (row != previousRow)
            emit orbitalRequested(row);
        emit selectionChanged();
    });
    connect(levels, &OrbitalLevels::orbitalClicked, this, [this](int index) {
        if (index == orbitals->currentRow() && format == "MOLDEN" && index != selectedOrbital)
            emit orbitalRequested(index);
        else
            orbitals->setCurrentCell(index, 0);
    });
    connect(orbitalIso, &QLineEdit::editingFinished, this, &ResultOrbitalsView::optionsChanged);
    connect(orbitalGrid, &QSpinBox::editingFinished, this, &ResultOrbitalsView::optionsChanged);
    connect(orbitalNorm, &QComboBox::currentIndexChanged, this, &ResultOrbitalsView::optionsChanged);
}

void ResultOrbitalsView::setResult(const ResultData &data, const QString &molden, bool orbitalOnly) {
    format = data.format;
    hasJobMolden = !molden.isEmpty();
    selectedOrbital = data.selectedOrbital;
    {
        const QSignalBlocker guard(orbitals);
        if (!orbitalOnly) {
            orbitals->setRowCount(data.orbitals.size());
            QMap<QString, int> indices;
            QMap<QString, int> homos, lumos;
            for (const auto &spin : {QString("Alpha"), QString("Beta")}) {
                homos[spin] = frontierOrbital(data.orbitals, spin);
                lumos[spin] = frontierOrbital(data.orbitals, spin, true);
            }
            for (int i = 0; i < data.orbitals.size(); ++i) {
                const auto &o = data.orbitals[i];
                const QString frontier = i == homos[o.spin]   ? "HOMO"
                                         : i == lumos[o.spin] ? "LUMO"
                                                              : QString();
                const int number = o.number > 0 ? o.number : indices[o.spin] + 1;
                indices[o.spin] = number;
                row(orbitals, i,
                    {QString::number(number), frontier, o.symmetry, o.spin, fixed(o.energy, 6),
                     real(o.occupation)});
            }
            levels->setOrbitals(data.orbitals, data.selectedOrbital);
            QSet<QString> symmetries, spins;
            for (const auto &o : data.orbitals) {
                symmetries << o.symmetry.trimmed().toLower();
                spins << o.spin;
            }
            orbitals->setColumnHidden(2, symmetries.size() <= 1);
            orbitals->setColumnHidden(3, spins.size() <= 1);
        } else {
            levels->setSelected(data.selectedOrbital);
        }
        orbitals->clearSelection();
        orbitals->setCurrentCell(data.selectedOrbital, 0);
        if (data.selectedOrbital >= 0)
            orbitals->scrollToItem(orbitals->item(data.selectedOrbital, 0));
    }
    {
        const QSignalBlocker isoGuard(orbitalIso), gridGuard(orbitalGrid), normGuard(orbitalNorm);
        orbitalIso->setText(real(data.isovalue));
        orbitalGrid->setValue(data.orbitalDivisions);
        orbitalNorm->setCurrentIndex(orbitalNorm->findData(data.normalizationRequest));
    }
    openMolden->setVisible(!molden.isEmpty());
    openMolden->setText(tr("形を表示: %1").arg(molden));
    openMolden->setToolTip(
        tr("選択中の軌道（未選択ならHOMO）を、同じジョブの %1 から表示します。").arg(molden));
    orbitalSource->setText(
        data.format == "NWChem" && !data.orbitals.isEmpty()
            ? (molden.isEmpty()
                   ? tr("ログの軌道エネルギーです。軌道の形を表示するには、「2 計算条件」で"
                        "「計算後に分子軌道をMOLDENファイルに出力」をオンにして計算してください。")
                   : tr("ログの軌道エネルギーです。行をダブルクリックするか「形を表示」で、"
                        "同じジョブの %1 からその軌道の形を表示します。")
                         .arg(molden))
        : data.format == "MOLDEN" ? tr("エネルギーと形: %1").arg(QFileInfo(data.source).fileName())
                                  : QString());
    orbitalSource->setVisible(!orbitalSource->text().isEmpty());
    orbitalOptions->setVisible(data.format == "MOLDEN");
}

void ResultOrbitalsView::updateState(const ResultData &data, bool ready, bool loading, int orbitalLoad) {
    const bool orbitalReady = ready && data.format == "MOLDEN" && data.orbitalBasis;
    orbitalIso->setEnabled(orbitalReady);
    orbitalGrid->setEnabled(orbitalReady);
    orbitalNorm->setEnabled(orbitalReady);
    const bool validOrbital = data.selectedOrbital >= 0 && data.selectedOrbital < data.orbitals.size();
    const bool rendering = loading && orbitalLoad >= 0 && orbitalLoad < data.orbitals.size();
    orbitalStatus->setText(
        data.format == "NWChem" && !data.orbitals.isEmpty()
            ? tr("番号はNWChemの軌道番号です（ログに一部の軌道しかなくてもMOLDENと同じ番号）。")
        : data.format != "MOLDEN" ? tr("MOLDENファイルを開くと分子軌道を表示します。")
        : rendering ? tr("読込中: %1 %2番 / 等値 ±%3\n準位図か一覧で軌道を選ぶと表示を切り替えます。赤: 正 / "
                         "青: 負。")
                          .arg(data.orbitals[orbitalLoad].spin, orbitalNumberText(data, orbitalLoad),
                               orbitalIso->text())
        : !data.orbitalError.isEmpty() ? data.orbitalError
        : validOrbital
            ? tr("表示中: %1 %2番 / 等値 ±%3 / 正規化: "
                 "%4\n準位図か一覧で軌道を選ぶと表示を切り替えます。赤: 正 / 青: 負。")
                  .arg(data.orbitals[data.selectedOrbital].spin,
                       orbitalNumberText(data, data.selectedOrbital), real(data.isovalue),
                       data.orbitalNormalization == "nwchem" ? QString("NWChem") : tr("標準MOLDEN"))
            : tr("このファイルには表示可能な分子軌道がありません。"));
}

int ResultOrbitalsView::currentRow() const {
    return orbitals->currentRow();
}

void ResultOrbitalsView::selectRow(int index) {
    orbitals->selectRow(index);
}

void ResultOrbitalsView::selectCell(int index) {
    orbitals->setCurrentCell(index, 0);
}

QString ResultOrbitalsView::isovalueText() const {
    return orbitalIso->text();
}

double ResultOrbitalsView::isovalue(bool *ok) const {
    return orbitalIso->text().toDouble(ok);
}

int ResultOrbitalsView::gridDivisions() const {
    return orbitalGrid->value();
}

QString ResultOrbitalsView::normalization() const {
    return orbitalNorm->currentData().toString();
}
} // namespace mf
