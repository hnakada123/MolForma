// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "model/document.h"
#include "results/result_types.h"
#include <array>
#include <limits>

namespace mf {
struct SurfaceTriangle {
    Vec a, b, c;
    bool positive = true;
    // Unit normals at a, b and c from the gradient of the field, pointing out of the lobe, for
    // smooth shading; zero when unknown (the face normal is used then).
    Vec na = Vec::Zero(), nb = Vec::Zero(), nc = Vec::Zero();
};
struct ResultFrame {
    Document molecule;
    QString label;
    bool bondsInferred = false;
};
// Ensures covalent-distance bonds are inferred on a result frame at most once.
void ensureFrameBonds(ResultFrame &frame);
// Returns a copy (or the frame's molecule if already inferred) guaranteed to have bonds.
Document frameWithBonds(const ResultFrame &frame);
struct ResultEnergy {
    QString method;
    double hartree = 0;
    int line = 0;
};
struct ResultOrbital {
    QString symmetry, spin;
    double energy = 0, occupation = 0;
    // The molecular orbital's number within its spin, counted from 1 as NWChem and MOLDEN do (a log
    // prints only some orbitals, from "Vector N").
    int number = 0;
};
struct ResultMode {
    double frequency = 0, intensity = std::numeric_limits<double>::quiet_NaN();
    QVector<Vec> displacement;
};
// One amplitude of an excited state, as NWChem prints those above 0.05: from an occupied orbital to a
// virtual one (their numbers within the spin, counted from 1 like ResultOrbital::number; a frozen core
// does not shift them). spin is "alpha" / "beta", or empty for restricted states. An X amplitude
// (excitation), or a Y one (deexcitation); Tamm–Dancoff states have X only.
struct ResultContribution {
    int from = 0, to = 0;
    QString spin;
    double coefficient = 0;
    bool deexcitation = false;
};
// One TDDFT excited state. spin is "singlet" / "triplet", or empty for unrestricted states.
struct ResultExcitation {
    static constexpr int maxContributions = 50;
    int root = 0;
    QString spin, symmetry;
    double ev = 0, oscillator = 0, s2 = std::numeric_limits<double>::quiet_NaN();
    // The largest amplitudes (at most maxContributions) in NWChem's order; none when the log ends
    // within them.
    QVector<ResultContribution> contributions = {};
};
// One DRIVER optimization step ("@" lines): energy / Hartree, gradients / Hartree·Bohr⁻¹, steps / Bohr.
struct ResultStep {
    int step = 0;
    double energy = 0, deltaE = 0, gmax = 0, grms = 0, xrms = 0, xmax = 0, seconds = 0;
    bool operator==(const ResultStep &) const = default;
};
enum class ResultOutcome { NotApplicable, Incomplete, Normal, Error };
// A bond index of this size or more (in magnitude) is listed as a bond; the reader keeps at most
// maxBondIndices atom pairs of a log.
inline constexpr double NotableBondIndex = .05;
inline constexpr int maxBondIndices = 20000;
struct ResultData {
    ResultOutcome outcome = ResultOutcome::NotApplicable;
    QString source, format, status, log;
    QStringList warnings;
    QVector<ResultFrame> frames;
    QVector<ResultEnergy> energies;
    QVector<ResultOrbital> orbitals;
    QVector<ResultMode> modes;
    QVector<ResultExcitation> excitations;
    QVector<ResultStep> steps; // Steps of the last optimization in the log.
    // Typed summaries produced by result readers (boundary JSON export lives in resultPropertiesJson()).
    std::optional<ResultFinalEnergy> finalEnergy;
    std::optional<ResultBsse> bsse;
    ResultOptimizationInfo optimization;
    QVector<ResultThermochemistry> thermochemistry;
    std::optional<ResultSolvation> solvation;
    std::optional<double> spinMultiplicity;
    QVector<ResultScanPoint> scan;
    std::optional<ResultNeb> neb;
    std::optional<ResultIrc> irc;
    std::optional<QString> bundleName;
    std::optional<NmrDisplay> nmrDisplay;
    std::optional<ResultDipole> dipole;
    std::optional<ResultPolarizability> polarizability;
    ResultPopulation population;
    QVector<ResultShielding> shielding;
    QVector<ResultSpinSpin> spinspin;
    ResultEpr epr;
    std::optional<ResultTddftInfo> tddft;
    QVector<ResultEcd> ecd;
    QVector<ResultOrd> ord;
    QVector<ResultRaman> raman;
    std::optional<double> ramanWavelengthNm;
    Document vibrationGeometry;
    QVector<SurfaceTriangle> surface;
    QVector<int> datasets;
    std::array<int, 3> grid{};
    QVector<double> values; // Selected CUBE dataset; bounded to two million values.
    Vec gridOrigin = Vec::Zero();
    Mat gridAxes = Mat::Identity();
    int dataset = 0;
    double isovalue = .03, minimum = 0, maximum = 0;
    bool orbitalBasis = false;
    int selectedOrbital = -1, orbitalFrame = -1, orbitalDivisions = 40;
    QString orbitalError, orbitalNormalization, normalizationRequest = "auto";
};
// Parsing/meshing is bounded and runs in a cancellable native process in the UI. With a cache folder
// (the result loader's, for its session), a CUBE or MOLDEN file read before is not parsed again for
// another dataset, orbital or isovalue, nor an orbital evaluated again for another isovalue.
ResultData readResult(const QString &path, double isovalue = .03, int dataset = 0, int orbital = -1,
                      const QString &normalization = "auto", int orbitalDivisions = 40,
                      const QString &cacheFolder = {});
// A term of a combination of CUBE files: factor × a dataset of a CUBE file.
struct CubeTerm {
    QString path;
    double factor = 1;
    int dataset = 0;
};
// Writes the sum of the terms to output, a Gaussian CUBE with one dataset: a difference density
// ρ(AB) − ρ(A) − ρ(B) is +1 × AB, −1 × A, −1 × B. The files must share their grid (points, origin and
// spacing); the atoms written are those of the first. Fails otherwise, or when output is one of them.
void combineCubes(const QVector<CubeTerm> &terms, const QString &output);
void saveResultData(const QString &path, const ResultData &data);
ResultData loadResultData(const QString &path);
int resultWorker(const QString &request, const QString &response);
// The process of a result loader's worker: with the request and response paths as arguments
// (--result-worker <request> <response>), or started ahead of its request (--result-worker-ready) and
// given them as a JSON line on standard input; the end of input ends it. Its exit code, or -1 when
// argv starts neither (prepare runs once the application exists, e.g. for the translations).
int resultWorkerMain(int argc, char **argv, void (*prepare)() = nullptr);
Document resultModeGeometry(const ResultData &data, int mode, double phase, double amplitude);
// Translations and rotations among the normal modes: the 6 (linear: 5, atom: 3) modes with the
// smallest |frequency| of a complete 3N-mode set. Other mode sets are all treated as vibrations.
QVector<bool> resultRigidModes(const ResultData &data);
// How an NWChem log ended: "normal" (the termination marker), "incomplete" (no marker: running,
// stopped or cut short) or "error"; empty for other files, whose outcome is not judged.
QString resultOutcome(const ResultData &data);
} // namespace mf
