// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/result_overview_view.h"
#include "foundation/i18n.h"
#include "model/units.h"
#include "results/molden_orbitals.h"
#include "results/result_properties.h"
#include "ui/result_detail.h"
#include "ui/result_properties_view.h"
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QRegularExpression>
#include <QVBoxLayout>
#include <algorithm>

namespace mf {
using namespace result_detail;
namespace {
QString formatName(const QString &format) {
    return format == "NWChem" ? tr("NWChem 出力") : format;
}
QString formulaHtml(const QString &formula) {
    static const QRegularExpression digits("(\\d+)");
    return formula.toHtmlEscaped().replace(digits, "<sub>\\1</sub>");
}
QString surfaceCaptionText(const ResultData &data) {
    return tr("格子 %1 × %2 × %3 · 値 %4 ～ %5 · 三角形 %6")
        .arg(data.grid[0])
        .arg(data.grid[1])
        .arg(data.grid[2])
        .arg(shownReal(data.minimum), shownReal(data.maximum))
        .arg(data.surface.size());
}
} // namespace

ResultOverviewView::ResultOverviewView(QWidget *parent) : QScrollArea(parent) {
    setObjectName("resultsOverview");
    setWidgetResizable(true);
    setFrameShape(QFrame::NoFrame);
}

void ResultOverviewView::setOverviewPage(QWidget *page) {
    // The old page goes later: a button on it may be what led here.
    if (auto *old = takeWidget())
        old->deleteLater();
    setWidget(page);
}

void ResultOverviewView::updateSurfaceTile(const ResultData &data) {
    if (surfaceValue)
        surfaceValue->setText("±" + real(data.isovalue));
    if (surfaceCaption)
        surfaceCaption->setText(surfaceCaptionText(data));
}

void ResultOverviewView::setResult(const ResultData &data, const ResultOverviewContext &ctx) {
    surfaceValue = nullptr;
    surfaceCaption = nullptr;
    auto *page = new QWidget;
    page->setObjectName("resultsOverviewPage");
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(14, 14, 14, 14);
    layout->setSpacing(10);
    const auto label = [&](const QString &text, const char *role, QLayout *into = nullptr) {
        auto *l = new QLabel(text);
        l->setProperty("role", role);
        l->setWordWrap(true);
        l->setTextFormat(Qt::PlainText);
        l->setTextInteractionFlags(Qt::TextSelectableByMouse);
        (into ? into : layout)->addWidget(l);
        return l;
    };
    const auto section = [&](const QString &text) {
        layout->addSpacing(6);
        auto *l = label(text, "section");
        auto font = l->font();
        font.setBold(true);
        l->setFont(font);
    };
    if (data.source.isEmpty()) {
        label(tr("結果ファイル（NWChem出力・MOLDEN・CUBE・XYZ）またはジョブフォルダーを開くと、ここに結果の要"
                 "点を表示し、データのあるタブ（エネルギー・軌道・振動など）が現れます。\n\n「計算を実行」"
                 "（F5）で計算すると、終了後に自動で読み込みます。過去の計算は「履歴」から開けます。"),
              "");
        layout->addStretch();
        setOverviewPage(page);
        return;
    }
    if (!data.frames.isEmpty()) {
        const auto &molecule = data.frames.last().molecule;
        auto *formula = new QLabel(formulaHtml(molecule.formula()));
        formula->setObjectName("resultsFormula");
        formula->setTextFormat(Qt::RichText);
        auto font = formula->font();
        if (font.pointSizeF() > 0)
            font.setPointSizeF(font.pointSizeF() * 1.5);
        else if (font.pixelSize() > 0)
            font.setPixelSize(std::max(1, qRound(font.pixelSize() * 1.5)));
        font.setBold(true);
        formula->setFont(font);
        layout->addWidget(formula);
        label(tr("%n原子 · %1 · %2", nullptr, molecule.atomCount())
                  .arg(formatName(data.format), QFileInfo(data.source).fileName()),
              "muted");
    } else
        label(QString("%1 · %2").arg(formatName(data.format), QFileInfo(data.source).fileName()), "muted");

    auto *grid = new QGridLayout;
    grid->setSpacing(8);
    grid->setColumnStretch(0, 1);
    grid->setColumnStretch(1, 1);
    int cell = 0;
    const auto tile = [&](const QString &name, const QString &title, const QString &value,
                          const QString &caption, const QString &tone, const QString &tabKey,
                          bool wide = false) -> QWidget * {
        const auto link = !tabKey.isEmpty() && ctx.tabOf ? ctx.tabOf(tabKey) : ResultOverviewTabLink{};
        const bool button = link.index >= 0 && link.visible;
        auto *t = summaryTile(title, value, caption, tone, button);
        t->setObjectName(name);
        if (button) {
            t->setToolTip(tr("「%1」を表示").arg(link.text));
            connect(static_cast<QPushButton *>(t), &QPushButton::clicked, this,
                    [this, idx = link.index] { emit tabRequested(idx); });
        }
        if (wide) {
            cell += cell % 2;
            grid->addWidget(t, cell / 2, 0, 1, 2);
            cell += 2;
        } else {
            grid->addWidget(t, cell / 2, cell % 2);
            ++cell;
        }
        return t;
    };
    if (const auto final = resultFinalEnergy(data)) {
        const auto source = final->source == ResultEnergySource::FrequencyReference ? tr("振動数の参照構造")
                            : final->source == ResultEnergySource::BsseCorrected    ? tr("BSSE補正後")
                                                                                    : tr("最後のtask");
        QString caption;
        if (!data.energies.isEmpty() && data.energies.last().hartree != final->hartree)
            caption = tr("出力の最後の記録: %1 %2 Eh")
                          .arg(data.energies.last().method, shownReal(data.energies.last().hartree));
        tile("resultsTileEnergy", tr("計算のエネルギー（%1 · %2）").arg(final->method, source),
             shownReal(final->hartree) + " Eh", caption, "neutral", "energies", true);
    } else if (!data.energies.isEmpty())
        tile("resultsTileEnergy", tr("最後のエネルギー記録（%1）").arg(data.energies.last().method),
             shownReal(data.energies.last().hartree) + " Eh", tr("出力順の最後の値です。"), "neutral",
             "energies", true);
    if (const auto optimization = resultOptimizationConverged(data); optimization || !data.steps.isEmpty()) {
        const bool converged = optimization.value_or(false);
        QString caption;
        if (!data.steps.isEmpty()) {
            caption = tr("%nステップ", nullptr, data.steps.last().step);
            int met = 0, judged = 0;
            for (const auto &criterion : resultCriteria(data.steps.last(), data.optimization.thresholds)) {
                judged += criterion.judged();
                met += criterion.met();
            }
            if (judged)
                caption += tr(" · 最終ステップは判定 %1/%2 を満たす").arg(met).arg(judged);
        }
        tile("resultsTileOptimization", tr("構造最適化"),
             converged ? tr("収束", "optimization state") : tr("収束メッセージなし"), caption,
             converged ? "good" : "warn", "optimization");
    }
    if (!data.modes.isEmpty()) {
        const auto counts = resultModeCounts(ctx.modeKinds);
        QStringList values;
        for (int i = 0; i < data.modes.size(); ++i)
            if (imaginaryMode(ctx.modeKinds.value(i)))
                values << shownFixed(data.modes[i].frequency, 1);
        tile("resultsTileImaginary", tr("虚振動", "summary card"),
             counts.imaginary ? tr("%n個", "imaginary frequencies", counts.imaginary) : tr("なし"),
             counts.imaginary
                 ? tr("−10 cm⁻¹未満 %n個", nullptr, counts.significant) + " · " + values.join(", ") + " cm⁻¹"
                 : tr("振動 %n%1", nullptr, counts.vibrations)
                       .arg(counts.rigid ? tr(" · 並進・回転 %1 は除外").arg(counts.rigid) : QString()),
             counts.significant ? "warn"
             : counts.imaginary ? "neutral"
                                : "good",
             "vibrations");
    }
    QStringList spins;
    for (const auto &o : data.orbitals)
        if (!spins.contains(o.spin))
            spins << o.spin;
    for (const auto &spin : std::as_const(spins)) {
        const int h = frontierOrbital(data.orbitals, spin), l = frontierOrbital(data.orbitals, spin, true);
        if (h < 0 || l < 0)
            continue;
        tile("resultsTileGap" + spin,
             spins.size() > 1 ? tr("HOMO–LUMOギャップ（%1）").arg(spin) : tr("HOMO–LUMOギャップ"),
             shownFixed((data.orbitals[l].energy - data.orbitals[h].energy) * HartreeToEv, 2) + " eV",
             QString("HOMO %1 · LUMO %2 eV")
                 .arg(shownFixed(data.orbitals[h].energy * HartreeToEv, 2),
                      shownFixed(data.orbitals[l].energy * HartreeToEv, 2)),
             "neutral", "orbitals");
    }
    if (const auto d = resultDipole(data))
        tile("resultsTileDipole", tr("双極子モーメント"), fixed(d->debye, 2) + " D",
             QString("x %1 · y %2 · z %3 a.u.")
                 .arg(shownFixed(d->au.x(), 4), shownFixed(d->au.y(), 4), shownFixed(d->au.z(), 4)),
             "neutral", "properties");
    if (!data.excitations.isEmpty()) {
        const auto strongest =
            std::max_element(data.excitations.begin(), data.excitations.end(),
                             [](const auto &a, const auto &b) { return a.oscillator < b.oscillator; });
        const QString nm = strongest->ev > 0 ? fixed(EvNanometer / strongest->ev, 1) : QStringLiteral("—");
        tile("resultsTileExcitations", tr("励起状態"),
             tr("%n件", "excited states", int(data.excitations.size())),
             tr("最大の振動子強度 %1（%2 eV / %3 nm）")
                 .arg(fixed(strongest->oscillator, 4), fixed(strongest->ev, 3), nm),
             "neutral", "excitations");
    }
    if (ctx.pathPointCount > 0)
        tile("resultsTilePath",
             !data.scan.isEmpty() ? tr("座標スキャン")
             : data.neb           ? QString("NEB")
                                  : QString("IRC"),
             tr("%n点", nullptr, ctx.pathPointCount), tr("行を選ぶとその点の構造を表示します。"), "neutral",
             "path");
    if (data.format == "CUBE" || data.selectedOrbital >= 0) {
        auto *t = tile("resultsTileSurface", tr("等値面"), "±" + real(data.isovalue),
                       surfaceCaptionText(data), "neutral", data.format == "CUBE" ? "surface" : "orbitals");
        for (auto *lbl : t->findChildren<QLabel *>()) {
            const auto role = lbl->property("role").toString();
            if (role == "value")
                surfaceValue = lbl;
            else if (role == "caption")
                surfaceCaption = lbl;
        }
    }
    if (data.frames.size() > 1)
        tile("resultsTileFrames", tr("構造列"), tr("%n構造", nullptr, int(data.frames.size())),
             tr("3Dビューの下のタイムラインで切り替えます。"), "neutral", {});
    if (cell)
        layout->addLayout(grid);
    else
        delete grid;
    for (const auto &t : data.thermochemistry) {
        const double temperature = t.temperature, h = t.enthalpyKcal.value_or(0),
                     g = h - temperature * t.entropyCal.value_or(0) / 1000;
        section(tr("熱化学（%1 K）").arg(fixed(temperature, 2)));
        auto *values = new QGridLayout;
        values->setHorizontalSpacing(16);
        values->setVerticalSpacing(4);
        const QList<std::pair<QString, QString>> rows{
            {tr("ゼロ点補正"), shownFixed(t.zpeKcal.value_or(0), 3) + " kcal/mol"},
            {tr("熱補正（内部エネルギー）"), shownFixed(t.energyKcal.value_or(0), 3) + " kcal/mol"},
            {tr("熱補正（エンタルピー）"), shownFixed(h, 3) + " kcal/mol"},
            {tr("エントロピー"), fixed(t.entropyCal.value_or(0), 3) + " cal/(mol·K)"},
            {tr("Gibbs補正 G = H − TS（算出値）"),
             tr("%1 kcal/mol（%2 Eh）").arg(shownFixed(g, 3), shownFixed(g / HartreeToKcal, 6))}};
        for (int r = 0; r < rows.size(); ++r) {
            auto *name = new QLabel(rows[r].first);
            auto *number = new QLabel(rows[r].second);
            number->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            number->setTextInteractionFlags(Qt::TextSelectableByMouse);
            values->addWidget(name, r, 0);
            values->addWidget(number, r, 1);
        }
        values->setColumnStretch(0, 1);
        layout->addLayout(values);
        label(tr("補正は電子エネルギーに加えて使います。対称数 %1 はNWChemの値です（MolFormaの入力では1）。")
                  .arg(real(t.symmetryNumber.value_or(0))),
              "muted");
    }
    if (const auto other = resultPropertyLines(data).trimmed(); !other.isEmpty()) {
        section(tr("ほかの結果"));
        label(other, "");
    }
    const auto outcome = resultOutcome(data);
    const bool bannered = outcome == "incomplete" || outcome == "error";
    if (!bannered || !data.warnings.isEmpty())
        section(tr("メッセージ"));
    if (!bannered)
        label(data.status, "");
    if (!data.warnings.isEmpty())
        label(data.warnings.join("\n\n"), "muted");
    if (ctx.files.size() > 1) {
        section(tr("このフォルダーの結果ファイル"));
        for (int k = 0; k < ctx.files.size() && k < 12; ++k) {
            const auto &entry = ctx.files[k];
            auto *line = new QHBoxLayout;
            line->setSpacing(8);
            auto *name = new QLabel(entry.label);
            name->setProperty("role", "file");
            name->setTextFormat(Qt::PlainText);
            line->addWidget(name, 1);
            if (entry.current) {
                auto *current = new QLabel(tr("表示中"));
                current->setProperty("chip", "current");
                line->addWidget(current);
            } else {
                auto *openIt = new QPushButton(tr("開く"));
                openIt->setProperty("role", "open");
                openIt->setAccessibleName(tr("%1 を開く").arg(entry.label));
                connect(openIt, &QPushButton::clicked, this,
                        [this, key = entry.key] { emit fileEntryRequested(key); });
                line->addWidget(openIt);
            }
            layout->addLayout(line);
        }
        if (ctx.files.size() > 12)
            label(tr("ほか %n 件はバーのファイル一覧から選べます。", nullptr, int(ctx.files.size()) - 12),
                  "muted");
    }
    layout->addStretch();
    setOverviewPage(page);
}
} // namespace mf
