// SPDX-License-Identifier: GPL-2.0-or-later
#include "results/nwchem_log.h"
#include "foundation/i18n.h"
#include "model/geometry.h"
#include "model/numbers.h"
#include "model/units.h"
#include "results/result_parsing.h"
#include <QRegularExpression>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <vector>

namespace mf {
using namespace result_detail;
void readNwchemResult(ResultData &result, QByteArrayView bytes) {
    result.format = "NWChem";
    result.log = QString::fromUtf8(bytes.last(std::min(qsizetype(128 * 1024), bytes.size())));
    if (bytes.size() > 128 * 1024)
        result.log.prepend(tr("…末尾128 KiBを表示しています。\n"));
    NwchemLog log(&result);
    for (qsizetype begin = 0; begin < bytes.size();) {
        const auto end = bytes.indexOf('\n', begin);
        auto line = bytes.sliced(begin, (end < 0 ? bytes.size() : end) - begin);
        if (line.endsWith('\r'))
            line = line.chopped(1);
        log.addBytes(line);
        begin = end < 0 ? bytes.size() : end + 1;
    }
    log.finish();
}

// "Total SCF energy = -76.02" (DFT, MP2, CCSD, CCSD(T)): the method in upper case and the energy / Hartree.
struct NwchemTotalEnergy {
    QString method;
    double hartree = 0;
};

namespace {
// Whether a line has the word "energy", in any case of its letters (total energies are found so).
bool hasEnergyWord(QByteArrayView line) {
    static constexpr char word[] = "energy";
    for (qsizetype i = 0; i + 6 <= line.size(); ++i) {
        qsizetype k = 0;
        while (k < 6 && (line[i + k] | 0x20) == word[k])
            ++k;
        if (k == 6)
            return true;
    }
    return false;
}

// The total energy of a line that prints one with a number that reads; a line is matched once, for the
// energy summary, the progress and the result.
std::optional<NwchemTotalEnergy> totalEnergy(const QString &line) {
    static const QRegularExpression total(
        R"(\bTotal\s+(SCF|DFT|MP2|CCSD(?:\(T\))?)\s+energy\s*[:=]?\s*([-+0-9.eEdD]+))",
        QRegularExpression::CaseInsensitiveOption);
    if (!line.contains(u"energy", Qt::CaseInsensitive))
        return std::nullopt;
    const auto m = total.match(line);
    if (!m.hasMatch())
        return std::nullopt;
    const auto hartree = resultNumber(m.captured(2));
    if (!hartree)
        return std::nullopt;
    return NwchemTotalEnergy{m.captured(1).toUpper(), *hartree};
}

// NWChem's last line, with the times of the run: "Total times  cpu:        1.2s     wall:        3.4s".
bool closingLine(const QString &line) {
    return line.contains(u"Total times  cpu:");
}

std::optional<double> closingWallSeconds(const QString &line) {
    static const QRegularExpression times(R"(Total times\s+cpu:\s*[0-9.]+s\s+wall:\s*([0-9.]+)s)");
    const auto m = times.match(line);
    bool ok = false;
    const double seconds = m.hasMatch() ? m.captured(1).toDouble(&ok) : 0;
    return ok ? std::optional(seconds) : std::nullopt;
}

// The lines of a DRIVER optimization that the progress reads, besides those of the energy summary: its
// heading, its steps ("@"), its thresholds and its verdict.
bool optimizationLine(QByteArrayView line) {
    return line.startsWith('@') || line.contains("threshold") || line.contains("Optimization converged") ||
           line.contains("NWChem Geometry Optimization");
}

// Safely parses a finite integer without throwing or NaN->int UB.
int safeInt(QStringView text, int fallback = 0) {
    const auto n = resultNumber(text);
    if (!n || !std::isfinite(*n) || *n < -1e9 || *n > 1e9)
        return fallback;
    return int(*n);
}

// Display text only; the outcome is stored separately from the translated status.
const char *const IncompleteStatus = QT_TR_NOOP("正常終了マーカーなし（実行中・中断・不完全なログの可能性）"),
                  *const ErrorStatus = QT_TR_NOOP("NWChemエラー: %1"),
                  *const MessageStatus = QT_TR_NOOP("エラー・未収束メッセージあり（ログを確認）"),
                  *const NormalStatus =
                      QT_TR_NOOP("正常終了マーカーあり（各taskの結果は「概要」とログで確認）");

// A DRIVER step ("@ 3 -76.02 -1.2D-05 0.0003 ..."), and the thresholds printed before the steps.
const QRegularExpression &stepLine() {
    static const QRegularExpression pattern(R"(^@\s+(\d+)((?:\s+\S+){7})\s*$)");
    return pattern;
}

const QRegularExpression &thresholdLine() {
    static const QRegularExpression pattern(
        R"(^\s*(?:maximum|rms) (?:gradient|cartesian step) threshold\s+\((gmax|grms|xmax|xrms)\)\s*=\s*(\S+))");
    return pattern;
}

ResultStep resultStep(const QRegularExpressionMatch &m) {
    const auto columns = words(m.captured(2));
    return {m.captured(1).toInt(), logNumber(columns[0]), logNumber(columns[1]), logNumber(columns[2]),
            logNumber(columns[3]), logNumber(columns[4]), logNumber(columns[5]), logNumber(columns[6])};
}

// The largest amplitudes of an excited state, in the order they had.
void keepLargest(QVector<ResultContribution> &list) {
    if (list.size() <= ResultExcitation::maxContributions)
        return;
    QVector<double> sizes;
    for (const auto &c : std::as_const(list))
        sizes << std::abs(c.coefficient);
    std::sort(sizes.begin(), sizes.end(), std::greater<>());
    const double least = sizes[ResultExcitation::maxContributions - 1];
    QVector<ResultContribution> kept;
    for (const auto &c : std::as_const(list))
        if (std::abs(c.coefficient) >= least && kept.size() < ResultExcitation::maxContributions)
            kept << c;
    list = kept;
}

// A whole number, as the first column of the tables of a log.
bool wholeNumber(const QString &text) {
    static const QRegularExpression index("^\\d+$");
    return index.match(text).hasMatch();
}

// The bond indices of the Mulliken analysis. NWChem prints the whole matrix, eight columns at a time
// with all the rows of each ("  1- 9   0.00972"). Rows and columns are counted here: the two digits
// printed for them are "**" from the 100th atom on.
class BondIndexTable {
  public:
    // A row of the matrix; false for any other line, which ends the table.
    bool add(const QString &line) {
        static const QRegularExpression entry(R"(\s*(\d+|\*+)-\s*(\d+|\*+)\s*(-?\d+\.\d+))");
        QRegularExpressionMatch entries[8];
        int count = 0;
        qsizetype at = 0;
        for (; count < 8; ++count) {
            entries[count] = entry.match(line, at, QRegularExpression::NormalMatch,
                                         QRegularExpression::AnchorAtOffsetMatchOption);
            if (!entries[count].hasMatch())
                break;
            at = entries[count].capturedEnd();
        }
        if (count == 0 || !QStringView(line).mid(at).trimmed().isEmpty())
            return false;
        // The first row again: the next eight columns.
        if (row > 0 && entries[0].capturedView(1) == u"1") {
            if (columns != 8 || (atoms > 0 && row != atoms))
                return valid = false;
            atoms = row;
            row = 0;
            ++block;
        }
        if (++row == 1)
            columns = count;
        if (count != columns || row > maxAtoms || (atoms > 0 && (row > atoms || 8 * block + count > atoms)))
            return valid = false;
        const auto labelled = [](QStringView label, int number) {
            return label.startsWith('*') || label == QString::number(number);
        };
        for (int k = 0; k < count; ++k) {
            const int column = 8 * block + k + 1;
            const auto value = fortranNumber(entries[k].captured(3));
            if (!labelled(entries[k].capturedView(1), row) || !labelled(entries[k].capturedView(2), column) ||
                !value)
                return valid = false;
            if (row >= column)
                continue; // The matrix is symmetric, with zeros on its diagonal.
            ++pairs;
            const Pair pair{row, column, *value};
            if (std::abs(*value) >= NotableBondIndex && notable.size() < maxBondIndices)
                notable << pair;
            if (!large && all.size() == maxBondIndices) {
                large = true;
                all = {};
            }
            if (!large)
                all << pair;
        }
        return true;
    }

    // The table into the population, if all of it was read: every pair, or the notable ones of a
    // large molecule. Returns the number of atoms, 0 for a table that is not complete.
    int store(ResultPopulation &population) const {
        const int count = atoms > 0 ? atoms : row;
        if (!valid || count < 1 || row != count || 8 * block + columns != count ||
            pairs != qint64(count) * (count - 1) / 2)
            return 0;
        auto list = large ? notable : all;
        std::sort(list.begin(), list.end(),
                  [](const Pair &p, const Pair &q) { return p.a != q.a ? p.a < q.a : p.b < q.b; });
        population.bondIndices.clear();
        if (count > 1) {
            population.hasBondIndices = true;
            population.bondIndices.reserve(list.size());
            for (const auto &pair : std::as_const(list))
                population.bondIndices << ResultBondIndex{pair.a, pair.b, pair.value};
        } else
            population.hasBondIndices = false; // An atom has no pairs.
        population.bondIndicesOmitted = large ? (pairs - list.size()) : 0;
        return count;
    }

