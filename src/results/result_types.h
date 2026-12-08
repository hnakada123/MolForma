// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "model/document.h"
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <array>
#include <optional>

namespace mf {
// Which energy of a log is that of its calculation.
enum class ResultEnergySource : uint8_t {
    Final,              // That of the last task with one.
    FrequencyReference, // That of the reference structure of a frequency task.
    BsseCorrected       // The counterpoise-corrected one.
};

inline QString resultEnergySourceName(ResultEnergySource source) {
    switch (source) {
    case ResultEnergySource::Final:
        return "final";
    case ResultEnergySource::FrequencyReference:
        return "frequency_reference";
    case ResultEnergySource::BsseCorrected:
        return "bsse_corrected";
    }
    return "final";
}

inline ResultEnergySource parseResultEnergySource(QStringView text) {
    if (text == u"frequency_reference")
        return ResultEnergySource::FrequencyReference;
    if (text == u"bsse_corrected")
        return ResultEnergySource::BsseCorrected;
    return ResultEnergySource::Final;
}

// The energy of the calculation ("final_energy", see NwchemEnergySummary::energy).
struct ResultFinalEnergy {
    double hartree = 0;
    QString method; // As the log names it ("DFT", "MP2").
    ResultEnergySource source = ResultEnergySource::Final;
    bool operator==(const ResultFinalEnergy &) const = default;
};

// The last counterpoise correction (Hartree).
struct ResultBsse {
    double error = 0, supermolecular = 0, corrected = 0;
    std::optional<double> nwchemError = std::nullopt, interaction = std::nullopt,
                          interactionUncorrected = std::nullopt;
    bool operator==(const ResultBsse &) const = default;
};

// DRIVER / NEB convergence thresholds.
struct ResultThresholds {
    std::optional<double> gmax = std::nullopt, grms = std::nullopt, xmax = std::nullopt, xrms = std::nullopt;
    bool isEmpty() const noexcept {
        return !gmax && !grms && !xmax && !xrms;
    }
    std::optional<double> value(QStringView key) const noexcept {
        if (key == u"gmax")
            return gmax;
        if (key == u"grms")
            return grms;
        if (key == u"xmax")
            return xmax;
        if (key == u"xrms")
            return xrms;
        return std::nullopt;
    }
    void set(QStringView key, double v) noexcept {
        if (key == u"gmax")
            gmax = v;
        else if (key == u"grms")
            grms = v;
        else if (key == u"xmax")
            xmax = v;
        else if (key == u"xrms")
            xrms = v;
    }
    bool operator==(const ResultThresholds &) const = default;
};

// Last DRIVER optimization convergence state and thresholds.
struct ResultOptimizationInfo {
    std::optional<bool> converged = std::nullopt; // Present iff a DRIVER optimization ran.
    ResultThresholds thresholds = {};
    bool isEmpty() const noexcept {
        return !converged && thresholds.isEmpty();
    }
    bool operator==(const ResultOptimizationInfo &) const = default;
};

// Thermochemistry at one temperature (K; kcal/mol and cal/(mol K)).
struct ResultThermochemistry {
    double temperature = 0;
    std::optional<double> zpeKcal = std::nullopt, energyKcal = std::nullopt, enthalpyKcal = std::nullopt,
                          entropyCal = std::nullopt, cvCal = std::nullopt;
    std::optional<double> entropyTranslationalCal = std::nullopt, entropyRotationalCal = std::nullopt,
                          entropyVibrationalCal = std::nullopt;
    std::optional<double> frequencyScale = std::nullopt, symmetryNumber = std::nullopt;
    bool operator==(const ResultThermochemistry &) const = default;
};

// COSMO / SMD solvation energies (Hartree).
struct ResultSolvation {
    std::optional<double> gas = std::nullopt, solution = std::nullopt, smdDg = std::nullopt,
                          smdTotal = std::nullopt;
    bool isEmpty() const noexcept {
        return !gas && !solution && !smdDg && !smdTotal;
    }
    bool operator==(const ResultSolvation &) const = default;
};

// Dipole moment (a.u. / Debye), referencing the frame it belongs to without embedding XYZ text.
struct ResultDipole {
    Vec au = Vec::Zero();
    double debye = 0;
    std::optional<int> frameIndex = std::nullopt;
    std::optional<Document> fallbackGeometry =
        std::nullopt; // Used only when constructed without ResultData::frames.
    QString origin = "nwchem_multipole_origin";
    bool operator==(const ResultDipole &) const = default;
};

// Linear response polarizability (a.u.), referencing the frame it belongs to.
struct ResultPolarizability {
    double isotropic = 0;
    std::optional<double> anisotropy = std::nullopt, frequency = std::nullopt;
    std::array<double, 9> tensor{};
    std::optional<int> frameIndex = std::nullopt;
    std::optional<Document> fallbackGeometry = std::nullopt;
    bool operator==(const ResultPolarizability &) const = default;
};

// One Mulliken Mayer/Wiberg bond index pair (1-based atom numbers, a < b).
struct ResultBondIndex {
    int a = 0, b = 0;
    double value = 0;
    bool operator==(const ResultBondIndex &) const = default;
};

// Mulliken / ESP / RESP population and bond-index tables.
struct ResultPopulation {
    QVector<double> mulliken, valency, freeElectrons, esp, resp;
    bool hasBondIndices = false;
    QVector<ResultBondIndex> bondIndices;
    qint64 bondIndicesOmitted = 0;
    bool isEmpty() const noexcept {
        return mulliken.isEmpty() && valency.isEmpty() && freeElectrons.isEmpty() && esp.isEmpty() &&
               resp.isEmpty() && !hasBondIndices && bondIndices.isEmpty() && bondIndicesOmitted == 0;
    }
    bool operator==(const ResultPopulation &) const = default;
};

// NMR chemical shielding (ppm, 1-based atom number).
struct ResultShielding {
    int atom = 0;
    QString element = {};
    double isotropic = 0;
    std::optional<double> anisotropy = std::nullopt;
    bool operator==(const ResultShielding &) const = default;
};

// Indirect NMR spin-spin coupling (Hz, 1-based atom numbers).
struct ResultSpinSpin {
    int a = 0, b = 0;
    QString isotopeA, isotopeB;
    double hz = 0;
    bool operator==(const ResultSpinSpin &) const = default;
};

// EPR hyperfine coupling tensor (MHz, 1-based atom number).
struct ResultEprHyperfine {
    int atom = 0;
    QString element;
    std::array<double, 9> tensorMhz{};
    bool operator==(const ResultEprHyperfine &) const = default;
};

// EPR g-shift (ppt) and hyperfine tensors.
struct ResultEpr {
    std::optional<std::array<double, 9>> gshiftPpt;
    QVector<ResultEprHyperfine> hyperfine;
    bool isEmpty() const noexcept {
        return !gshiftPpt && hyperfine.isEmpty();
    }
    bool operator==(const ResultEpr &) const = default;
};

// TDDFT reference electron counts.
struct ResultTddftInfo {
    int alphaElectrons = 0, betaElectrons = 0;
    bool operator==(const ResultTddftInfo &) const = default;
};

// ECD rotatory strength of one excited state.
struct ResultEcd {
    int root = 0;
    QString spin;
    double ev = 0, strength = 0;
    QString unit = "1e-40 esu^2 cm^2", gauge = "length";
    int excitation = -1;
    bool operator==(const ResultEcd &) const = default;
};

// Optical rotatory dispersion tensor at one frequency.
struct ResultOrd {
    double frequencyAu = 0, wavelengthNm = 0, isotropic = 0;
    std::array<double, 9> tensor{};
    QString unit = "au", gauge = "giao";
    bool operator==(const ResultOrd &) const = default;
};

// Raman activity peak (with matched vibrational mode index when available).
struct ResultRaman {
    int ramanIndex = 0;
    double frequency = 0, activity = 0;
    std::optional<int> mode = std::nullopt;
    bool operator==(const ResultRaman &) const = default;
};

// One point of a 1D or 2D coordinate scan.
struct ResultScanPoint {
    int point = 0, points = 0;
    QString coordinate = {};
    double value = 0;
    QString coordinate2 = {};
    std::optional<double> value2 = std::nullopt;
    double energy = 0;
    std::optional<int> frame = std::nullopt;
    bool operator==(const ResultScanPoint &) const = default;
};

// One bead along an NEB path.
struct ResultNebPoint {
    int bead = 0;
    double energy = 0;
    std::optional<int> frame = std::nullopt;
    std::optional<double> distance = std::nullopt;
    bool operator==(const ResultNebPoint &) const = default;
};

// One "@neb" optimization step.
struct ResultNebStep {
    int step = 0;
    double energy = 0, midpoint = 0, minimum = 0, maximum = 0;
    double gmax = 0, grms = 0, xrms = 0, xmax = 0;
    bool operator==(const ResultNebStep &) const = default;
};

// Last NEB path and convergence record.
struct ResultNeb {
    QVector<ResultNebPoint> points = {};
    int iteration = 0;
    QVector<ResultNebStep> steps = {};
    ResultThresholds thresholds = {};
    std::optional<bool> converged = std::nullopt;
    bool operator==(const ResultNeb &) const = default;
};

// One point of an IRC path.
struct ResultIrcPoint {
    QString direction = {}; // "forward" | "backward"
    int point = 0;
    double energy = 0, s = 0;
    int frame = -1;
    bool operator==(const ResultIrcPoint &) const = default;
};

// IRC path and transition state record.
struct ResultIrc {
    QVector<ResultIrcPoint> points = {};
    QStringList directions = {};
    bool complete = false;
    std::optional<double> tsEnergy = std::nullopt;
    int tsFrame = -1;
    bool operator==(const ResultIrc &) const = default;
};

// Calibrated NMR presentation carried in a portable result bundle.
struct NmrDisplay {
    QJsonObject references, parameters;
    QString referenceName;
    bool automaticWidth = true;
    bool operator==(const NmrDisplay &) const = default;
};
} // namespace mf
