// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/result_properties_view.h"
#include "foundation/i18n.h"
#include "model/units.h"
#include "results/result_path.h"
#include "results/result_properties.h"
#include "ui/result_detail.h"
#include <QtWidgets>
#include <algorithm>
#include <cmath>

namespace mf {
using namespace result_detail;
namespace {
QString solvationText(const std::optional<ResultSolvation> &s) {
    if (!s)
        return {};
    QStringList lines;
    if (s->smdDg)
        lines << tr("SMD溶媒和自由エネルギー（1 M基準）: %1 kcal/mol、溶液中の全自由エネルギー %2 Eh")
                     .arg(fixed(*s->smdDg * HartreeToKcal, 2), real(s->smdTotal.value_or(0)));
    else if (s->gas && s->solution)
        lines << tr("COSMO溶媒和エネルギー（静電項、溶液 − 気相）: %1 kcal/mol")
                     .arg(fixed((*s->solution - *s->gas) * HartreeToKcal, 2));
    return lines.join('\n');
}
} // namespace
QString resultPropertyLines(const ResultData &data) {
    QString text;
    if (data.bsse) {
        const auto &b = *data.bsse;
        text += tr("BSSE（counterpoise）補正: %1 kcal/mol、補正後 %2 Eh（補正前 %3 Eh）\n")
                    .arg(fixed(b.error * HartreeToKcal, 3), real(b.corrected), real(b.supermolecular));
        if (b.interaction)
            text += tr("相互作用エネルギー（単量体の和との差）: 補正後 %1 kcal/mol（補正前 %2 kcal/mol）\n")
                        .arg(fixed(*b.interaction * HartreeToKcal, 3),
                             fixed(b.interactionUncorrected.value_or(0) * HartreeToKcal, 3));
    }
    if (const auto s = solvationText(data.solvation); !s.isEmpty())
        text += s + '\n';
    if (data.polarizability) {
        const auto &p = *data.polarizability;
        constexpr double BohrCubed = BohrToAngstrom * BohrToAngstrom * BohrToAngstrom;
        text += tr("静的分極率: 等方 %1 a.u.（%2 Å³）、異方性 %3 a.u.\n")
                    .arg(fixed(p.isotropic, 4), fixed(p.isotropic * BohrCubed, 4),
                         fixed(p.anisotropy.value_or(0), 4));
    }
    if (!data.scan.isEmpty())
        text += tr("座標スキャン: %n点（「経路・スキャン」に表示）\n", nullptr, int(data.scan.size()));
    if (data.neb) {
        const auto &neb = *data.neb;
        const auto path = resultPath(data, ResultPathKind::Neb);
        text +=
            tr("NEB: 像 %n個、ステップ %1%2（「経路・スキャン」に表示）\n", nullptr, int(path.points.size()))
                .arg(neb.iteration)
                .arg(!neb.converged   ? QString()
                     : *neb.converged ? tr("、収束")
                                      : tr("、未収束"));
        // The ends are fixed structures: the highest of the images between them.
        if (const int highest = path.highest(PathEnds::Excluded); highest >= 0)
            text += tr("NEBの最高点: 像 %1（始点から %2 kcal/mol）\n")
                        .arg(highest + 1)
                        .arg(fixed(path.relative(highest) * HartreeToKcal, 2));
    }
    if (data.irc) {
        const auto &irc = *data.irc;
        const bool both = irc.directions.size() != 1;
        const bool forward = !both && irc.directions[0] == "forward";
        text += tr("IRC: %n点%1（「経路・スキャン」に表示）\n", nullptr, int(irc.points.size()))
                    .arg(irc.complete ? (both      ? tr("、両方向とも収束")
                                         : forward ? tr("、前進方向で収束")
                                                   : tr("、後退方向で収束"))
                                      : (both ? tr("、収束メッセージは両方向にありません")
                                              : tr("、収束メッセージがありません")));
    }
    return text;
}
ResultPropertiesView::ResultPropertiesView(QWidget *parent) : QWidget(parent) {
    auto *ppl = new QVBoxLayout(this);
    propertySummary = new QLabel;
    propertySummary->setObjectName("resultsPropertySummary");
    propertySummary->setTextFormat(Qt::PlainText);
    propertySummary->setWordWrap(true);
    propertySummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    ppl->addWidget(propertySummary);
    atomProperties = table({tr("番号"), tr("元素"), tr("Mulliken電荷"), tr("原子価"), tr("ESP電荷"),
                            tr("RESP電荷"), tr("NMR遮蔽 / ppm"), tr("異方性 / ppm")},
                           "resultsAtomProperties");
    atomProperties->verticalHeader()->hide();
    ppl->addWidget(atomProperties, 1);
    // The bond indices of the Mulliken analysis: only for a log with them.
    bondBlock = new QWidget;
    auto *bl = new QVBoxLayout(bondBlock);
    bl->setContentsMargins(0, 0, 0, 0);
    auto *bondHead = new QHBoxLayout;
    bondTitle = new QLabel;
    bondTitle->setObjectName("resultsBondIndicesTitle");
    bondHead->addWidget(bondTitle, 1);
    allBondIndices = new QCheckBox(tr("すべての原子対を表示"));
    allBondIndices->setObjectName("resultsBondIndicesAll");
    allBondIndices->setToolTip(tr("オフのときは、結合指数の絶対値が0.05以上の原子対だけを表示します。"));
    bondHead->addWidget(allBondIndices);
    bl->addLayout(bondHead);
    bondIndices = table({tr("原子対"), tr("結合指数"), tr("距離 / Å")}, "resultsBondIndices");
    bondIndices->verticalHeader()->hide();
    bl->addWidget(bondIndices, 1);
    auto *bondHint =
        new QLabel(tr("NWChemのMulliken解析が出力する結合指数（Mayerの結合次数）と原子価です。基底関数に"
                      "依存し、diffuse関数を含む基底では信頼できません。距離は最後の構造の値で、行を選ぶと"
                      "その2原子を3Dビューで選択します。"));
    bondHint->setWordWrap(true);
    bl->addWidget(bondHint);
    ppl->addWidget(bondBlock, 1);
    connect(allBondIndices, &QCheckBox::toggled, this, &ResultPropertiesView::showBondIndices);
    connect(bondIndices, &QTableWidget::currentCellChanged, this, [this](int row) {
        const auto *item = row >= 0 ? bondIndices->item(row, 0) : nullptr;
        if (!item || data.frames.isEmpty())
            return;
        // The last structure, which the analysis is of, with the two atoms picked as for a measurement.
        const auto pair = item->data(Qt::UserRole).toPoint();
        const int count = data.frames.last().molecule.atomCount();
        if (pair.x() < 0 || pair.y() < 0 || pair.x() >= count || pair.y() >= count)
            return;
        emit atomPairSelected(pair.x(), pair.y());
    });
    // NMR spin–spin couplings: only for a log with them.
    couplingBlock = new QWidget;
    auto *jl = new QVBoxLayout(couplingBlock);
    jl->setContentsMargins(0, 0, 0, 0);
    couplingTitle = new QLabel;
    couplingTitle->setObjectName("resultsCouplingsTitle");
    jl->addWidget(couplingTitle);
    couplings = table({tr("原子の組"), tr("核種"), "J / Hz", tr("距離 / Å")}, "resultsCouplings");
    couplings->verticalHeader()->hide();
    couplings->setSortingEnabled(false);
    jl->addWidget(couplings, 1);
    auto *couplingHint =
        new QLabel(tr("NWChemが計算した間接スピン–スピン結合定数（FC・SD・PSO・DSO項の和の等方値）"
                      "です。核種はNWChemが使った同位体です。行を選ぶとその2原子を3Dビューで"
                      "選択します。"));
    couplingHint->setWordWrap(true);
    jl->addWidget(couplingHint);
    ppl->addWidget(couplingBlock, 1);
    connect(couplings, &QTableWidget::currentCellChanged, this, [this](int row) {
        const auto *item = row >= 0 ? couplings->item(row, 0) : nullptr;
        if (!item || data.frames.isEmpty())
            return;
        const auto pair = item->data(Qt::UserRole).toPoint();
        const int count = data.frames.last().molecule.atomCount();
        if (pair.x() < 0 || pair.y() < 0 || pair.x() >= count || pair.y() >= count)
            return;
        emit atomPairSelected(pair.x(), pair.y());
    });
}
void ResultPropertiesView::showBondIndices() {
    const auto &list = data.population.bondIndices;
    const Document *molecule = data.frames.isEmpty() ? nullptr : &data.frames.last().molecule;
    struct Pair {
        int a, b; // From 0.
        double value;
    };
    QVector<Pair> pairs;
    int notable = 0;
    for (const auto &entry : list) {
        const Pair pair{entry.a - 1, entry.b - 1, entry.value};
        if (pair.a < 0 || pair.b <= pair.a)
            continue;
        const bool bond = std::abs(pair.value) >= NotableBondIndex;
        notable += bond;
        if (bond || allBondIndices->isChecked())
            pairs << pair;
    }
    // The largest first; equal ones in the order of the atoms.
    std::stable_sort(pairs.begin(), pairs.end(),
                     [](const Pair &p, const Pair &q) { return p.value > q.value; });
    const auto label = [&](int atom) {
        return (molecule && atom < molecule->atomCount() ? molecule->atomAt(atom).element : QString()) +
               QString::number(atom + 1);
    };
    const QSignalBlocker guard(bondIndices);
    bondIndices->setRowCount(pairs.size());
    for (int i = 0; i < pairs.size(); ++i) {
        const auto &p = pairs[i];
        const bool known = molecule && p.b < molecule->atomCount();
        row(bondIndices, i,
            {label(p.a) + "–" + label(p.b), fixed(p.value, 5),
             known ? fixed((molecule->atomAt(p.a).position - molecule->atomAt(p.b).position).norm(), 4)
                   : QString("—")});
        bondIndices->item(i, 0)->setData(Qt::UserRole, known ? QPoint(p.a, p.b) : QPoint(-1, -1));
    }
    bondIndices->clearSelection();
    bondIndices->setCurrentCell(-1, -1);
    bondBlock->setVisible(!list.isEmpty());
    const qint64 omitted = data.population.bondIndicesOmitted;
    bondTitle->setText(
        omitted > 0 ? tr("結合指数（絶対値0.05以上: %1対。原子対が多いため、それ未満の %2対は省いています）")
                          .arg(notable)
                          .arg(omitted)
                    : tr("結合指数（絶対値0.05以上: %1対、全 %2対）").arg(notable).arg(list.size()));
    allBondIndices->setVisible(omitted == 0 && notable < list.size());
}
void ResultPropertiesView::setResult(const ResultData &result) {
    data = result;
    const auto &mulliken = data.population.mulliken;
    const auto &esp = data.population.esp;
    const auto &resp = data.population.resp;
    const auto &valency = data.population.valency;
    const auto &shielding = data.shielding;
    QMap<int, const ResultShielding *> shieldingByAtom;
    for (const auto &s : shielding)
        if (s.atom > 0 && s.atom <= 100000)
            shieldingByAtom[s.atom - 1] = &s;
    const int count = std::max({int(mulliken.size()), int(valency.size()), int(esp.size()), int(resp.size()),
                                shieldingByAtom.isEmpty() ? 0 : shieldingByAtom.lastKey() + 1});
    const Document *molecule = data.frames.isEmpty() ? nullptr : &data.frames.last().molecule;
    atomProperties->setRowCount(count);
    for (int i = 0; i < count; ++i) {
        const auto *nmr = shieldingByAtom.value(i, nullptr);
        const QString symbol = molecule && i < molecule->atomCount() ? molecule->atomAt(i).element
                               : nmr                                 ? nmr->element
                                                                     : QString();
        const auto charge = [&](const QVector<double> &list) {
            return i < list.size() ? fixed(list[i], 4) : QString("—");
        };
        row(atomProperties, i,
            {QString::number(i + 1), symbol, charge(mulliken), charge(valency), charge(esp), charge(resp),
             nmr ? fixed(nmr->isotropic, 3) : QString("—"),
             nmr && nmr->anisotropy ? fixed(*nmr->anisotropy, 3) : QString("—")});
    }
    atomProperties->setColumnHidden(3, valency.isEmpty()); // Only of a Mulliken analysis.
    showBondIndices();
    {
        const auto &list = data.spinspin;
        const QSignalBlocker guard(couplings);
        couplings->setRowCount(list.size());
        for (int i = 0; i < list.size(); ++i) {
            const auto &c = list[i];
            const int a = c.a - 1, b = c.b - 1;
            const bool known =
                molecule && a >= 0 && b >= 0 && a < molecule->atomCount() && b < molecule->atomCount();
            const auto label = [&](int atom) {
                return (known ? molecule->atomAt(atom).element : QString()) + QString::number(atom + 1);
            };
            row(couplings, i,
                {label(a) + "–" + label(b), c.isotopeA + " / " + c.isotopeB, fixed(c.hz, 2),
                 known ? fixed((molecule->atomAt(a).position - molecule->atomAt(b).position).norm(), 4)
                       : QString("—")});
            couplings->item(i, 0)->setData(Qt::UserRole, known ? QPoint(a, b) : QPoint(-1, -1));
        }
        couplingBlock->setVisible(!list.isEmpty());
        couplingTitle->setText(tr("J結合（スピン–スピン結合定数、%n 組）", nullptr, int(list.size())));
    }
    auto text = resultPropertyLines(data);
    if (const auto d = resultDipole(data))
        text += tr("双極子モーメント: %1 D（x %2 / y %3 / z %4 a.u.）\n")
                    .arg(fixed(d->debye, 4), real(d->au.x()), real(d->au.y()), real(d->au.z()));
    if (data.polarizability) {
        const auto &t = data.polarizability->tensor;
        QStringList rows;
        for (int r = 0; r < 3; ++r)
            rows << QString("%1 %2 %3")
                        .arg(fixed(t[3 * r], 4), fixed(t[3 * r + 1], 4), fixed(t[3 * r + 2], 4));
        text += tr("分極率テンソル / a.u.: [%1]\n").arg(rows.join(" / "));
    }
    if (!shielding.isEmpty())
        text +=
            tr("NMRは絶対遮蔽定数です。化学シフトは同じ条件で計算した基準物質（TMS等）の値との差です。\n");
    if (text.isEmpty())
        text = tr(
            "このログには物性の結果がありません。「2 計算条件」の「物性」・溶媒・BSSE補正で計算できます。");
    propertySummary->setText(text.trimmed());
}
} // namespace mf