  private:
    struct Pair {
        int a, b; // Atom numbers from 1, a < b.
        double value;
    };
    QVector<Pair> all, notable; // `all` while the pairs are at most maxBondIndices.
    bool valid = true, large = false;
    int atoms = 0, row = 0, block = 0, columns = 0; // The row and the columns of the last line.
    qint64 pairs = 0;
};

// Line-consuming protocol for multi-line NWChem log sections.
enum class LineAction : uint8_t {
    Ignored,          // Line is not part of this section; keep section active and continue dispatch.
    Consumed,         // Line belongs to this section; keep section active and skip trigger dispatch.
    FinishedConsumed, // Line ends and belongs to this section; erase section and skip trigger dispatch.
    FinishedReplay    // Line ends this section without belonging to it; erase section and replay line.
};

class LogSection {
  public:
    virtual ~LogSection() = default;
    virtual LineAction feed(const QString &line) = 0;
    // Called only when the log ends while this section is still active.
    virtual void finish() {}
};

using SectionList = std::vector<std::unique_ptr<LogSection>>;

// --- 1. Error tracker: rolling 4-line context, errquit messages, fatal error lines ---
class ErrorTracker {
  public:
    void feed(ResultData &r, const QString &line, int lineNumber) {
        static const QRegularExpression error(
            "failed to converge|convergence failure|not converged|MPI_ABORT|An error occurred|"
            "error termination|task.*failed|failed.*task|Calculation failed|There is an error in|"
            "This error has not yet been assigned|This type of error is most commonly associated|"
            "Received an Error in Communication",
            QRegularExpression::CaseInsensitiveOption);
        static constexpr QStringView errorWords[] = {u"fail", u"error", u"converged", u"mpi_abort"};
        static const QRegularExpression code(R"(\s+-?\d+\s*$)");
        // errquit prints its message, framed by dashes, just above "current input line :".
        if (QStringView(line).trimmed().startsWith(u"current input line") && abortMessage.isEmpty())
            for (int j = recent.size() - 1; j >= 0; --j) {
                const auto text = recent[j].trimmed();
                if (text.isEmpty() || text.startsWith(u"----"))
                    continue;
                abortMessage = QString(text).remove(code).left(200);
                fatalFlag = true;
                warn(r, tr("行 %1: NWChemエラー: %2").arg(lineNumber - recent.size() + j).arg(abortMessage));
                break;
            }
        // An NEB that reached its step limit ends normally ("@neb NEB calculation not converged"): told
        // apart as the optimization of the path rather than an error.
        const bool troubled =
            !line.startsWith(u"@neb") &&
            std::any_of(std::begin(errorWords), std::end(errorWords),
                        [&](QStringView word) { return line.contains(word, Qt::CaseInsensitive); });
        if (troubled && error.match(line).hasMatch()) {
            fatalFlag = true;
            if (r.warnings.size() < 30)
                r.warnings << tr("行 %1: %2").arg(lineNumber).arg(line.trimmed().left(250));
        }
    }

    void remember(const QString &line) {
        recent << line;
        if (recent.size() > 4)
            recent.removeFirst();
    }

    bool fatal() const {
        return fatalFlag;
    }
    const QString &abort() const {
        return abortMessage;
    }

  private:
    QStringList recent;
    QString abortMessage;
    bool fatalFlag = false;
};

// --- 2. Coordinate table section ---
class CoordinateSection : public LogSection {
  public:
    CoordinateSection(ResultData &result, double scale, QString label, int startLine, int scanAt,
                      std::function<void(int, int)> onFrame)
        : r(result), scale(scale), label(std::move(label)), startLine(startLine), scanAt(scanAt),
          onFrame(std::move(onFrame)) {}

    LineAction feed(const QString &line) override {
        if (heading < 10) {
            if (++heading == 10 || line.contains(u"----"))
                heading = 10;
            return LineAction::Consumed;
        }
        const auto row = words(line);
        if (row.size() == 6 && wholeNumber(row[0])) {
            bool ok = false;
            const int idx = row[0].toInt(&ok);
            if (ok && idx == d.atomCount() + 1 && idx <= maxAtoms) {
                try {
                    d.addAtom(atom(row[1], point(row, 3, scale)));
                    return LineAction::Consumed;
                } catch (const std::exception &e) {
                    warn(r, QString::fromUtf8(e.what()));
                    d = Document();
                    warn(r, tr("行 %1の不完全な座標表を読み飛ばしました。").arg(startLine));
                    return LineAction::FinishedConsumed;
                }
            }
        }
        const bool blank = line.trimmed().isEmpty();
        const bool complete = !d.isEmpty() && blank;
        if (complete && (r.frames.isEmpty() || r.frames.first().molecule.atomCount() == d.atomCount())) {
            addFrame(r, std::move(d), label);
            if (onFrame)
                onFrame(scanAt, int(r.frames.size()) - 1);
        } else if (!complete)
            warn(r, tr("行 %1の不完全な座標表を読み飛ばしました。").arg(startLine));
        return blank ? LineAction::FinishedConsumed : LineAction::FinishedReplay;
    }

    void finish() override {
        warn(r, tr("行 %1の不完全な座標表を読み飛ばしました。").arg(startLine));
    }

  private:
    ResultData &r;
    double scale = 1;
    QString label;
    int startLine = 0, scanAt = 0, heading = 0;
    Document d;
    std::function<void(int, int)> onFrame;
};

// --- 3. Normal modes & IR intensities ---
class ModeTableSection : public LogSection {
  public:
    ModeTableSection(ResultData &result, QVector<ResultMode> modes) : r(result), modes(std::move(modes)) {}

    LineAction feed(const QString &line) override {
        const int count = 3 * r.vibrationGeometry.atomCount();
        if (blank && line.trimmed().isEmpty())
            return LineAction::Consumed;
        blank = false;
        const auto row = words(line);
        if (row.size() == modes.size() + 1 && row[0] == QString::number(rows + 1)) {
            for (int k = 0; k < modes.size(); ++k) {
                const auto val = resultNumber(row[k + 1]);
                if (!val) {
                    warn(r, tr("未完の振動モード表を読み飛ばしました。"));
                    return LineAction::FinishedConsumed;
                }
                modes[k].displacement[rows / 3][rows % 3] = *val;
            }
            if (++rows < count)
                return LineAction::Consumed;
            r.modes += modes;
            return LineAction::FinishedConsumed;
        }
        warn(r, tr("未完の振動モード表を読み飛ばしました。"));
        return LineAction::FinishedReplay;
    }

    void finish() override {
        warn(r, tr("未完の振動モード表を読み飛ばしました。"));
    }

  private:
    ResultData &r;
    QVector<ResultMode> modes;
    int rows = 0;
    bool blank = true;
};

class IrIntensitySection : public LogSection {
  public:
    explicit IrIntensitySection(ResultData &result) : r(result) {}

    LineAction feed(const QString &line) override {
        ++after;
        const auto row = words(line);
        if (row.size() == 7 && row[2] == "||" && wholeNumber(row[0])) {
            bool ok = false;
            const int n = row[0].toInt(&ok) - 1;
            const auto intensity = resultNumber(row[5]);
            if (ok && n >= 0 && n < 6000 && n < r.modes.size() && intensity)
                r.modes[n].intensity = *intensity;
            return LineAction::Consumed;
        }
        return after <= 3 ? LineAction::Consumed : LineAction::FinishedReplay;
    }

  private:
    ResultData &r;
    int after = 0;
};

class ModeParser {
  public:
    void feed(const QString &line, ResultData &r, SectionList &sections) {
        if (line.contains(u"(Projected Frequencies expressed")) {
            r.modes.clear();
            if (!r.frames.isEmpty())
                r.vibrationGeometry = r.frames.last().molecule;
            return;
        }
        if (QStringView(line).trimmed().startsWith(u"P.Frequency") && !r.vibrationGeometry.isEmpty()) {
            const auto values = words(line).mid(1);
            if (values.size() > 6 || r.modes.size() + values.size() > 3 * r.vibrationGeometry.atomCount()) {
                warn(r, tr("未完の振動モード表を読み飛ばしました。"));
                return;
            }
            QVector<ResultMode> modes;
            modes.reserve(values.size());
            for (const auto &f : values) {
                const auto freq = resultNumber(f);
                if (!freq) {
                    warn(r, tr("未完の振動モード表を読み飛ばしました。"));
                    return;
                }
                modes.append({*freq, std::numeric_limits<double>::quiet_NaN(),
                              QVector<Vec>(r.vibrationGeometry.atomCount(), Vec::Zero())});
            }
            sections.push_back(std::make_unique<ModeTableSection>(r, std::move(modes)));
            return;
        }
        if (line.contains(u"Projected Infra Red Intensities"))
            sections.push_back(std::make_unique<IrIntensitySection>(r));
    }
};

// --- 4. TDDFT excitations & ECD rotatory strength ---
class ExcitationRootSection : public LogSection {
  public:
    ExcitationRootSection(ResultData &result, ResultExcitation state) : r(result), x(std::move(state)) {}

