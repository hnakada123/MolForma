// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "model/diagnostic.h"
#include "model/document.h"
#include "model/units.h"
#include "nwchem/nwchem.h"
#include <QHash>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QVector>
#include <cstdint>
#include <optional>

namespace mf {

enum class NwchemReference : uint8_t { Auto, Rhf, Uhf, Rohf, Unknown };
enum class NwchemDispersion : uint8_t { None, D3, D3Bj, Unknown };
enum class BasisFunctionKind : uint8_t { Auto, Spherical, Cartesian, Unknown };
enum class RelativisticMethod : uint8_t { None, Zora, Dkh, X2c, Unknown };
enum class SolventModel : uint8_t { None, Cosmo, Smd, Unknown };
enum class IrcDirection : uint8_t { Both, Forward, Backward, Unknown };
enum class SpinSpinPairs : uint8_t { Hfp, All, Unknown };

NwchemMethod nwchemMethodFromKey(QStringView key);
QString nwchemMethodKey(NwchemMethod method);
NwchemTask nwchemTaskFromKey(QStringView key);
QString nwchemTaskKey(NwchemTask task);
NwchemReference nwchemReferenceFromKey(QStringView key);
QString nwchemReferenceKey(NwchemReference ref);
NwchemDispersion nwchemDispersionFromKey(QStringView key);
QString nwchemDispersionKey(NwchemDispersion dispersion);
BasisFunctionKind basisFunctionKindFromKey(QStringView key);
QString basisFunctionKindKey(BasisFunctionKind kind);
RelativisticMethod relativisticMethodFromKey(QStringView key);
QString relativisticMethodKey(RelativisticMethod method);
SolventModel solventModelFromKey(QStringView key);
QString solventModelKey(SolventModel model);
IrcDirection ircDirectionFromKey(QStringView key);
QString ircDirectionKey(IrcDirection direction);
SpinSpinPairs spinSpinPairsFromKey(QStringView key);
QString spinSpinPairsKey(SpinSpinPairs pairs);

struct NwchemConfigParseError {
    QString key, code, message;
    std::optional<DiagnosticFix> fix;
    bool operator==(const NwchemConfigParseError &) const = default;
};

struct NwchemConstraint {
    Ids atomKeys;
    AtomIds atoms;
    double value = 0;
    bool free = false;
    bool operator==(const NwchemConstraint &) const = default;
};

struct NwchemScanAxis {
    Ids atomKeys;
    AtomIds atoms;
    double start = 1.0, end = 2.0;
    int steps = 6;
    bool active() const {
        return !atomKeys.isEmpty();
    }
    bool operator==(const NwchemScanAxis &) const = default;
};

struct NwchemScanConfig {
    NwchemScanAxis axis1, axis2;
    bool relaxed = true;
    bool twoDimensional() const {
        return axis2.active();
    }
    bool operator==(const NwchemScanConfig &) const = default;
};

struct NwchemIrcConfig {
    int points = 30;
    double stride = 0.1;
    IrcDirection direction = IrcDirection::Both;
    bool operator==(const NwchemIrcConfig &) const = default;
};

struct NwchemNebConfig {
    int beads = 10, maxiter = 50;
    double spring = 1.0, stepsize = 0.1;
    QMap<QString, Vec> endPositions;
    QHash<AtomId, Vec> resolvedEndPositions;
    QJsonObject rawEnd;
    bool operator==(const NwchemNebConfig &) const = default;
};

struct NwchemFragmentConfig {
    Ids atomKeys;
    AtomIds atoms;
    QVector<int> atomIndices;
    int charge = 0, multiplicity = 1;
    bool operator==(const NwchemFragmentConfig &) const = default;
};

struct NwchemTddftConfig {
    bool enabled = false, triplets = false, tda = false, cdspectrum = false;
    int roots = 10, root = 1;
    bool operator==(const NwchemTddftConfig &) const = default;
};

struct NwchemFollowupConfig {
    bool enabled = false;
    NwchemMethod method = NwchemMethod::Dft;
    QString functional = "b3lyp", basis = "def2-tzvp";
    NwchemDispersion dispersion = NwchemDispersion::None;
    bool operator==(const NwchemFollowupConfig &) const = default;
};

struct NwchemPropertiesConfig {
    bool mulliken = false, esp = false, nmr = false, spinspin = false;
    bool polarizability = false, raman = false, epr = false, ord = false;
    bool espGrid = false, efieldGrid = false;
    SpinSpinPairs spinspinPairs = SpinSpinPairs::Hfp;
    double gridPadding = 4.0, ordStartNm = 400.0, ordEndNm = 700.0, ramanWavelengthNm = 532.0;
    int gridPoints = 50, ordPoints = 7;

