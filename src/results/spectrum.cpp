// SPDX-License-Identifier: GPL-2.0-or-later
#include "results/spectrum.h"
#include "foundation/i18n.h"
#include "model/topology.h"
#include "results/result_summary.h"
#include <QSet>
#include <algorithm>
#include <cmath>

namespace mf {
namespace {
constexpr double FreeElectronG = 2.00231930436256;
// ESR couplings of one isotope closer than this (0.4 µT, below the narrowest lines of solution ESR) are of
// equivalent nuclei: a calculation gives symmetric nuclei couplings that differ by numerical noise.
constexpr double EquivalentCouplingMhz = .01;

Mat tensorFromArray(const std::array<double, 9> &values) {
    Mat result;
    for (int i = 0; i < 9; ++i) {
        if (!std::isfinite(values[i]))
            fail(tr("ESRには完全なg・Aテンソルが必要です。"));
        result(i / 3, i % 3) = values[i];
    }
    return result;
}

double required(const QJsonObject &p, const QString &key) {
    if (!p[key].isDouble() || !std::isfinite(p[key].toDouble()))
        fail(tr("スペクトルの %1 に有限の数値を指定してください。").arg(key));
    return p[key].toDouble();
}

double requiredFinite(double value, const char *key) {
    if (!std::isfinite(value))
        fail(tr("スペクトルの %1 に有限の数値を指定してください。").arg(key));
    return value;
}

QJsonArray tensorJson(const std::array<double, 9> &values) {
    QJsonArray out;
    for (double v : values)
        out.append(v);
    return out;
}

// Atoms alike by their bonds (topologically equivalent): classes refined from element and isotope by the
// classes of their neighbors until they split no further (Morgan / Weisfeiler–Lehman).
QVector<int> topologicalClasses(const Document &d) {
    const int n = d.atomCount();
    QVector<QVector<int>> neighbors(n);
    for (const auto &b : d.bonds()) {
        const int ia = d.indexOf(b.a), ib = d.indexOf(b.b);
        if (ia >= 0 && ib >= 0) {
            neighbors[ia] << ib;
            neighbors[ib] << ia;
        }
    }
    QVector<int> classes(n);
    QMap<QString, int> first;
    for (int i = 0; i < n; ++i) {
        const QString key = d.atomAt(i).element + '/' + QString::number(d.atomAt(i).isotope);
        classes[i] = first.insert(key, first.value(key, int(first.size()))).value();
    }
    for (int round = 0; round < n; ++round) {
        QMap<QVector<int>, int> kinds;
        QVector<int> next(n);
        for (int i = 0; i < n; ++i) {
            QVector<int> signature;
            for (int j : neighbors[i])
                signature << classes[j];
            std::sort(signature.begin(), signature.end());
            signature.prepend(classes[i]);
            next[i] = kinds.insert(signature, kinds.value(signature, int(kinds.size()))).value();
        }
        const bool split = kinds.size() > QSet<int>(classes.begin(), classes.end()).size();
        classes = next;
        if (!split)
            break;
    }
    return classes;
}

// Resonance frequencies relative to ¹H, for the frequency of the observed nucleus.
double frequencyRatio(const QString &element) {
    return element == "C" ? .25145020 : element == "F" ? .94094011 : element == "P" ? .40480742 : 1.;
}

QString multiplet(int lines) {
    static const char *names[] = {"s", "d", "t", "q", "quint", "sext", "sept", "oct", "non"};
    return lines >= 1 && lines <= 9 ? QString(names[lines - 1]) : QString("m");
}

double spectrumWidth(const QJsonObject &p) {
    const double width = required(p, "width");
    if (width <= 0 || width > 1e5)
        fail(tr("スペクトルの半値全幅は0より大きく100000以下にしてください。"));
    return width;
}

void applyAxisMeta(SpectrumData &out, SpectrumKind kind, bool derivative = false) {
    const auto meta = spectrumAxisMeta(kind, derivative);
    out.xUnit = meta.xUnit;
    out.yUnit = meta.yUnit;
    out.reversed = meta.reversed;
}

void extractNmrPeaks(const ResultData &result, SpectrumData &out) {
    const auto &p = out.parameters;
    if (result.spinMultiplicity && *result.spinMultiplicity != 1)
        fail(tr("NMRのスペクトルは一重項の反磁性分子を対象にしています。"));
    const auto nucleus = p["nucleus"].toString();
    if (nucleus != "1H" && nucleus != "13C")
        fail(tr("NMRの核種は1Hまたは13Cを指定してください。"));
    const auto element = nucleus == "1H" ? QString("H") : QString("C");
    const double reference = required(p, "reference_ppm");
    const auto weights = p["weights"].toObject();
    applyAxisMeta(out, SpectrumKind::Nmr);

    QSet<int> atoms;
    QMap<int, double> sigmas, atomWeights; // By atom number.
    for (const auto &shielding : result.shielding) {
        if (shielding.element != element)
            continue;
        const int atom = shielding.atom;
        if (atom <= 0 || atoms.contains(atom))
            fail(tr("NMRの原子番号が不正または重複しています。"));
        atoms.insert(atom);
        const double sigma = requiredFinite(shielding.isotropic, "isotropic");
        const auto key = QString::number(atom);
        const double weight = weights.contains(key) ? required(weights, key) : 1;
        if (weight < 0 || weight > 1e6)
            fail(tr("ピークの重みは0以上1000000以下にしてください。"));
        sigmas[atom] = sigma;
        atomWeights[atom] = weight;
        if (!p["coupling"].toBool()) {
            out.peaks.append(QJsonObject{{"atom", atom},
                                         {"nucleus", nucleus},
                                         {"shielding_ppm", sigma},
                                         {"x", reference - sigma},
                                         {"weight", weight}});
            out.sticks.append({reference - sigma, weight});
        }
    }
    if (!p["coupling"].toBool())
        return;

    // First-order multiplets: the topologically equivalent nuclei as one line at their mean
    // shielding, split by each other set of coupled nuclei (¹H, ¹⁹F and ³¹P; ¹³C spectra
    // proton-decoupled) with their mean coupling.
    if (result.spinspin.isEmpty())
        fail(tr("このログにはJ結合（スピン–スピン結合定数）がありません。"));
    if (result.frames.isEmpty())
        fail(tr("J結合の分裂には構造が必要です。"));
    const double mhz = required(p, "spectrometer_mhz");
    if (mhz < 10 || mhz > 2000)
        fail(tr("測定周波数は10〜2000 MHzにしてください。"));
    const auto &molecule = result.frames.last().molecule;
    const auto classes = topologicalClasses(molecule);
    QHash<QPair<int, int>, double> j; // By atom indices from 0, both ways.
    for (const auto &c : result.spinspin) {
        const int a = c.a - 1, b = c.b - 1;
        j[{a, b}] = j[{b, a}] = requiredFinite(c.hz, "hz");
    }
    QMap<int, QVector<int>> observed, partners; // By class: atom indices.
    for (auto it = sigmas.begin(); it != sigmas.end(); ++it)
        if (it.key() - 1 < classes.size())
            observed[classes[it.key() - 1]] << it.key() - 1;
    const QStringList splitting = element == "H" ? QStringList{"H", "F", "P"} : QStringList{"F", "P"};
    for (int i = 0; i < molecule.atomCount(); ++i)
        if (splitting.contains(molecule.atomAt(i).element) && !molecule.atomAt(i).ghost)
            partners[classes[i]] << i;
    const double hzPerPpm = mhz * frequencyRatio(element);
    for (auto group = observed.begin(); group != observed.end(); ++group) {
        const auto &members = group.value();
        double sigma = 0, weight = 0;
        QJsonArray numbers;
        for (int i : members) {
            sigma += sigmas[i + 1] / members.size();
            weight += atomWeights[i + 1];
            numbers << i + 1;
        }
        // Offsets / Hz and their intensities, by the offset in steps of 0.01 Hz (0.1 Hz once there
        // are many lines): lines closer than that are one.
        QMap<qint64, QPair<double, double>> lines{{0, {0., 1.}}};
        QVector<QPair<int, double>> splits; // Nuclei and coupling of each set.
        for (auto other = partners.begin(); other != partners.end(); ++other) {
            if (other.key() == group.key())
                continue; // Equivalent nuclei do not split one another.
            double sum = 0;
            int known = 0;
            for (int a : members)
                for (int b : other.value())
                    if (const auto it = j.constFind({a, b}); it != j.cend()) {
                        sum += *it;
                        ++known;
                    }
            if (!known || std::abs(sum / known) < .1)
                continue;
            const double coupling = sum / known;
            const int n = int(other.value().size());
            splits << qMakePair(n, coupling);
            QMap<qint64, QPair<double, double>> next;
            const double step = lines.size() > 256 ? .1 : .01;
            double binomial = 1;
            for (int k = 0; k <= n; ++k) {
                for (const auto &[offset, intensity] : std::as_const(lines)) {
                    const double moved = offset + (k - n / 2.) * coupling;
                    auto &line = next[std::llround(moved / step)];
                    if (line.second == 0)
                        line.first = moved;
                    line.second += intensity * binomial;
                }
                binomial = binomial * (n - k) / (k + 1);
            }
            lines = next;
        }
        double total = 0;
        for (const auto &line : std::as_const(lines))
            total += line.second;
        std::sort(splits.begin(), splits.end(),
                  [](const auto &a, const auto &b) { return std::abs(a.second) > std::abs(b.second); });
        QString pattern;
        QStringList values;
        QJsonArray couplingRows;
        for (const auto &[n, coupling] : splits) {
            pattern += multiplet(n + 1);
            values << QString::number(std::abs(coupling), 'f', 1);
            couplingRows << QJsonObject{{"nuclei", n}, {"hz", coupling}};
        }
        const double x = reference - sigma;
        out.peaks.append(QJsonObject{{"atom", members.first() + 1},
                                     {"atoms", numbers},
                                     {"nucleus", nucleus},
                                     {"shielding_ppm", sigma},
                                     {"x", x},
                                     {"weight", weight},
                                     {"multiplet", pattern.isEmpty() ? QString("s") : pattern},
                                     {"j_hz", values.join(", ")},
                                     {"couplings", couplingRows}});
        for (const auto &[offset, intensity] : std::as_const(lines)) {
            out.sticks.append({x + offset / hzPerPpm, weight * intensity / total});
            out.stickPeaks << int(out.peaks.size()) - 1;
        }
    }
}

bool extractRamanPeaks(const ResultData &result, SpectrumData &out, bool strict) {
    applyAxisMeta(out, SpectrumKind::Raman);
    for (const auto &r : result.raman) {
        if (!std::isfinite(r.frequency) || !std::isfinite(r.activity)) {
            if (strict)
                requiredFinite(std::isfinite(r.frequency) ? r.activity : r.frequency,
                               std::isfinite(r.frequency) ? "activity" : "frequency");
            return false;
        }
        if (r.frequency <= 0 || r.activity < 0)
            continue;
        QJsonObject peak{{"x", r.frequency}, {"weight", r.activity}, {"raman_index", r.ramanIndex}};
        if (r.mode)
            peak["mode"] = *r.mode;
        out.peaks.append(peak);
        out.sticks.append({r.frequency, r.activity});
    }
    return true;
}

void extractOrdPeaks(const ResultData &result, SpectrumData &out) {
    applyAxisMeta(out, SpectrumKind::Ord);
    for (const auto &row : result.ord) {
        if (row.unit != "au" || row.gauge != "giao")
            fail(tr("ORDの単位またはゲージに対応していません。"));
        const double wavelength = requiredFinite(row.wavelengthNm, "wavelength_nm");
        const double iso = requiredFinite(row.isotropic, "isotropic");
        out.peaks.append(QJsonObject{{"frequency_au", row.frequencyAu},
                                     {"wavelength_nm", wavelength},
                                     {"isotropic", iso},
                                     {"tensor", tensorJson(row.tensor)},
                                     {"unit", row.unit},
                                     {"gauge", row.gauge},
                                     {"x", wavelength},
                                     {"weight", iso}});
        out.sticks.append({wavelength, iso});
    }
}

bool extractEcdPeaks(const ResultData &result, SpectrumData &out, bool strict) {
    applyAxisMeta(out, SpectrumKind::Ecd);
    for (const auto &row : result.ecd) {
        if (row.unit != "1e-40 esu^2 cm^2" || row.gauge != "length") {
            if (strict)
                fail(tr("ECDの単位またはゲージに対応していません。"));
            return false;
        }
        if (!std::isfinite(row.ev) || !std::isfinite(row.strength)) {
            if (strict)
                requiredFinite(std::isfinite(row.ev) ? row.strength : row.ev,
                               std::isfinite(row.ev) ? "strength" : "ev");
            return false;
        }
        if (row.ev <= 0) {
            if (strict)
                fail(tr("励起エネルギーは正の値が必要です。"));
            return false;
        }
        out.peaks.append(QJsonObject{{"root", row.root},
                                     {"spin", row.spin},
                                     {"ev", row.ev},
                                     {"strength", row.strength},
                                     {"unit", row.unit},
                                     {"gauge", row.gauge},
                                     {"excitation", row.excitation},
                                     {"x", row.ev},
                                     {"weight", row.strength}});
        out.sticks.append({row.ev, row.strength});
    }
    return true;
}

void extractEprPeaks(const ResultData &result, SpectrumData &out) {
    const auto &p = out.parameters;
    if (!result.spinMultiplicity || *result.spinMultiplicity != 2)
        fail(tr("溶液ESRは二重項（S＝1/2）の計算結果に対応します。"));
    if (!result.epr.gshiftPpt)
        fail(tr("ESRには完全なg・Aテンソルが必要です。"));
    const Mat g = tensorFromArray(*result.epr.gshiftPpt) * .001 + Mat::Identity() * FreeElectronG;
    const double iso = g.trace() / 3;
    if (!(iso > 0 && iso < 10))
        fail(tr("ESRの等方g値が範囲外です。"));
    const double microwave = required(p, "microwave_ghz") * 1000;
    if (!(microwave >= 100 && microwave <= 1000000))
        fail(tr("ESRのマイクロ波周波数は0.1〜1000 GHzにしてください。"));
    if (!p["nuclei"].isArray())
        fail(tr("ESRで含める核のリストを指定してください。"));
    const auto all = eprNuclei(result);
    QMap<int, QJsonObject> byAtom;
    for (const auto &value : all)
        byAtom[value.toObject()["atom"].toInt()] = value.toObject();
    struct Nucleus {
        QString isotope;
        int twiceSpin;
        double a;
    };
    QVector<Nucleus> nuclei;
    QSet<int> used;
    double maximum = 0;
    for (const auto &value : p["nuclei"].toArray()) {
        const auto nucleus = value.toObject();
        const int atom = nucleus["atom"].toInt();
        const auto isotope = nucleus["isotope"].toString();
        if (!byAtom.contains(atom) || used.contains(atom) || isotope.isEmpty() ||
            byAtom[atom]["isotope"] != isotope)
            fail(tr("ESRの核種または原子番号が計算結果と一致しません。"));
        used.insert(atom);
        const int twiceSpin = isotope == "14N"                                       ? 2
                              : isotope == "17O"                                     ? 5
                              : QStringList{"33S", "35Cl", "79Br"}.contains(isotope) ? 3
                                                                                     : 1;
        const double a = required(byAtom[atom], "isotropic_mhz");
        maximum += std::abs(a) * twiceSpin / 2;
        nuclei.append({isotope, twiceSpin, a});
    }
    // n equivalent nuclei of spin I split by their mean coupling into 2nI + 1 lines, weighted as the
    // total M of the set (binomial for spin 1/2): equal lines are one peak.
    std::sort(nuclei.begin(), nuclei.end(), [](const Nucleus &x, const Nucleus &y) {
        return x.isotope != y.isotope ? x.isotope < y.isotope : x.a < y.a;
    });
    QVector<QPointF> splittings{{0, 1}};
    for (qsizetype first = 0, last = 0; first < nuclei.size(); first = last) {
        double sum = 0;
        for (last = first; last < nuclei.size() && nuclei[last].isotope == nuclei[first].isotope &&
                           nuclei[last].a - nuclei[first].a < EquivalentCouplingMhz;
             ++last)
            sum += nuclei[last].a;
        const int twiceSpin = nuclei[first].twiceSpin;
        const auto count = last - first;
        QVector<double> weights{1};
        for (qsizetype k = 0; k < count; ++k) {
            QVector<double> next(weights.size() + twiceSpin, 0.);
            for (qsizetype i = 0; i < weights.size(); ++i)
                for (int m = 0; m <= twiceSpin; ++m)
                    next[i + m] += weights[i] / (twiceSpin + 1);
            weights = next;
        }
        if (splittings.size() * weights.size() > 4096)
            fail(tr("スペクトルは4096本までのピークに対応します。"));
        QVector<QPointF> next;
        for (const auto &s : splittings)
            for (qsizetype i = 0; i < weights.size(); ++i)
                next.append({s.x() + sum / count * (i - count * twiceSpin / 2.), s.y() * weights[i]});
        splittings = next;
    }
    if (maximum > microwave * .1)
        fail(tr("超微細結合が大きすぎるため高磁場近似のESRを表示できません。"));
    out.parameters["g_isotropic"] = iso;
    applyAxisMeta(out, SpectrumKind::Epr, p["derivative"].toBool());
    for (const auto &s : splittings)
        out.sticks.append({(microwave - s.x()) / (iso * 13.99624555), s.y()});
    std::sort(out.sticks.begin(), out.sticks.end(),
              [](const auto &a, const auto &b) { return a.x() < b.x(); });
    QVector<QPointF> merged;
    for (const auto &s : out.sticks) {
        if (!merged.isEmpty() && std::abs(merged.last().x() - s.x()) < 1e-7)
            merged.last().ry() += s.y();
        else
            merged.append(s);
    }
    out.sticks = merged;
    for (const auto &s : out.sticks)
        out.peaks.append(QJsonObject{{"x", s.x()}, {"weight", s.y()}});
}

void extractIrPeaks(const ResultData &result, SpectrumData &out) {
    // As the IR chart of the result viewer: the real vibrations with an intensity.
    applyAxisMeta(out, SpectrumKind::Ir);
    const auto kinds = resultModeKinds(result);
    for (int i = 0; i < result.modes.size(); ++i) {
        const auto &m = result.modes[i];
        if (kinds[i] == ResultModeKind::Rigid || m.frequency <= 0 || !std::isfinite(m.intensity))
            continue;
        out.peaks.append(QJsonObject{{"x", m.frequency}, {"weight", m.intensity}, {"mode", i}});
        out.sticks.append({m.frequency, m.intensity});
    }
}

void extractUvPeaks(const ResultData &result, SpectrumData &out) {
    // As the absorption chart of the result viewer: the states with an oscillator strength.
    applyAxisMeta(out, SpectrumKind::Uv);
    for (int i = 0; i < result.excitations.size(); ++i) {
        const auto &x = result.excitations[i];
        if (!(x.ev > 0) || !(x.oscillator > 0))
            continue;
        out.peaks.append(
            QJsonObject{{"x", x.ev}, {"weight", x.oscillator}, {"root", x.root}, {"excitation", i}});
        out.sticks.append({x.ev, x.oscillator});
    }
}

// The peaks, sticks and axes of a result for the kind of out.parameters.
void collectPeaks(const ResultData &result, SpectrumKind kind, SpectrumData &out) {
    switch (kind) {
    case SpectrumKind::Nmr:
        extractNmrPeaks(result, out);
        return;
    case SpectrumKind::Raman:
        extractRamanPeaks(result, out, true);
        return;
    case SpectrumKind::Ord:
        extractOrdPeaks(result, out);
        return;
    case SpectrumKind::Ecd:
        extractEcdPeaks(result, out, true);
        return;
    case SpectrumKind::Epr:
        extractEprPeaks(result, out);
        return;
    case SpectrumKind::Ir:
        extractIrPeaks(result, out);
        return;
    case SpectrumKind::Uv:
        extractUvPeaks(result, out);
        return;
    }
}

// The display range of the sticks and their broadened curve.
void broaden(SpectrumData &out, SpectrumKind kind) {
    const auto &p = out.parameters;
    const double width = spectrumWidth(p);
    if (out.sticks.isEmpty())
        fail(tr("指定した種類のスペクトルに必要な計算結果がありません。"));
    double low = out.sticks.first().x(), high = low;
    for (const auto &point : out.sticks) {
        if (!std::isfinite(point.x()) || !std::isfinite(point.y()))
            fail(tr("スペクトルに有限でない計算値があります。"));
        low = std::min(low, point.x());
        high = std::max(high, point.x());
    }
    const double margin = std::max(width * 8, (high - low) * .05);
    low = p.contains("minimum") ? required(p, "minimum") : low - margin;
    high = p.contains("maximum") ? required(p, "maximum") : high + margin;
    if (!(low < high) || high - low > 1e9)
        fail(tr("スペクトルの表示範囲が不正です。"));
    out.parameters["minimum"] = low;
    out.parameters["maximum"] = high;
    if (kind == SpectrumKind::Ord) {
        out.curve = out.sticks;
        std::sort(out.curve.begin(), out.curve.end(),
                  [](const auto &a, const auto &b) { return a.x() < b.x(); });
        for (int i = 1; i < out.curve.size(); ++i)
            if (std::abs(out.curve[i].x() - out.curve[i - 1].x()) < 1e-5)
                fail(tr("ORDに同じ波長の結果が重複しています。別の計算を分けて読み込んでください。"));
        return;
    }
    // Include each peak position as well as the regular grid so narrow peaks are never missed (the
    // many sticks of a conformer set are drawn over the grid alone).
    QVector<double> xs;
    for (int i = 0; i <= 4096; ++i)
        xs.append(low + (high - low) * i / 4096);
    if (out.sticks.size() <= 4096)
        for (const auto &point : out.sticks)
            for (double offset : {0., -width / (2 * std::sqrt(3.)), width / (2 * std::sqrt(3.))})
                if (point.x() + offset >= low && point.x() + offset <= high)
                    xs.append(point.x() + offset);
    std::sort(xs.begin(), xs.end());
    xs.erase(std::unique(xs.begin(), xs.end()), xs.end());
    // A Lorentzian of the given full width at half maximum, its derivative for ESR, or the Gaussian
    // of the absorption chart; the height at a peak is its weight.
    const double gamma = width / 2;
    const bool derivative = kind == SpectrumKind::Epr && p["derivative"].toBool();
    const bool gaussian = kind == SpectrumKind::Uv;
    for (double x : xs) {
        double y = 0;
        for (const auto &point : out.sticks) {
            const double dx = (x - point.x()) / gamma;
            y += derivative ? -2 * point.y() * dx / (gamma * std::pow(1 + dx * dx, 2))
                 : gaussian ? point.y() * std::exp(-std::log(2.) * dx * dx)
                            : point.y() / (1 + dx * dx);
        }
        out.curve.append({x, y});
    }
}
} // namespace

QString spectrumKindName(SpectrumKind kind) {
    switch (kind) {
    case SpectrumKind::Ir:
        return "ir";
    case SpectrumKind::Raman:
        return "raman";
    case SpectrumKind::Uv:
        return "uv";
    case SpectrumKind::Ecd:
        return "ecd";
    case SpectrumKind::Ord:
        return "ord";
    case SpectrumKind::Nmr:
        return "nmr";
    case SpectrumKind::Epr:
        return "epr";
    }
    return {};
}

std::optional<SpectrumKind> parseSpectrumKind(QStringView text) {
    if (text == u"ir")
        return SpectrumKind::Ir;
    if (text == u"raman")
        return SpectrumKind::Raman;
    if (text == u"uv")
        return SpectrumKind::Uv;
    if (text == u"ecd")
        return SpectrumKind::Ecd;
    if (text == u"ord")
        return SpectrumKind::Ord;
    if (text == u"nmr")
        return SpectrumKind::Nmr;
    if (text == u"epr")
        return SpectrumKind::Epr;
    return std::nullopt;
}

SpectrumAxisMeta spectrumAxisMeta(SpectrumKind kind, bool derivative) {
    switch (kind) {
    case SpectrumKind::Nmr:
        return {"ppm", tr("核の重み（任意単位）"), true};
    case SpectrumKind::Raman:
        return {"cm⁻¹", "Å⁴/amu", true};
    case SpectrumKind::Ord:
        return {"nm", "βiso / a.u. (GIAO)", false};
    case SpectrumKind::Ecd:
        return {"eV", "R / 10⁻⁴⁰ esu² cm²", false};
    case SpectrumKind::Epr:
        return {"mT", derivative ? tr("一次微分（任意単位）") : tr("吸収（任意単位）"), false};
    case SpectrumKind::Ir:
        return {"cm⁻¹", "km/mol", true};
    case SpectrumKind::Uv:
        return {"eV", tr("振動子強度"), false};
    }
    return {};
}

QJsonObject tmsShieldingReference(const ResultData &result) {
    if (result.frames.isEmpty() || result.frames.last().molecule.atomCount() != 17 ||
        (result.spinMultiplicity && *result.spinMultiplicity != 1))
        fail(tr("TMS（Si(CH₃)₄）の構造と遮蔽定数を含む計算ログを選んでください。"));
    const auto &molecule = result.frames.last().molecule;
    const Topology topology(molecule);
    QMap<QString, int> counts;
    for (int i = 0; i < molecule.atomCount(); ++i) {
        const auto &atom = molecule.atomAt(i);
        QMap<QString, int> neighbors;
        for (int j : topology.neighbors(i))
            ++neighbors[molecule.atomAt(j).element];
        if (atom.ghost || atom.charge || atom.radical ||
            (atom.element == "Si"  ? neighbors != QMap<QString, int>{{"C", 4}}
             : atom.element == "C" ? neighbors != QMap<QString, int>{{"Si", 1}, {"H", 3}}
             : atom.element == "H" ? neighbors != QMap<QString, int>{{"C", 1}}
                                   : true))
            fail(tr("TMS（Si(CH₃)₄）の構造と遮蔽定数を含む計算ログを選んでください。"));
        ++counts[atom.element];
    }
    if (counts != QMap<QString, int>{{"Si", 1}, {"C", 4}, {"H", 12}})
        fail(tr("TMS（Si(CH₃)₄）の構造と遮蔽定数を含む計算ログを選んでください。"));
    QSet<int> atoms;
    QMap<QString, double> sums;
    QMap<QString, int> shieldings;
    for (const auto &row : result.shielding) {
        const int index = row.atom - 1;
        if (index < 0 || index >= molecule.atomCount() || atoms.contains(index) ||
            row.element != molecule.atomAt(index).element || !std::isfinite(row.isotropic))
            fail(tr("TMSの基準には、水素12個・炭素4個すべての有効な遮蔽定数が必要です。"));
        atoms.insert(index);
        sums[row.element] += row.isotropic;
        ++shieldings[row.element];
    }
    if (shieldings["H"] != 12 || shieldings["C"] != 4)
        fail(tr("TMSの基準には、水素12個・炭素4個すべての有効な遮蔽定数が必要です。"));
    return {{"1H", sums["H"] / 12}, {"13C", sums["C"] / 4}};
}

double nmrDisplayWidth(const QString &nucleus, bool coupling, double protonMHz) {
    if (!std::isfinite(protonMHz) || protonMHz < 10 || protonMHz > 2000)
        fail(tr("測定周波数は10〜2000 MHzにしてください。"));
    return nucleus == "13C" ? .1
           : coupling       ? std::round(std::max(.0005, 1.2 / protonMHz) * 10000) / 10000
                            : .05;
}

QString eprIsotope(const QString &element) {
    static const QMap<QString, QString> isotopes{{"H", "1H"},    {"C", "13C"},  {"N", "14N"},   {"O", "17O"},
                                                 {"F", "19F"},   {"P", "31P"},  {"Si", "29Si"}, {"S", "33S"},
                                                 {"Cl", "35Cl"}, {"Br", "79Br"}};
    return isotopes.value(element);
}

QJsonArray eprNuclei(const ResultData &result) {
    if (!result.epr.gshiftPpt)
        fail(tr("ESRには完全なg・Aテンソルが必要です。"));
    const Mat g = tensorFromArray(*result.epr.gshiftPpt) * .001 + Mat::Identity() * FreeElectronG;
    QJsonArray rows;
    for (const auto &h : result.epr.hyperfine) {
        const Mat a = tensorFromArray(h.tensorMhz);
        rows.append(QJsonObject{{"atom", h.atom},
                                {"element", h.element},
                                {"tensor_mhz", tensorJson(h.tensorMhz)},
                                {"isotope", eprIsotope(h.element)},
                                {"isotropic_mhz", (a * g / FreeElectronG).trace() / 3}});
    }
    return rows;
}

SpectrumData calculateSpectrum(const ResultData &result, const QJsonObject &p) {
    const auto kind = parseSpectrumKind(p["kind"].toString());
    if (!kind)
        fail(tr("対応していないスペクトルの種類です。"));
    SpectrumData out;
    out.parameters = p;
    spectrumWidth(p);
    collectPeaks(result, *kind, out);
    if (out.sticks.size() > 4096)
        fail(tr("スペクトルは4096本までのピークに対応します。"));
    broaden(out, *kind);
    return out;
}

QJsonObject spectrumContributions(const ResultData &result) {
    QJsonObject spectra;
    const auto addKind = [&](SpectrumKind kind) {
        SpectrumData s;
        s.parameters = {{"kind", spectrumKindName(kind)}};
        bool ok = true;
        if (kind == SpectrumKind::Ir)
            extractIrPeaks(result, s);
        else if (kind == SpectrumKind::Uv)
            extractUvPeaks(result, s);
        else if (kind == SpectrumKind::Raman)
            ok = extractRamanPeaks(result, s, false);
        else if (kind == SpectrumKind::Ecd)
            ok = extractEcdPeaks(result, s, false);
        if (ok && !s.peaks.isEmpty())
            spectra[spectrumKindName(kind)] = s.peaks;
    };
    for (const auto kind : {SpectrumKind::Ir, SpectrumKind::Raman, SpectrumKind::Uv, SpectrumKind::Ecd})
        addKind(kind);
    if (!result.spinMultiplicity || *result.spinMultiplicity == 1) {
        QJsonArray shielding;
        for (const auto &row : result.shielding)
            if (std::isfinite(row.isotropic))
                shielding.append(
                    QJsonObject{{"atom", row.atom}, {"element", row.element}, {"isotropic", row.isotropic}});
        if (!shielding.isEmpty())
            spectra["shielding"] = shielding;
    }
    return spectra;
}

SpectrumData averagedSpectrum(const QJsonArray &members, const QJsonObject &p) {
    const auto kind = parseSpectrumKind(p["kind"].toString());
    if (!kind || (*kind != SpectrumKind::Ir && *kind != SpectrumKind::Raman && *kind != SpectrumKind::Uv &&
                  *kind != SpectrumKind::Ecd && *kind != SpectrumKind::Nmr))
        fail(tr("配座平均はIR・通常ラマン・UV–Vis・ECD・NMRに対応します。"));
    const QString key = *kind == SpectrumKind::Nmr ? "shielding" : spectrumKindName(*kind);
    QJsonArray included, omitted;
    double total = 0;
    for (const auto &value : members) {
        const auto member = value.toObject();
        const double weight = member["weight"].toDouble();
        if (!(weight > 0) || !std::isfinite(weight))
            continue; // A duplicate of another conformer.
        if (member["spectra"].toObject()[key].toArray().isEmpty()) {
            omitted.append(member["name"]);
            continue;
        }
        included.append(member);
        total += weight;
    }
    if (included.isEmpty())
        fail(tr("この種類のスペクトルのデータを持つ配座がありません。"));
    SpectrumData out;
    QJsonArray conformers;
    if (*kind != SpectrumKind::Nmr) {
        out.parameters = p;
        spectrumWidth(p);
        applyAxisMeta(out, *kind);
    }
    QMap<int, ResultShielding> shielding; // The mean of each atom.
    for (const auto &value : included) {
        const auto member = value.toObject();
        const double fraction = member["weight"].toDouble() / total;
        conformers.append(QJsonObject{{"name", member["name"]}, {"weight", fraction}});
        const auto rows = member["spectra"].toObject()[key].toArray();
        QSet<int> atoms;
        for (const auto &row : rows) {
            auto peak = row.toObject();
            if (*kind == SpectrumKind::Nmr) {
                const int atom = peak["atom"].toInt();
                const auto el = peak["element"].toString();
                if (conformers.size() == 1)
                    shielding[atom] = ResultShielding{atom, el, 0.};
                if (!shielding.contains(atom) || shielding[atom].element != el || atoms.contains(atom))
                    fail(tr("配座の間でNMR遮蔽定数の原子が一致しません。"));
                atoms.insert(atom);
                shielding[atom].isotropic += fraction * required(peak, "isotropic");
                continue;
            }
            const double x = required(peak, "x"), weight = fraction * required(peak, "weight");
            peak["weight"] = weight;
            peak["conformer"] = member["name"];
            out.peaks.append(peak);
            out.sticks.append({x, weight});
        }
        if (*kind == SpectrumKind::Nmr && atoms.size() != shielding.size())
            fail(tr("配座の間でNMR遮蔽定数の原子が一致しません。"));
    }
    if (*kind == SpectrumKind::Nmr) {
        // Fast exchange: one line per atom at the population-weighted mean shielding.
        ResultData ensemble;
        for (const auto &row : std::as_const(shielding))
            ensemble.shielding.append(row);
        out = calculateSpectrum(ensemble, p);
    } else {
        if (out.sticks.size() > 32768)
            fail(tr("配座平均スペクトルは32768本までのピークに対応します。"));
        broaden(out, *kind);
    }
    out.parameters["conformers"] = conformers;
    out.parameters["omitted"] = omitted;
    return out;
}

QByteArray spectrumCsv(const SpectrumData &s) {
    // The sticks of an averaged spectrum name their conformer in a last column.
    const bool conformers = std::any_of(s.peaks.begin(), s.peaks.end(), [](const auto &peak) {
        return peak.toObject().contains("conformer");
    });
    QByteArray text = conformers ? "type,atom,mode,x,weight,conformer\n" : "type,atom,mode,x,weight\n";
    for (const auto &value : s.peaks) {
        const auto p = value.toObject();
        text += "peak," + (p.contains("atom") ? QByteArray::number(p["atom"].toInt()) : QByteArray()) + ',' +
                (p.contains("mode") ? QByteArray::number(p["mode"].toInt()) : QByteArray()) + ',' +
                QByteArray::number(p["x"].toDouble(), 'g', 16) + ',' +
                QByteArray::number(p["weight"].toDouble(), 'g', 16);
        if (conformers)
            text += ",\"" + p["conformer"].toString().replace('"', "\"\"").toUtf8() + '"';
        text += '\n';
    }
    for (const auto &point : s.curve)
        text += "curve,,," + QByteArray::number(point.x(), 'g', 16) + ',' +
                QByteArray::number(point.y(), 'g', 16) + (conformers ? ",\n" : "\n");
    return text;
}
} // namespace mf