    LineAction feed(const QString &line) override {
        static const QRegularExpression root(
            R"(^\s*Root\s+(\d+)\s+(?:(singlet|triplet)\s+)?(\S+)\s+(-?[\d.]+)\s+a\.u\.\s+(-?[\d.]+)\s+eV)");
        static const QRegularExpression amplitude(
            R"(^\s*Occ\.\s*(\d+)\s+(?:(alpha|beta)\s+)?\S{0,4}\s*---\s*Virt\.\s*(\d+)\s+(?:(alpha|beta)\s+)?)"
            R"(\S{0,4}?\s*(-?\d*\.\d+)(?:\s+([XY]))?\s*$)");

        if (block <= Within && line.contains(u"Virt.")) {
            if (const auto m = amplitude.match(line); m.hasMatch()) {
                block = Within;
                if (const double coefficient = logNumber(m.captured(5)); std::isfinite(coefficient))
                    x.contributions << ResultContribution{m.captured(1).toInt(), m.captured(3).toInt(),
                                                          m.captured(2), coefficient, m.captured(6) == "Y"};
                if (x.contributions.size() >= 8 * ResultExcitation::maxContributions)
                    keepLargest(x.contributions);
                return LineAction::Consumed;
            }
        }
        if (block == Within || block == Closing) {
            const auto after = QStringView(line).trimmed();
            block = after.isEmpty() ? Closing : After;
            if (after.startsWith(u"Occ.") || (block == After && QStringView(u"Occ.").startsWith(after)))
                x.contributions.clear(); // An amplitude cut short.
            if (block == Closing)
                return LineAction::Consumed;
            commit();
            return LineAction::FinishedReplay;
        }
        if (--left < 0 || (line.contains(u"Root") && root.match(line).hasMatch())) {
            commit();
            return LineAction::FinishedReplay;
        }
        if (line.contains(u"Magnetic Transition Dipole (Length)")) {
            gauge = "length";
            return LineAction::Consumed;
        }
        if (line.contains(u"Rotatory Strength (1E-40 esu**2cm**2):")) {
            rotation = logNumber(words(line).last());
            return LineAction::Consumed;
        }
        if (line.contains(u"<S2> =")) {
            x.s2 = logNumber(words(line).value(2));
            return LineAction::Consumed;
        }
        if (line.contains(u"Dipole Oscillator Strength")) {
            x.oscillator = logNumber(words(line).last());
            return LineAction::Consumed;
        }
        // Leave other lines (e.g., Temperature/Multipole after a synthetic Root with no amplitudes) visible.
        return LineAction::Ignored;
    }

    void finish() override {
        if (block == Within || block == Closing)
            x.contributions.clear(); // The log ends inside amplitudes.
        commit();
    }

  private:
    enum BlockState : uint8_t { Before, Within, Closing, After };

    void commit() {
        keepLargest(x.contributions);
        if (std::isfinite(x.ev)) {
            if (std::isfinite(rotation) && gauge == "length")
                r.ecd.append(ResultEcd{x.root, x.spin, x.ev, rotation, "1e-40 esu^2 cm^2", gauge,
                                       int(r.excitations.size())});
            r.excitations << x;
        }
    }

    ResultData &r;
    ResultExcitation x;
    double rotation = qQNaN();
    QString gauge;
    int left = 80;
    BlockState block = Before;
};

class ExcitationParser {
  public:
    void feed(const QString &line, ResultData &r, SectionList &sections) {
        static const QRegularExpression root(
            R"(^\s*Root\s+(\d+)\s+(?:(singlet|triplet)\s+)?(\S+)\s+(-?[\d.]+)\s+a\.u\.\s+(-?[\d.]+)\s+eV)");
        static const QRegularExpression electrons(R"(^\s*(Alpha|Beta) electrons\s*:\s*(\d+)\s*$)");
        if (line.contains(u"electrons :")) {
            if (const auto m = electrons.match(line); m.hasMatch())
                (m.captured(1) == "Alpha" ? alphaElectrons : betaElectrons) = m.captured(2).toInt();
        }
        if (line.contains(u"Root") && r.excitations.size() < 2000) {
            if (const auto m = root.match(line); m.hasMatch()) {
                ResultExcitation x{m.captured(1).toInt(), m.captured(2), m.captured(3),
                                   logNumber(m.captured(5))};
                if (x.root == 1 &&
                    std::any_of(r.excitations.begin(), r.excitations.end(),
                                [&](const auto &e) { return e.root == 1 && e.spin == x.spin; })) {
                    r.excitations.clear(); // A later TDDFT task replaces the earlier one.
                    r.ecd.clear();
                    r.tddft.reset();
                }
                if (alphaElectrons >= 0 && betaElectrons >= 0)
                    r.tddft = ResultTddftInfo{alphaElectrons, betaElectrons};
                sections.push_back(std::make_unique<ExcitationRootSection>(r, std::move(x)));
            }
        }
    }

  private:
    int alphaElectrons = -1, betaElectrons = -1;
};

// --- 5. Charges & bond indices (Mulliken, BondIndexTable, Valency, ESP/RESP) ---
class MullikenSection : public LogSection {
  public:
    explicit MullikenSection(ResultData &result) : r(result) {}

    LineAction feed(const QString &line) override {
        static const QRegularExpression atomRow(R"(^\s*(\d+)\s+([A-Za-z]{1,3}\w*)\s+(\S+)\s+(\S+)\s*$)");
        if (--left >= 0) {
            if (line.trimmed().isEmpty() && charges.isEmpty())
                return LineAction::Consumed;
            if (const auto m = atomRow.match(line);
                m.hasMatch() && m.captured(1).toInt() == charges.size() + 1) {
                charges << logNumber(m.captured(3)) - logNumber(m.captured(4));
                return LineAction::Consumed;
            }
        }
        finish();
        return LineAction::FinishedReplay;
    }

    void finish() override {
        if (!charges.isEmpty())
            r.population.mulliken = charges;
    }

  private:
    ResultData &r;
    QVector<double> charges;
    int left = 1 + maxAtoms;
};

class BondIndexSection : public LogSection {
  public:
    BondIndexSection(ResultData &result, int &bondAtomsOut) : r(result), bondAtoms(bondAtomsOut) {}

    LineAction feed(const QString &line) override {
        if ((!rows || blank == 0) && table.add(line)) {
            rows = true;
            blank = 0;
            return LineAction::Consumed;
        }
        if (line.trimmed().isEmpty() && ++blank <= 2)
            return LineAction::Consumed;
        if (rows && line.contains(u"Large bond indices")) {
            bondAtoms = table.store(r.population);
            return LineAction::FinishedConsumed;
        }
        return LineAction::FinishedReplay;
    }

  private:
    ResultData &r;
    int &bondAtoms;
    BondIndexTable table;
    bool rows = false;
    int blank = 0;
};

class ValencySection : public LogSection {
  public:
    ValencySection(ResultData &result, int expectedAtoms) : r(result), expected(expectedAtoms) {}

    LineAction feed(const QString &line) override {
        const auto row = words(line);
        if ((row.size() != 6 && row.size() != 7) || !wholeNumber(row[0]) ||
            row[0].toInt() != valency.size() + 1)
            return LineAction::FinishedReplay;
        const auto v = fortranNumber(row[row.size() - 5]), f = fortranNumber(row[row.size() - 4]);
        if (!v || !f)
            return LineAction::FinishedReplay;
        valency << *v;
        free << *f;
        if (valency.size() < expected)
            return LineAction::Consumed;
        r.population.valency = valency;
        r.population.freeElectrons = free;
        return LineAction::FinishedConsumed;
    }

  private:
    ResultData &r;
    int expected = 0;
    QVector<double> valency, free;
};

class EspSection : public LogSection {
  public:
    explicit EspSection(ResultData &result) : r(result) {}

    LineAction feed(const QString &line) override {
        const auto row = words(line);
        if (row.size() < 6 || !wholeNumber(row[0])) {
            if (esp.isEmpty() && --preamble >= 0)
                return LineAction::Consumed;
        } else if (row[0].toInt() == esp.size() + 1 && esp.size() < maxAtoms) {
            esp << logNumber(row[5]);
            if (row.size() >= 7)
                resp << logNumber(row[6]);
            return LineAction::Consumed;
        }
        finish();
        return LineAction::FinishedReplay;
    }

    void finish() override {
        if (!esp.isEmpty()) {
            r.population.esp = esp;
            if (resp.size() == esp.size())
                r.population.resp = resp;
            else
                r.population.resp.clear();
        }
    }

  private:
    ResultData &r;
    QVector<double> esp, resp;
    int preamble = 7;
};

class PopulationParser {
  public:
    void feed(const QString &line, ResultData &r, SectionList &sections) {
        if (line.contains(u"Total      gross population on atoms"))
            sections.push_back(std::make_unique<MullikenSection>(r));
        if (line.contains(u"----- Bond indices -----")) {
            bondAtoms = 0;
            sections.push_back(std::make_unique<BondIndexSection>(r, bondAtoms));
        }
        if (bondAtoms > 0 && line.contains(u"=Mulliken charge") && line.contains(u"Valency"))
            sections.push_back(std::make_unique<ValencySection>(r, bondAtoms));
        if (line.contains(u"Atom") && line.contains(u"Coordinates") && line.contains(u"Charge"))
            sections.push_back(std::make_unique<EspSection>(r));
    }