    // Any electronic property calculation enabled (including Raman and ORD).
    bool any() const {
        return mulliken || esp || nmr || spinspin || polarizability || raman || epr || ord || espGrid ||
               efieldGrid;
    }
    bool operator==(const NwchemPropertiesConfig &) const = default;
};

struct NwchemGridAxis {
    double min = 0, max = 0;
    int divisions = 0;
    bool operator==(const NwchemGridAxis &) const = default;
};

struct NwchemAdvancedConfig {
    struct Scf {
        std::optional<double> thresh, tol2e;
        bool direct = false;
        std::optional<QString> solver;
        std::optional<int> diisbas;
        bool operator==(const Scf &) const = default;
    } scf;

    struct Dft {
        std::optional<double> energy, density, gradient, lshift;
        std::optional<int> damp, ncydp, diis;
        bool direct = false, gridNodisk = false;
        bool operator==(const Dft &) const = default;
    } dft;

    struct Correlation {
        std::optional<int> freeze, mp2Scratchdisk, ccDiisbas;
        bool mp2Tight = false, ccNodisk = false;
        std::optional<double> ccThresh, ccTol2e;
        bool operator==(const Correlation &) const = default;
    } correlation;

    struct Driver {
        std::optional<double> gmax, grms, xmax, xrms, trust, eprec;
        bool xyz = false, cartesian = false;
        bool operator==(const Driver &) const = default;
    } driver;

    struct Frequency {
        std::optional<QVector<double>> temperatures;
        std::optional<double> fdDelta, hessianThresh;
        bool animate = false;
        bool operator==(const Frequency &) const = default;
    } frequency;

    struct Cosmo {
        std::optional<int> minbem;
        std::optional<QString> ificos, screen;
        std::optional<double> zeta;
        bool operator==(const Cosmo &) const = default;
    } cosmo;

    struct Files {
        std::optional<QString> vectorsGuess, vectorsInput, vectorsOutput, scratchDir, permanentDir;
        bool echo = false;
        bool operator==(const Files &) const = default;
    } files;

    struct Visualization {
        bool moldenOutput = false, cubeOutput = false;
        std::optional<QString> moldenNorm, cubeType, cubeSpin, cubeOrbital, cubeFilename;
        std::optional<int> cubeRoot, cubeIndex, cubeDivisions;
        std::optional<double> cubePadding;
        std::optional<NwchemGridAxis> cubeX, cubeY, cubeZ;
        bool operator==(const Visualization &) const = default;
    } visualization;

    QJsonObject rawOverrides;
    QJsonObject unknown;
    bool operator==(const NwchemAdvancedConfig &) const = default;
};

struct NwchemConfig {
    // General
    QString start = "molforma", title = "MolForma calculation";
    int memoryMb = 1024;
    CoordinateUnit geometryUnits = CoordinateUnit::Angstrom;
    QString extraInput, extraTasks;

    // Electronic structure
    NwchemMethod method = NwchemMethod::Hf;
    NwchemTask task = NwchemTask::Energy;
    QString basis = "sto-3g", functional = "b3lyp", xcCustom;
    NwchemReference reference = NwchemReference::Auto;
    NwchemDispersion dispersion = NwchemDispersion::None;
    BasisFunctionKind basisFunctions = BasisFunctionKind::Auto;
    QMap<QString, QString> basisOverrides;
    QString basisCustom, ecpCustom;
    int scfMaxiter = 100;
    QString scfConvergence = "tight", grid = "fine";
    RelativisticMethod relativistic = RelativisticMethod::None;
    bool riJ = false, freezeCore = false, bsse = false;
    int ccMaxiter = 50;