  private:
    int bondAtoms = 0;
};

// --- 6. EPR (ZORA hyperfine couplings & g-shift tensor; completely independent from NMR) ---
class EprHyperfineSection : public LogSection {
  public:
    EprHyperfineSection(ResultData &result, int atom, QString element)
        : r(result), atom(atom), element(std::move(element)) {}

    LineAction feed(const QString &line) override {
        if (--left < 0)
            return LineAction::FinishedReplay;
        const auto tokens = words(line);
        if (tokens.size() != 6 || !fortranNumber(tokens[0]))
            return LineAction::Consumed;
        for (int k = 3; k < 6; ++k) {
            const auto n = fortranNumber(tokens[k]);
            if (!n)
                return LineAction::FinishedReplay;
            tensor[count++] = *n;
        }
        if (count < 9)
            return LineAction::Consumed;
        const ResultEprHyperfine row{atom, element, tensor};
        bool replaced = false;
        for (auto &existing : r.epr.hyperfine)
            if (existing.atom == atom) {
                existing = row;
                replaced = true;
                break;
            }
        if (!replaced && atom > 0 && r.epr.hyperfine.size() < 4096)
            r.epr.hyperfine.append(row);
        return LineAction::FinishedConsumed;
    }

  private:
    ResultData &r;
    int atom = 0;
    QString element;
    std::array<double, 9> tensor{};
    int count = 0;
    int left = 6;
};

class EprGshiftSection : public LogSection {
  public:
    explicit EprGshiftSection(ResultData &result) : r(result) {}

    LineAction feed(const QString &line) override {
        const auto tokens = words(line);
        if (tokens.size() != 3)
            return LineAction::FinishedReplay;
        for (const auto &token : tokens) {
            const auto n = fortranNumber(token);
            if (!n)
                return LineAction::FinishedReplay;
            tensor[count++] = *n;
        }
        if (count < 9)
            return LineAction::Consumed;
        r.epr.gshiftPpt = tensor;
        return LineAction::FinishedConsumed;
    }

  private:
    ResultData &r;
    std::array<double, 9> tensor{};
    int count = 0;
};

class EprParser {
  public:
    // Returns true when this line was exclusively consumed by EPR (e.g., hyperfine Atom: lines).
    bool feed(const QString &line, ResultData &r, SectionList &sections) {
        if (line.contains(u"NWChem Input Module") || line.contains(u"Task  times") ||
            line.contains(u"Chemical Shielding Tensors")) {
            inHyperfine = false;
            hyperfineAtom = 0;
            hyperfineElement.clear();
            return false;
        }
        if (line.contains(u"ZORA NMR Hyperfine")) {
            inHyperfine = true;
            hyperfineAtom = 0;
            hyperfineElement.clear();
            r.epr.hyperfine.clear();
            return true;
        }
        if (inHyperfine) {
            if (const auto t = QStringView(line).trimmed(); t.startsWith(u"Atom:")) {
                const auto w = words(t);
                hyperfineAtom = w.value(1).toInt();
                hyperfineElement = w.value(2);
                return true;
            }
            if (line.contains(u"Total hyperfine coupling tensor:")) {
                sections.push_back(std::make_unique<EprHyperfineSection>(r, hyperfineAtom, hyperfineElement));
                hyperfineAtom = 0;
                hyperfineElement.clear();
                return true;
            }
        }
        if (line.contains(u"Total g shift Tensor")) {
            inHyperfine = false;
            hyperfineAtom = 0;
            hyperfineElement.clear();
            r.epr.gshiftPpt.reset();
            sections.push_back(std::make_unique<EprGshiftSection>(r));
            return true;
        }
        return false;
    }

  private:
    bool inHyperfine = false;
    int hyperfineAtom = 0;
    QString hyperfineElement;
};

// --- 7. NMR (shielding & indirect spin-spin couplings; own private state only) ---
class NmrParser {
  public:
    void feed(const QString &line) {
        static const QRegularExpression spinPair(
            R"(^\s*Atom\s+(\d+):\s+(\d+-[A-Za-z]+)\s+and\s+Atom\s+(\d+):\s+(\d+-[A-Za-z]+))");
        if (line.contains(u"NWChem Input Module") || line.contains(u"Task  times") ||
            line.contains(u"Total g shift Tensor") || line.contains(u"ZORA NMR Hyperfine")) {
            shieldingAtom = 0;
            shieldingElement.clear();
        }
        if (line.contains(u"Chemical Shielding Tensors")) {
            shielding.clear();
            shieldingAtom = 0;
            shieldingElement.clear();
        }
        if (const auto t = QStringView(line).trimmed(); t.startsWith(u"Atom:")) {
            const auto w = words(t);
            shieldingAtom = w.value(1).toInt();
            shieldingElement = w.value(2);
        }
        if (shieldingAtom > 0 && line.contains(u"isotropic =")) {
            if (shieldingAtom == 1)
                shielding.clear(); // A later NMR calculation replaces the earlier one.
            if (shielding.size() < maxAtoms)
                shielding << ResultShielding{shieldingAtom, shieldingElement,
                                             logNumber(words(line.section('=', 1)).value(0))};
        }
        if (shieldingAtom > 0 && line.contains(u"anisotropy =") && !shielding.isEmpty()) {
            shielding.last().anisotropy = logNumber(words(line.section('=', 1)).value(0));
            shieldingAtom = 0;
        }
        if (line.contains(u"Indirect Spin-Spin Tensors")) {
            spinspin.clear();
            spinPairAtoms.clear();
        }
        if (line.contains(u" and Atom ")) {
            if (const auto m = spinPair.match(line); m.hasMatch())
                spinPairAtoms = {m.captured(1), m.captured(2), m.captured(3), m.captured(4)};
        }
        if (spinPairAtoms.size() == 4 && line.contains(u"Isotropic Spin-Spin Coupling =")) {
            if (spinspin.size() < 20000)
                spinspin << ResultSpinSpin{spinPairAtoms[0].toInt(), spinPairAtoms[2].toInt(),
                                           spinPairAtoms[1], spinPairAtoms[3],
                                           logNumber(words(line.section('=', 1)).value(0))};
            spinPairAtoms.clear();
        }
    }

    void finish(ResultData &r) const {
        if (!shielding.isEmpty())
            r.shielding = shielding;
        if (!spinspin.isEmpty())
            r.spinspin = spinspin;
    }

  private:
    QVector<ResultShielding> shielding;
    QVector<ResultSpinSpin> spinspin;
    int shieldingAtom = 0;
    QString shieldingElement;
    QStringList spinPairAtoms;
};

// --- 8. Response properties (ORD & linear response polarizability) ---
class OrdSection : public LogSection {
  public:
    OrdSection(ResultData &result, double frequency) : r(result), frequency(frequency) {}

    LineAction feed(const QString &line) override {
        if (--left < 0)
            return LineAction::FinishedReplay;
        const auto row = words(line);
        if (row.size() == 4 && count < 9 && row[0].toInt() == count / 3 + 1) {
            for (int k = 1; k < 4; ++k)
                tensor[count++] = logNumber(row[k]);
            return LineAction::Consumed;
        }
        if (count == 9 && line.trimmed().startsWith(u"average:")) {
            const double iso = logNumber(row.value(1)), imaginary = logNumber(row.value(4));
            if (std::isfinite(iso) && imaginary == 0 && r.ord.size() < 2000)
                r.ord.append(ResultOrd{frequency, 45.5633525316 / frequency, iso, tensor, "au", "giao"});
            return LineAction::FinishedConsumed;
        }
        return LineAction::Consumed;
    }

  private:
    ResultData &r;
    double frequency = 0;
    std::array<double, 9> tensor{};
    int count = 0;
    int left = 15;
};

class PolarizabilitySection : public LogSection {
  public:
    PolarizabilitySection(ResultData &result, double &responseFrequency)
        : r(result), responseFrequency(responseFrequency) {}

    LineAction feed(const QString &line) override {
        if (--left < 0) {
            finish();
            return LineAction::FinishedReplay;
        }
        const auto row = words(line);
        if (row.size() == 4 && count <= 6 && (row[0] == "X" || row[0] == "Y" || row[0] == "Z")) {
            for (int k = 1; k < 4; ++k)
                polarizability.tensor[count++] = logNumber(row[k]);
            return LineAction::Consumed;
        }
        if (line.contains(u"Isotropic   =")) {
            polarizability.isotropic = logNumber(words(line.section('=', 1)).value(0));
            hasIsotropic = true;
            return LineAction::Consumed;
        }
        if (line.contains(u"Anisotropic =")) {
            polarizability.anisotropy = logNumber(words(line.section('=', 1)).value(0));
            if (count == 9 && hasIsotropic) {
                finish();
                return LineAction::FinishedConsumed;
            }
            return LineAction::Consumed;
        }
        if (line.contains(u"Frequency  =")) {
            const double freq = logNumber(words(line.section('=', 1)).value(0));
            polarizability.frequency = freq;
            responseFrequency = freq;
            return LineAction::Consumed;
        }
        // Leave unrelated lines visible to other parsers (e.g., BSSE right after polarizability).
        return LineAction::Ignored;
    }

    void finish() override {
        if (count == 9 && hasIsotropic) {
            if (!r.frames.isEmpty())
                polarizability.frameIndex = int(r.frames.size()) - 1;
            r.polarizability = polarizability;
        }
    }

  private:
    ResultData &r;
    double &responseFrequency;
    ResultPolarizability polarizability;
    int count = 0;
    bool hasIsotropic = false;
    int left = 15;
};

class ResponseParser {
  public:
    void feed(const QString &line, ResultData &r, SectionList &sections) {
        if (line.contains(u"NWChem Input Module")) {
            gauge.clear();
            frequency = 0;
        }
        if (line.contains(u"Using GIAO formalism for OptRot"))
            gauge = "giao";
        if (line.trimmed().startsWith(u"Frequency  ="))
            frequency = logNumber(words(line.section('=', 1)).value(0));
        if (line.contains(u"Optical rotation tensor Beta") && gauge == "giao" && frequency > 0)
            sections.push_back(std::make_unique<OrdSection>(r, frequency));
        if (line.contains(u"Linear Response polarizability / au"))
            sections.push_back(std::make_unique<PolarizabilitySection>(r, frequency));
    }

  private:
    QString gauge;
    double frequency = 0;
};

// --- 9. Dipole moment section ---
class DipoleSection : public LogSection {
  public:
    explicit DipoleSection(ResultData &result) : r(result) {}

    LineAction feed(const QString &line) override {
        if (--left < 0) {
            finish();
            return LineAction::FinishedReplay;
        }
        const auto row = words(line);
        if (row.size() >= 5 && row[0] == "1") {
            const auto code = row.mid(1, 3).join("");
            if (code == "100") {
                dipole.au.x() = logNumber(row[4]);
                hasX = true;
            } else if (code == "010") {
                dipole.au.y() = logNumber(row[4]);
                hasY = true;
            } else if (code == "001") {
                dipole.au.z() = logNumber(row[4]);
                hasZ = true;
            }
            if (hasX && hasY && hasZ) {
                finish();
                return LineAction::FinishedConsumed;
            }
            return LineAction::Consumed;
        }
        return LineAction::Ignored;
    }

    void finish() override {
        if (hasX && hasY && hasZ) {
            const double au = std::hypot(dipole.au.x(), dipole.au.y(), dipole.au.z());
            dipole.debye = au * 2.541746473;
            if (!r.frames.isEmpty())
                dipole.frameIndex = int(r.frames.size()) - 1;
            dipole.origin = "nwchem_multipole_origin";
            r.dipole = dipole;
        }
    }

  private:
    ResultData &r;
    ResultDipole dipole;
    bool hasX = false, hasY = false, hasZ = false;
    int left = 11;
};

// --- 10. Thermochemistry, orbitals, Raman, solvation ---
class ThermochemistrySection : public LogSection {
  public:
    ThermochemistrySection(QVector<ResultThermochemistry> &target, double temperature) : out(target) {
        t.temperature = temperature;
    }

    LineAction feed(const QString &line) override {
        if (--left < 0 || (QStringView(line).trimmed().startsWith(u"Temperature") && line.contains('=') &&
                           QStringView(line).trimmed().endsWith('K'))) {
            finish();
            return LineAction::FinishedReplay;
        }
        bool matched = false;
        const auto field = [&](const char *label, std::optional<double> &dest) {
            if (line.contains(label)) {
                dest = logNumber(words(line.section('=', 1)).value(0));
                matched = true;
            }
        };
        field("Zero-Point correction to Energy", t.zpeKcal);
        field("Thermal correction to Energy", t.energyKcal);
        field("Thermal correction to Enthalpy", t.enthalpyKcal);
        field("Total Entropy", t.entropyCal);
        field("Cv (constant volume heat capacity)", t.cvCal);
        field("frequency scaling parameter", t.frequencyScale);
        if (!t.cvCal) {
            field("- Translational", t.entropyTranslationalCal);
            field("- Rotational", t.entropyRotationalCal);
            field("- Vibrational", t.entropyVibrationalCal);
        }
        if (line.contains(u"symmetry #")) {
            t.symmetryNumber = logNumber(line.section('=', -1).remove(')').trimmed());
            matched = true;
        }
        return matched ? LineAction::Consumed : LineAction::Ignored;
    }

    void finish() override {
        if (t.enthalpyKcal && t.entropyCal && out.size() < 20)
            out << t;
    }

  private:
    QVector<ResultThermochemistry> &out;
    ResultThermochemistry t;
    int left = 15;
};

class OrbitalParser {
  public:
    void feed(const QString &line, ResultData &r) {
        static const QRegularExpression orbitalHeader(R"(Final (Alpha |Beta )?Molecular Orbital Analysis)");
        static const QRegularExpression vector(
            R"(^\s*Vector\s+(\d+)\s+Occ=\s*(\S+)\s+E=\s*(\S+)(?:\s+Symmetry=\s*(\S+))?)");
        if (line.contains(u"Spin multiplicity:"))
            r.spinMultiplicity = logNumber(words(line.section(':', 1)).value(0));
        if (line.contains(u"Molecular Orbital Analysis")) {
            if (const auto m = orbitalHeader.match(line); m.hasMatch()) {
                orbitalSpin = m.captured(1).trimmed() == "Beta" ? "Beta" : "Alpha";
                if (orbitalSpin == "Alpha")
                    orbitals.clear();
            }
        }
        if (!orbitalSpin.isEmpty() && line.contains(u"Vector") && orbitals.size() < 20000) {
            if (const auto m = vector.match(line); m.hasMatch())
                orbitals << ResultOrbital{m.captured(4), orbitalSpin, logNumber(m.captured(3)),
                                          logNumber(m.captured(2)), m.captured(1).toInt()};
        }
    }

    void finish(ResultData &r) const {
        if (r.orbitals.isEmpty())
            r.orbitals = orbitals;
    }

  private:
    QString orbitalSpin;
    QVector<ResultOrbital> orbitals;
};

class RamanParser {
  public:
    void feed(const QString &line, ResultData &r) {
        if (line.contains(u"Showing rminfo:"))
            r.raman.clear();
        if (line.trimmed().startsWith(u"rminfo(")) {
            static const QRegularExpression raman(
                R"(^\s*rminfo\(\s*(\d+)\)\s*=\(\s*([^,]+),[^,]+,[^,]+,([^\)]+)\))");
            if (const auto match = raman.match(line); match.hasMatch() && r.raman.size() < 4096)
                r.raman.append(ResultRaman{match.captured(1).toInt(), logNumber(match.captured(2)),
                                           logNumber(match.captured(3))});
        }
    }

    void finish(ResultData &r) const {
        if (r.raman.isEmpty())
            return;
        QSet<int> matched;
        const auto rigid = resultRigidModes(r);
        for (auto &row : r.raman) {
            int best = -1;
            double distance = .02; // Printed Raman/mode frequencies are rounded to 0.01 cm⁻¹.
            for (int j = 0; j < r.modes.size(); ++j) {
                const auto delta = std::abs(r.modes[j].frequency - row.frequency);
                if (!rigid.value(j) && !matched.contains(j) && delta < distance) {
                    best = j;
                    distance = delta;
                }
            }
            if (best >= 0) {
                row.mode = best;
                matched.insert(best);
            }
        }
    }
};

class SolvationParser {
  public:
    void feed(const QString &line) {
        const auto field = [&](const char *label) {
            return logNumber(words(line.section(label, 1).section('=', 1)).value(0));
        };
        if (line.contains(u"gas phase energy ="))
            solvation.gas = field("energy");
        else if (line.contains(u"sol phase energy ="))
            solvation.solution = field("energy");
        if (line.contains(u"fixed-concentration free energy of solvation ="))
            solvation.smdDg = field("solvation");
        if (line.contains(u"total free energy in solvent including G(SMD-CDS) ="))
            solvation.smdTotal = field("G(SMD-CDS)");
    }

    void finish(ResultData &r) const {
        if (!solvation.isEmpty())
            r.solvation = solvation;
    }

  private:
    ResultSolvation solvation;
};

// --- 11. Reaction paths (Scan, NEB, IRC) ---
class NebPathEnergiesSection : public LogSection {
  public:
    NebPathEnergiesSection(int iteration, QVector<double> &target, int &targetIteration)
        : iteration(iteration), out(target), outIteration(targetIteration) {}

    LineAction feed(const QString &line) override {
        const auto row = words(line);
        if (row.size() == 3 && row[0] == "neb:" && row[1] == QString::number(energies.size() + 1)) {
            if (const auto e = resultNumber(row[2]); e && energies.size() < 1000) {
                energies << *e;
                return LineAction::Consumed;
            }
        } else if (energies.isEmpty() && row.size() == 2 && row[1].startsWith(u"---"))
            return LineAction::Consumed;
        finish();
        return LineAction::FinishedReplay;
    }