    // Optimization, paths, fragments
    int optMaxiter = 100;
    QString optConvergence = "default";
    bool numericalFrequencies = false;
    QVector<NwchemConstraint> constraints;
    NwchemScanConfig scan;
    NwchemIrcConfig irc;
    NwchemNebConfig neb;
    QVector<NwchemFragmentConfig> fragmentGuess;

    // Environment, excited states, followup, properties, restart
    SolventModel solvent = SolventModel::None;
    QString solventName = "dielectric";
    double dielectric = 78.4;
    bool includePointCharges = false;
    NwchemTddftConfig tddft;
    NwchemFollowupConfig followup;
    NwchemPropertiesConfig properties;
    NwchemRestart restart;
    NwchemAdvancedConfig advanced;

    // Boundary preservation
    QJsonObject raw;     // Normalized JSON snapshot (migrates legacy "spherical")
    QJsonObject unknown; // Unknown keys preserved on round-trip
    QVector<NwchemConfigParseError> parseErrors;

    NwchemCalculation calculation() const;
};

// Memoized O(1) lookup from Document::data()["nwchem"].
const NwchemConfig &nwchemConfig(const Document &document);
NwchemConfig nwchemConfigFromJson(const QJsonObject &stored, const Document *document = nullptr);
QJsonObject nwchemConfigToJson(const NwchemConfig &config, const Document &document);
void setNwchemConfig(Document &document, const NwchemConfig &config);

// Typed scope check avoiding repeated JSON merges.
bool nwchemScopeApplies(NwchemScope scope, const NwchemConfig &config, const Document *document = nullptr);

// Language-neutral canonical energy kind for comparability checks ("SCF", "DFT|bsse", etc.).
QString canonicalEnergyKind(const QString &energyMethod, const QString &energySource = {});

// Physics-complete fingerprint of the calculation that produced a job's energy.
struct CalculationSignature {
    QString formula;
    std::optional<int> charge, multiplicity;
    QString methodKey;      // Canonical method + functional/xc + tddft/bsse (followup-aware)
    QString basisKey;       // Canonical basis + overrides/custom/ecp digest
    QString dispersion;     // "none" | "d3" | "d3bj"
    QString basisFunctions; // Resolved "spherical" | "cartesian"
    QString reference;      // Resolved "rhf" | "uhf" | "rohf" (or "auto" if multiplicity unknown)
    QString solvent;        // "none" | "cosmo:<name|eps>" | "smd:<name>" (+ non-default COSMO overrides)
    QString relativistic;   // "none" | "zora" | "dkh" | "x2c"
    QString grid;           // For DFT; empty otherwise
    bool riJ = false, freezeCore = false, pointCharges = false, hasGhosts = false;
    std::optional<int> corrFreeze;
    QString energyKind; // Language-neutral: canonicalEnergyKind(method, source)

    bool valid() const {
        return !formula.isEmpty() || !methodKey.isEmpty() || !basisKey.isEmpty();
    }
    bool sameConditions(const CalculationSignature &other) const;
    QJsonObject toJson() const;
    static CalculationSignature fromJson(const QJsonObject &json);
    bool operator==(const CalculationSignature &) const = default;
};

CalculationSignature calculationSignature(const Document &document, const QString &energyMethod = {},
                                          const QString &energySource = {});
CalculationSignature calculationSignatureFromSettings(const QJsonObject &calculation, const QString &formula,
                                                      std::optional<int> charge,
                                                      std::optional<int> multiplicity, bool hasPointCharges,
                                                      bool hasGhosts, const QString &energyMethod = {},
                                                      const QString &energySource = {});

} // namespace mf