    void finish() override {
        if (!energies.isEmpty()) {
            out = energies;
            outIteration = iteration;
        }
    }

  private:
    int iteration = 0;
    QVector<double> energies;
    QVector<double> &out;
    int &outIteration;
};

class NebBeadListSection : public LogSection {
  public:
    NebBeadListSection(int iteration, QVector<Document> &pathOut, QVector<double> &energiesOut,
                       int &iterationOut)
        : iteration(iteration), pathOut(pathOut), energiesOut(energiesOut), iterationOut(iterationOut) {}

    LineAction feed(const QString &line) override {
        const auto row = words(line);
        if (heading && row.size() == 1 && row[0].startsWith(u"---")) {
            heading = false;
            return LineAction::Consumed;
        }
        heading = false;
        try {
            if (atoms < 0) {
                if (row.size() != 1 || path.size() >= 1000) {
                    finish();
                    return LineAction::FinishedReplay;
                }
                atoms = integer(row[0], 1, maxAtoms);
                bead = Document();
                energy = qQNaN();
            } else if (!std::isfinite(energy)) {
                if (!line.trimmed().startsWith(u"energy=")) {
                    finish();
                    return LineAction::FinishedReplay;
                }
                energy = number(line.section('=', 1).trimmed());
            } else {
                if (row.size() != 4) {
                    finish();
                    return LineAction::FinishedReplay;
                }
                bead.addAtom(atom(row[0], point(row, 1)));
                if (bead.atomCount() == atoms) {
                    if (!path.isEmpty() && path.first().atomCount() != atoms) {
                        finish();
                        return LineAction::FinishedReplay;
                    }
                    path << std::move(bead);
                    energies << energy;
                    atoms = -1;
                }
            }
        } catch (const std::exception &) {
            finish();
            return LineAction::FinishedReplay;
        }
        return LineAction::Consumed;
    }

    void finish() override {
        if (!path.isEmpty() && path.size() == energies.size()) {
            pathOut = path;
            energiesOut = energies;
            iterationOut = iteration;
        }
    }

  private:
    int iteration = 0;
    QVector<Document> path;
    QVector<double> energies;
    Document bead;
    int atoms = -1;
    double energy = qQNaN();
    bool heading = true;
    QVector<Document> &pathOut;
    QVector<double> &energiesOut;
    int &iterationOut;
};

class PathTracker {
  public:
    int currentScanPoint() const {
        return scanPoint;
    }

    void recordScanEnergy(double hartree) {
        if (scanPoint > 0 && scan.contains(scanPoint)) {
            scan[scanPoint].data.energy = hartree;
            scan[scanPoint].hasEnergy = true;
        }
    }

    void recordScanFrame(int scanAt, int frameIndex) {
        if (scanAt > 0 && scan.contains(scanAt))
            scan[scanAt].data.frame = frameIndex;
    }

    void feed(const QString &line, ResultData &r, SectionList &sections) {
        readScan(line);
        readNeb(line, sections);
        readIrc(line, r);
    }

    void finish(ResultData &r) {
        finishScan(r);
        finishNeb(r);
        finishIrc(r);
    }

  private:
    struct PendingScanPoint {
        ResultScanPoint data;
        bool hasEnergy = false;
    };

    void readScan(const QString &line) {
        static const QRegularExpression scanMark(
            R"(MolForma scan (\d+)/(\d+) ([a-z]+(?: \d+)+) = ([-+.0-9eE]+)(?: and ([a-z]+(?: \d+)+) = ([-+.0-9eE]+))?)");
        if (!line.contains(u"MolForma scan"))
            return;
        if (const auto m = scanMark.match(line); m.hasMatch() && m.captured(1).toInt() > scanPoint) {
            scanPoint = m.captured(1).toInt();
            if (scan.size() < 1000) {
                PendingScanPoint pt;
                pt.data.point = scanPoint;
                pt.data.points = m.captured(2).toInt();
                pt.data.coordinate = m.captured(3);
                pt.data.value = logNumber(m.captured(4));
                if (m.hasCaptured(5)) {
                    pt.data.coordinate2 = m.captured(5);
                    pt.data.value2 = logNumber(m.captured(6));
                }
                scan[scanPoint] = std::move(pt);
            }
        }
    }

    void readNeb(const QString &line, SectionList &sections) {
        if (!line.contains(u"neb") && !line.contains(u"XYZ FILE for bead_list"))
            return;
        const auto tokens = words(line);
        if (tokens.size() == 4 && tokens[0] == "neb:" && tokens[1] == "iteration" && tokens[2] == "#")
            nebIteration = safeInt(tokens[3], nebIteration);
        if (line.contains(u"neb: Initial Path Energy") || line.contains(u"neb: Path Energy #")) {
            const int iteration = line.contains(u"Initial") ? 0 : safeInt(tokens.value(4), 0);
            sections.push_back(
                std::make_unique<NebPathEnergiesSection>(iteration, nebEnergies, nebEnergiesIteration));
        }
        if (line.contains(u"XYZ FILE for bead_list"))
            sections.push_back(std::make_unique<NebBeadListSection>(nebIteration, nebPath, nebPathEnergies,
                                                                    nebPathIteration));
        if (line.startsWith(u"@neb")) {
            static const QRegularExpression step(R"(^@neb\s+(\d+)((?:\s+\S+){9})\s*$)");
            static const QRegularExpression tolerance(R"(^@neb (Gmax|Grms|Xmax|Xrms) tolerance\s*=\s*(\S+))");
            if (const auto m = step.match(line); m.hasMatch() && nebSteps.size() < 20000) {
                const auto columns = words(m.captured(2));
                nebSteps << ResultNebStep{
                    m.captured(1).toInt(), logNumber(columns[0]), logNumber(columns[1]),
                    logNumber(columns[2]), logNumber(columns[3]), logNumber(columns[4]),
                    logNumber(columns[5]), logNumber(columns[6]), logNumber(columns[7])};
            } else if (const auto t = tolerance.match(line); t.hasMatch())
                nebThresholds.set(t.captured(1).toLower(), logNumber(t.captured(2)));
            else if (line.contains(u"NEB calculation not converged"))
                nebConverged = 0;
            else if (line.contains(u"NEB calculation converged"))
                nebConverged = 1;
        }
    }

    void readIrc(const QString &line, const ResultData &r) {
        static const QRegularExpression ircPoint(R"(^&\s+(\d+)((?:\s+\S+){6})\s*$)");
        if (line.contains(u"Forward IRC optimization") || line.contains(u"Backward IRC optimization")) {
            if (ircDirection.isEmpty()) {
                if (!r.energies.isEmpty())
                    irc.tsEnergy = r.energies.last().hartree;
                irc.tsFrame = int(r.frames.size()) - 1;
            }
            ircDirection = line.contains(u"Forward") ? "forward" : "backward";
        }
        ircConverged += line.contains(u"IRC Optimization converged");
        if (line.startsWith('&') && !ircDirection.isEmpty() && ircPoints.size() < 5000) {
            if (const auto m = ircPoint.match(line); m.hasMatch()) {
                const auto columns = words(m.captured(2));
                ircPoints << ResultIrcPoint{ircDirection, m.captured(1).toInt(), logNumber(columns[0]),
                                            logNumber(columns[2]), int(r.frames.size()) - 1};
            }
        }
    }

    void finishScan(ResultData &r) const {
        if (scan.isEmpty())
            return;
        r.scan.clear();
        for (const auto &point : std::as_const(scan))
            if (point.hasEnergy)
                r.scan << point.data;
    }

    void finishNeb(ResultData &r) const {
        if (nebPath.isEmpty() && nebEnergies.isEmpty())
            return;
        ResultNeb neb;
        if (!nebPath.isEmpty()) {
            const bool precise =
                nebEnergiesIteration == nebPathIteration && nebEnergies.size() == nebPath.size();
            double distance = 0;
            for (int k = 0; k < nebPath.size(); ++k) {
                if (k > 0) {
                    double squares = 0;
                    for (int i = 0; i < nebPath[k].atomCount(); ++i)
                        squares +=
                            (nebPath[k].atomAt(i).position - nebPath[k - 1].atomAt(i).position).squaredNorm();
                    distance += std::sqrt(squares);
                }
                addFrame(r, nebPath[k], tr("NEB 像 %1").arg(k + 1));
                neb.points << ResultNebPoint{k + 1, precise ? nebEnergies[k] : nebPathEnergies[k],
                                             int(r.frames.size()) - 1, distance};
            }
            neb.iteration = nebPathIteration;
        } else {
            for (int k = 0; k < nebEnergies.size(); ++k)
                neb.points << ResultNebPoint{k + 1, nebEnergies[k]};
            neb.iteration = nebEnergiesIteration;
            warn(r, tr("NEBの経路の構造はログにありません（入力のnebブロックにprint_shiftを指定すると出力"
                       "されます）。"));
        }
        neb.steps = nebSteps;
        neb.thresholds = nebThresholds;
        if (nebConverged >= 0)
            neb.converged = nebConverged == 1;
        if (nebConverged == 0)
            warn(r, tr("NEBの経路は最大ステップ数までに収束していません。最高点の構造は遷移状態の目安として"
                       "遷移状態探索に使ってください。"));
        r.neb = std::move(neb);
    }

    void finishIrc(ResultData &r) {
        if (ircPoints.isEmpty())
            return;
        irc.points = ircPoints;
        QStringList directions;
        for (const auto *direction : {"forward", "backward"})
            if (std::any_of(ircPoints.begin(), ircPoints.end(),
                            [&](const ResultIrcPoint &p) { return p.direction == direction; }))
                directions << QString::fromLatin1(direction);
        irc.directions = directions;
        irc.complete = ircConverged >= directions.size();
        r.irc = irc;
    }

    QMap<int, PendingScanPoint> scan;
    int scanPoint = 0;
    int nebIteration = 0, nebEnergiesIteration = -1, nebPathIteration = -1, nebConverged = -1;
    QVector<double> nebEnergies, nebPathEnergies;
    QVector<Document> nebPath;
    QVector<ResultNebStep> nebSteps;
    ResultThresholds nebThresholds;
    QString ircDirection;
    int ircConverged = 0;
    QVector<ResultIrcPoint> ircPoints;
    ResultIrc irc;
};
} // namespace

bool nwchemOutputStart(QByteArrayView head) {
    return head.contains("Northwest Computational Chemistry Package") || head.contains("NWChem Input Module");
}

bool nwchemLineReports(const QString &line, NwchemFailure failure) {
    static const auto pattern = [](const char *expression) {
        return QRegularExpression(QString::fromLatin1(expression), QRegularExpression::CaseInsensitiveOption);
    };
    static const QRegularExpression scf = pattern("(?:scf|dft).*?(?:failed to converge|convergence failure|"
                                                  "not converged)|dft energy failed"),
                                    steps = pattern("maximum number of (?:optimization )?steps exceeded|"
                                                    "failed to converge in.*steps|driver:.*too many steps"),
                                    memory = pattern("out of memory|insufficient memory|not enough memory|"
                                                     "ma_alloc.*fail|failed to allocate"),
                                    basis =
                                        pattern("failed opening basis file|error in the specified basis set");
    switch (failure) {
    case NwchemFailure::ScfConvergence:
        return scf.match(line).hasMatch();
    case NwchemFailure::OptimizationLimit:
        return steps.match(line).hasMatch();
    case NwchemFailure::Memory:
        return memory.match(line).hasMatch();
    case NwchemFailure::Basis:
        return basis.match(line).hasMatch();
    }
    return false;
}

bool NwchemEnergySummary::relevant(QByteArrayView line) {
    return hasEnergyWord(line) || line.contains("NWChem Input Module") ||
           line.contains("Frequency Analysis") || line.contains("Raman Analysis") ||
           line.contains("Total times") || line.contains("number of monomers") || line.contains("BSSE error");
}

void NwchemEnergySummary::add(const QString &line) {
    const auto total = totalEnergy(line);
    add(line, total ? &*total : nullptr);
}

void NwchemEnergySummary::add(const QString &line, const NwchemTotalEnergy *total) {
    static const QRegularExpression corrected(R"(^\s*Corrected energy\s*=\s*([-+0-9.eEdD]+)\s*$)");
    static const QRegularExpression supermolecular(R"(^\s*Supermolecular energy\s*=\s*([-+0-9.eEdD]+)\s*$)");
    static const QRegularExpression bsseError(R"(^\s*BSSE error\s*=\s*([-+0-9.eEdD]+)\s*$)");
    static const QRegularExpression monomers(R"(^\s*number of monomers\s*=\s*(\d+)\s*$)");
    const auto read = [](const QString &text, double &value) {
        const auto n = resultNumber(text);
        value = n.value_or(0);
        return n.has_value();
    };
    auto &task = tasks.last();
    double value;
    if (line.contains(u"NWChem Input Module")) {
        if (task.energy || task.frequency || task.raman)
            tasks.append(Task{});
    } else if (line.contains(u"Raman Analysis")) {
        task.raman = true;
    } else if (line.contains(u"NWChem Nuclear Hessian and Frequency Analysis"))
        task.frequency = true;
    else if (closingLine(line)) {
        ended = true;
        if (const auto seconds = closingWallSeconds(line))
            wall = seconds;
    } else if (const auto n =
                   line.contains(u"number of monomers") ? monomers.match(line) : QRegularExpressionMatch();
               n.hasMatch())
        task.monomers = std::min(n.captured(1).toInt(), 1000);
    else if (const auto e = line.contains(u"BSSE error") ? bsseError.match(line) : QRegularExpressionMatch();
             e.hasMatch() && read(e.captured(1), value))
        task.nwchemError = value;
    else if (total) {
        if (!task.energy) {
            task.first = total->hartree;
            task.firstMethod = total->method;
        }
        task.last = total->hartree;
        task.lastMethod = total->method;
        task.energy = true;
        if (task.monomers && task.since.size() < 20000)
            task.since << qMakePair(task.lastMethod, total->hartree);
    } else if (!line.contains(u"energy"))
        return;
    else if (const auto s = supermolecular.match(line); s.hasMatch() && read(s.captured(1), value))
        task.supermolecular = value;
    else if (const auto c = corrected.match(line); c.hasMatch() && read(c.captured(1), value)) {
        task.corrected = value;
        task.error = task.nwchemError;
        task.bsse = true;
        // NWChem 7.3.1 adds the errors of only the first half of the monomers (task_bsse.F sums
        // "do j = 1, nmon, 2" over the 2·nmon monomer energies). After the supermolecule's energy
        // come those of each monomer in its own basis and in the full one, in the same method.
        const auto start = std::find_if(task.since.begin(), task.since.end(), [&](const auto &e) {
            return std::abs(e.second - task.supermolecular) < 1e-9;
        });
        QVector<double> monomer;
        if (start != task.since.end())
            for (auto it = start + 1; it != task.since.end(); ++it)
                if (it->first == start->first)
                    monomer << it->second;
        task.monomerSum = qQNaN();
        if (task.monomers > 0 && monomer.size() == 2 * task.monomers) {
            task.error = task.monomerSum = 0;
            for (int k = 0; k < task.monomers; ++k) {
                task.error += monomer[2 * k] - monomer[2 * k + 1];
                task.monomerSum += monomer[2 * k];
            }
            task.corrected = task.supermolecular + task.error;
        }
        task.since.clear();
    }
}

std::optional<ResultFinalEnergy> NwchemEnergySummary::energy() const {
    for (auto it = tasks.crbegin(); it != tasks.crend(); ++it) {
        if (!it->energy || (it->raman && !it->frequency))
            continue;
        if (it->bsse)
            return ResultFinalEnergy{it->corrected, it->lastMethod, ResultEnergySource::BsseCorrected};
        if (it->frequency)
            return ResultFinalEnergy{it->first, it->firstMethod, ResultEnergySource::FrequencyReference};
        return ResultFinalEnergy{it->last, it->lastMethod, ResultEnergySource::Final};
    }
    return std::nullopt;
}

std::optional<ResultBsse> NwchemEnergySummary::bsse() const {
    for (auto it = tasks.crbegin(); it != tasks.crend(); ++it) {
        if (!it->bsse)
            continue;
        ResultBsse o{it->error, it->supermolecular, it->corrected};
        if (std::abs(it->error - it->nwchemError) > 1e-9)
            o.nwchemError = it->nwchemError;
        if (std::isfinite(it->monomerSum)) {
            o.interaction = it->corrected - it->monomerSum;
            o.interactionUncorrected = it->supermolecular - it->monomerSum;
        }
        return o;
    }
    return std::nullopt;
}

// The state of one reading; NwchemLog only holds it.
class NwchemLog::Reader {
  public:
    explicit Reader(ResultData *data) : result(data) {
        if (result) {
            result->status = tr(IncompleteStatus);
            result->outcome = ResultOutcome::Incomplete;
        }
    }

    void add(const QString &line);
    void addBytes(QByteArrayView line);
    void finish();

    ResultData *result = nullptr;
    NwchemEnergySummary energySummary;
    NwchemOptimization driver;
    int started = 0;
    double energy = std::numeric_limits<double>::quiet_NaN();
    QString energyMethod;

  private:
    int lineNumber = 0;
    bool busy = false;
    bool recognized = false;

    ErrorTracker errorTracker;
    EprParser eprParser;
    NmrParser nmrParser;
    RamanParser ramanParser;
    PathTracker pathTracker;
    SolvationParser solvationParser;
    PopulationParser populationParser;
    ResponseParser responseParser;
    OrbitalParser orbitalParser;
    ModeParser modeParser;
    ExcitationParser excitationParser;
    QVector<ResultThermochemistry> thermochemistry;
    SectionList sections;

    void progress(const QString &line, const NwchemTotalEnergy *total);
    void beginOptimization();
    void read(const QString &line, const NwchemTotalEnergy *total);
    void dispatchTriggers(const QString &line);
    void finishOptimization();
    void finishOutcome();
    void finishEnergy();
};

NwchemLog::NwchemLog(ResultData *data) : reader(std::make_unique<Reader>(data)) {}
NwchemLog::~NwchemLog() = default;
NwchemLog::NwchemLog(NwchemLog &&) noexcept = default;
NwchemLog &NwchemLog::operator=(NwchemLog &&) noexcept = default;
void NwchemLog::add(const QString &line) {
    reader->add(line);
}
void NwchemLog::addBytes(QByteArrayView line) {
    reader->addBytes(line);
}
void NwchemLog::finish() {
    reader->finish();
}
const NwchemEnergySummary &NwchemLog::summary() const {
    return reader->energySummary;
}
int NwchemLog::started() const {
    return reader->started;
}
const NwchemOptimization &NwchemLog::optimization() const {
    return reader->driver;
}
double NwchemLog::energy() const {
    return reader->energy;
}
QString NwchemLog::energyMethod() const {
    return reader->energyMethod;
}
bool NwchemLog::ended() const {
    return reader->energySummary.normalTermination();
}

void NwchemLog::Reader::add(const QString &line) {
    ++lineNumber;
    const auto printed = totalEnergy(line);
    const auto *total = printed ? &*printed : nullptr;
    energySummary.add(line, total);
    progress(line, total);
    if (result)
        read(line, total);
    errorTracker.remember(line);
}

void NwchemLog::Reader::addBytes(QByteArrayView line) {
    // Without a result, only the lines of the energy summary and of the progress are decoded.
    if (!result && !NwchemEnergySummary::relevant(line) && !optimizationLine(line)) {
        ++lineNumber;
        return;
    }
    add(QString::fromUtf8(line));
}

void NwchemLog::Reader::beginOptimization() {
    if (!driver.present || driver.task != started - 1) {
        driver = {};
        driver.task = started - 1;
        driver.present = true;
    }
}

void NwchemLog::Reader::progress(const QString &line, const NwchemTotalEnergy *total) {
    if (line.contains(u"NWChem Input Module")) {
        // NWChem reads the input again before each task; repeated banners start no new task.
        if (started == 0 || busy)
            ++started;
        busy = false;
    } else if (line.contains(u"NWChem Geometry Optimization")) {
        driver = {};
        beginOptimization();
        busy = true;
    } else if (const auto m = line.startsWith('@') ? stepLine().match(line) : QRegularExpressionMatch();
               m.hasMatch()) {
        const auto s = resultStep(m);
        beginOptimization();
        // NWChem repeats the converged step, including step zero of an already stationary structure.
        const bool repeated = !driver.steps.isEmpty() && driver.steps.last() == s;
        if (s.step == 0 && !repeated) {
            driver.steps.clear();
            driver.converged = false;
        }
        while (!driver.steps.isEmpty() && driver.steps.last().step >= s.step)
            driver.steps.removeLast();
        if (std::isfinite(s.energy) && driver.steps.size() < 20000)
            driver.steps << s;
        busy = true;
    } else if (const auto t =
                   line.contains(u"threshold") ? thresholdLine().match(line) : QRegularExpressionMatch();
               t.hasMatch()) {
        beginOptimization();
        driver.thresholds.set(t.captured(1), logNumber(t.captured(2)));
        busy = true;
    } else if (line.contains(u"Optimization converged")) {
        beginOptimization();
        driver.converged = true;
        busy = true;
    } else if (total) {
        energy = total->hartree;
        energyMethod = total->method;
        busy = true;
    } else if (line.contains(u"Frequency Analysis"))
        busy = true;
}

void NwchemLog::Reader::read(const QString &line, const NwchemTotalEnergy *total) {
    auto &r = *result;
    if (!recognized)
        recognized = line.contains(u"NWChem");
    errorTracker.feed(r, line, lineNumber);
    if (total) {
        if (r.energies.size() >= 20000)
            fail(tr("エネルギーの記録数が2万件を超えています。"));
        r.energies << ResultEnergy{total->method, total->hartree, lineNumber};
        pathTracker.recordScanEnergy(total->hartree);
    }
    bool consumed = false;
    for (std::size_t i = 0; i < sections.size();) {
        const auto action = sections[i]->feed(line);
        if (action == LineAction::Consumed) {
            consumed = true;
            break;
        }
        if (action == LineAction::FinishedConsumed) {
            sections.erase(sections.begin() + std::ptrdiff_t(i));
            consumed = true;
            break;
        }
        if (action == LineAction::FinishedReplay) {
            sections.erase(sections.begin() + std::ptrdiff_t(i));
            continue;
        }
        ++i;
    }
    if (!consumed)
        dispatchTriggers(line);
}

void NwchemLog::Reader::dispatchTriggers(const QString &line) {
    auto &r = *result;
    if (eprParser.feed(line, r, sections))
        return;
    nmrParser.feed(line);
    ramanParser.feed(line, r);
    pathTracker.feed(line, r, sections);
    solvationParser.feed(line);
    populationParser.feed(line, r, sections);
    responseParser.feed(line, r, sections);
    orbitalParser.feed(line, r);
    if (line.contains(u"Multipole analysis of the density"))
        sections.push_back(std::make_unique<DipoleSection>(r));
    if (QStringView(line).trimmed().startsWith(u"Temperature") && line.contains('=') &&
        QStringView(line).trimmed().endsWith('K')) {
        const double temp = logNumber(line.section('=', 1).trimmed().chopped(1));
        sections.push_back(std::make_unique<ThermochemistrySection>(thermochemistry, temp));
    }
    if (line.contains(u"Output coordinates in ")) {
        const double scale = line.contains(u"angstroms") ? 1 : line.contains(u"a.u.") ? BohrToAngstrom : 0;
        if (!scale)
            warn(r, tr("未対応の座標単位を読み飛ばしました。"));
        else {
            const int scanAt = pathTracker.currentScanPoint();
            const auto label = scanAt > 0 ? tr("スキャン %1・ログ 行 %2").arg(scanAt).arg(lineNumber)
                                          : tr("ログ 行 %1").arg(lineNumber);
            sections.push_back(std::make_unique<CoordinateSection>(
                r, scale, label, lineNumber, scanAt, [this](int scanIndex, int frameIndex) {
                    pathTracker.recordScanFrame(scanIndex, frameIndex);
                }));
        }
    }
    modeParser.feed(line, r, sections);
    excitationParser.feed(line, r, sections);
}

void NwchemLog::Reader::finish() {
    for (auto &section : sections)
        section->finish();
    sections.clear();
    if (!result)
        return;
    auto &r = *result;
    if (!recognized)
        fail(tr("NWChemの出力ログを認識できません。"));
    finishOptimization();
    orbitalParser.finish(r);
    if (!thermochemistry.isEmpty())
        r.thermochemistry = thermochemistry;
    pathTracker.finish(r);
    nmrParser.finish(r);
    ramanParser.finish(r);
    solvationParser.finish(r);
    finishOutcome();
    finishEnergy();
    // Eagerly infer bonds only for frames accessed directly by consumers; intermediate trajectory
    // frames infer bonds lazily on demand through ensureFrameBonds()/frameWithBonds().
    if (!r.frames.isEmpty())
        ensureFrameBonds(r.frames.last());
    if (r.dipole && r.dipole->frameIndex && *r.dipole->frameIndex >= 0 &&
        *r.dipole->frameIndex < r.frames.size())
        ensureFrameBonds(r.frames[*r.dipole->frameIndex]);
    if (r.polarizability && r.polarizability->frameIndex && *r.polarizability->frameIndex >= 0 &&
        *r.polarizability->frameIndex < r.frames.size())
        ensureFrameBonds(r.frames[*r.polarizability->frameIndex]);
    if (!r.vibrationGeometry.isEmpty() && r.vibrationGeometry.bonds().isEmpty())
        r.vibrationGeometry.inferBonds();
    r.warnings.removeDuplicates();
}

void NwchemLog::Reader::finishOptimization() {
    auto &r = *result;
    r.steps = driver.steps;
    r.optimization = {};
    if (driver.present)
        r.optimization.converged = driver.converged;
    if (!driver.thresholds.isEmpty())
        r.optimization.thresholds = driver.thresholds;
    if (driver.present && driver.converged)
        warn(r, tr("最適化の収束メッセージを検出しました。"));
}

void NwchemLog::Reader::finishOutcome() {
    auto &r = *result;
    const bool ended = energySummary.normalTermination();
    r.outcome = errorTracker.fatal() ? ResultOutcome::Error
                : ended              ? ResultOutcome::Normal
                                     : ResultOutcome::Incomplete;
    if (!errorTracker.abort().isEmpty())
        r.status = tr(ErrorStatus).arg(errorTracker.abort());
    else if (errorTracker.fatal())
        r.status = tr(MessageStatus);
    else if (ended)
        r.status = tr(NormalStatus);
}

void NwchemLog::Reader::finishEnergy() {
    auto &r = *result;
    if (const auto final = energySummary.energy())
        r.finalEnergy = *final;
    if (const auto bsse = energySummary.bsse()) {
        r.bsse = *bsse;
        if (bsse->nwchemError)
            r.warnings << tr("NWChemが出力したBSSE補正量 %1 Eh は一部の単量体の和なので、"
                             "すべての単量体のエネルギーから求めた %2 Eh を使います。")
                              .arg(*bsse->nwchemError, 0, 'f', 9)
                              .arg(bsse->error, 0, 'f', 9);
    }
}

} // namespace mf
