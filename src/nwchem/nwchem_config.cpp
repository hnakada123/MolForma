// SPDX-License-Identifier: GPL-2.0-or-later
#include "nwchem/nwchem_config.h"
#include "foundation/i18n.h"
#include "nwchem/nwchem_advanced.h"
#include "nwchem/nwchem_catalog.h"
#include "nwchem/nwchem_plan.h"
#include <QCryptographicHash>
#include <QJsonArray>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <list>

namespace mf {
namespace {
QJsonObject migrateBasisFunctions(QJsonObject settings) {
    if (!settings.contains("basis_functions") && settings["spherical"].isBool())
        settings["basis_functions"] = settings["spherical"].toBool() ? "spherical" : "cartesian";
    settings.remove("spherical");
    return settings;
}

std::optional<double> optDouble(const QJsonObject &obj, const QString &key) {
    const auto v = obj.value(key);
    if (!v.isDouble() || !std::isfinite(v.toDouble()))
        return std::nullopt;
    return v.toDouble();
}

std::optional<int> optInt(const QJsonObject &obj, const QString &key) {
    const auto d = optDouble(obj, key);
    if (!d || std::floor(*d) != *d || *d < -2147483648.0 || *d > 2147483647.0)
        return std::nullopt;
    return int(*d);
}

std::optional<QString> optString(const QJsonObject &obj, const QString &key) {
    const auto v = obj.value(key);
    return v.isString() ? std::optional<QString>(v.toString()) : std::nullopt;
}

std::optional<NwchemGridAxis> optGridAxis(const QJsonObject &obj, const QString &key) {
    const auto v = obj.value(key);
    if (!v.isArray())
        return std::nullopt;
    const auto arr = v.toArray();
    if (arr.size() != 3 || !arr[0].isDouble() || !arr[1].isDouble() || !arr[2].isDouble())
        return std::nullopt;
    const double lo = arr[0].toDouble(), hi = arr[1].toDouble(), div = arr[2].toDouble();
    if (!std::isfinite(lo) || !std::isfinite(hi) || !std::isfinite(div) || std::floor(div) != div)
        return std::nullopt;
    return NwchemGridAxis{lo, hi, int(div)};
}

std::optional<QVector<double>> optTemperatures(const QJsonObject &obj, const QString &key) {
    const auto v = obj.value(key);
    if (!v.isArray())
        return std::nullopt;
    QVector<double> out;
    for (const auto &item : v.toArray()) {
        if (!item.isDouble() || !std::isfinite(item.toDouble()))
            return std::nullopt;
        out << item.toDouble();
    }
    return out;
}

NwchemAdvancedConfig parseAdvanced(const QJsonObject &rawAdv) {
    NwchemAdvancedConfig a;
    a.rawOverrides = rawAdv;

    a.scf.thresh = optDouble(rawAdv, "scf_thresh");
    a.scf.tol2e = optDouble(rawAdv, "scf_tol2e");
    a.scf.direct = rawAdv.value("scf_direct").toBool();
    a.scf.solver = optString(rawAdv, "scf_solver");
    a.scf.diisbas = optInt(rawAdv, "scf_diisbas");

    a.dft.energy = optDouble(rawAdv, "dft_energy");
    a.dft.density = optDouble(rawAdv, "dft_density");
    a.dft.gradient = optDouble(rawAdv, "dft_gradient");
    a.dft.damp = optInt(rawAdv, "dft_damp");
    a.dft.ncydp = optInt(rawAdv, "dft_ncydp");
    a.dft.lshift = optDouble(rawAdv, "dft_lshift");
    a.dft.diis = optInt(rawAdv, "dft_diis");
    a.dft.direct = rawAdv.value("dft_direct").toBool();
    a.dft.gridNodisk = rawAdv.value("dft_grid_nodisk").toBool();

    a.correlation.freeze = optInt(rawAdv, "corr_freeze");
    a.correlation.mp2Tight = rawAdv.value("mp2_tight").toBool();
    a.correlation.mp2Scratchdisk = optInt(rawAdv, "mp2_scratchdisk");
    a.correlation.ccThresh = optDouble(rawAdv, "cc_thresh");
    a.correlation.ccTol2e = optDouble(rawAdv, "cc_tol2e");
    a.correlation.ccDiisbas = optInt(rawAdv, "cc_diisbas");
    a.correlation.ccNodisk = rawAdv.value("cc_nodisk").toBool();

    a.driver.gmax = optDouble(rawAdv, "driver_gmax");
    a.driver.grms = optDouble(rawAdv, "driver_grms");
    a.driver.xmax = optDouble(rawAdv, "driver_xmax");
    a.driver.xrms = optDouble(rawAdv, "driver_xrms");
    a.driver.trust = optDouble(rawAdv, "driver_trust");
    a.driver.eprec = optDouble(rawAdv, "driver_eprec");
    a.driver.xyz = rawAdv.value("driver_xyz").toBool();
    a.driver.cartesian = rawAdv.value("driver_cartesian").toBool();

    a.frequency.temperatures = optTemperatures(rawAdv, "freq_temperatures");
    a.frequency.fdDelta = optDouble(rawAdv, "freq_fd_delta");
    a.frequency.hessianThresh = optDouble(rawAdv, "hessian_thresh");
    a.frequency.animate = rawAdv.value("freq_animate").toBool();

    a.cosmo.minbem = optInt(rawAdv, "cosmo_minbem");
    a.cosmo.ificos = optString(rawAdv, "cosmo_ificos");
    a.cosmo.screen = optString(rawAdv, "cosmo_screen");
    a.cosmo.zeta = optDouble(rawAdv, "cosmo_zeta");

    a.files.vectorsGuess = optString(rawAdv, "vectors_guess");
    a.files.vectorsInput = optString(rawAdv, "vectors_input");
    a.files.vectorsOutput = optString(rawAdv, "vectors_output");
    a.files.scratchDir = optString(rawAdv, "scratch_dir");
    a.files.permanentDir = optString(rawAdv, "permanent_dir");
    a.files.echo = rawAdv.value("echo").toBool();

    a.visualization.moldenOutput = rawAdv.value("molden_output").toBool();
    a.visualization.moldenNorm = optString(rawAdv, "molden_norm");
    a.visualization.cubeOutput = rawAdv.value("cube_output").toBool();
    a.visualization.cubeType = optString(rawAdv, "cube_type");
    a.visualization.cubeRoot = optInt(rawAdv, "cube_root");
    a.visualization.cubeSpin = optString(rawAdv, "cube_spin");
    a.visualization.cubeOrbital = optString(rawAdv, "cube_orbital");
    a.visualization.cubeIndex = optInt(rawAdv, "cube_index");
    a.visualization.cubeFilename = optString(rawAdv, "cube_filename");
    a.visualization.cubePadding = optDouble(rawAdv, "cube_padding");
    a.visualization.cubeDivisions = optInt(rawAdv, "cube_divisions");
    a.visualization.cubeX = optGridAxis(rawAdv, "cube_x");
    a.visualization.cubeY = optGridAxis(rawAdv, "cube_y");
    a.visualization.cubeZ = optGridAxis(rawAdv, "cube_z");

    static const QSet<QString> knownAdvanced = [] {
        QSet<QString> keys;
        for (const auto &o : nwchemAdvancedOptions())
            keys.insert(o.key);
        return keys;
    }();
    for (auto it = rawAdv.begin(); it != rawAdv.end(); ++it)
        if (!knownAdvanced.contains(it.key()))
            a.unknown[it.key()] = it.value();
    return a;
}

QJsonObject serializeAdvanced(const NwchemAdvancedConfig &a) {
    QJsonObject out = a.unknown;
    auto putDouble = [&](const char *k, const std::optional<double> &v) {
        if (v)
            out[QLatin1StringView(k)] = *v;
    };
    auto putInt = [&](const char *k, const std::optional<int> &v) {
        if (v)
            out[QLatin1StringView(k)] = *v;
    };
    auto putStr = [&](const char *k, const std::optional<QString> &v) {
        if (v)
            out[QLatin1StringView(k)] = *v;
    };
    auto putBool = [&](const char *k, bool v) {
        if (v)
            out[QLatin1StringView(k)] = true;
    };
    auto putAxis = [&](const char *k, const std::optional<NwchemGridAxis> &v) {
        if (v)
            out[QLatin1StringView(k)] = QJsonArray{v->min, v->max, v->divisions};
    };

    putDouble("scf_thresh", a.scf.thresh);
    putDouble("scf_tol2e", a.scf.tol2e);
    putBool("scf_direct", a.scf.direct);
    putStr("scf_solver", a.scf.solver);
    putInt("scf_diisbas", a.scf.diisbas);

    putDouble("dft_energy", a.dft.energy);
    putDouble("dft_density", a.dft.density);
    putDouble("dft_gradient", a.dft.gradient);
    putInt("dft_damp", a.dft.damp);
    putInt("dft_ncydp", a.dft.ncydp);
    putDouble("dft_lshift", a.dft.lshift);
    putInt("dft_diis", a.dft.diis);
    putBool("dft_direct", a.dft.direct);
    putBool("dft_grid_nodisk", a.dft.gridNodisk);

    putInt("corr_freeze", a.correlation.freeze);
    putBool("mp2_tight", a.correlation.mp2Tight);
    putInt("mp2_scratchdisk", a.correlation.mp2Scratchdisk);
    putDouble("cc_thresh", a.correlation.ccThresh);
    putDouble("cc_tol2e", a.correlation.ccTol2e);
    putInt("cc_diisbas", a.correlation.ccDiisbas);
    putBool("cc_nodisk", a.correlation.ccNodisk);

    putDouble("driver_gmax", a.driver.gmax);
    putDouble("driver_grms", a.driver.grms);
    putDouble("driver_xmax", a.driver.xmax);
    putDouble("driver_xrms", a.driver.xrms);
    putDouble("driver_trust", a.driver.trust);
    putDouble("driver_eprec", a.driver.eprec);
    putBool("driver_xyz", a.driver.xyz);
    putBool("driver_cartesian", a.driver.cartesian);

    if (a.frequency.temperatures) {
        QJsonArray arr;
        for (double t : *a.frequency.temperatures)
            arr.append(t);
        out["freq_temperatures"] = arr;
    }
    putDouble("freq_fd_delta", a.frequency.fdDelta);
    putDouble("hessian_thresh", a.frequency.hessianThresh);
    putBool("freq_animate", a.frequency.animate);

    putInt("cosmo_minbem", a.cosmo.minbem);
    putStr("cosmo_ificos", a.cosmo.ificos);
    putStr("cosmo_screen", a.cosmo.screen);
    putDouble("cosmo_zeta", a.cosmo.zeta);

    putStr("vectors_guess", a.files.vectorsGuess);
    putStr("vectors_input", a.files.vectorsInput);
    putStr("vectors_output", a.files.vectorsOutput);
    putStr("scratch_dir", a.files.scratchDir);
    putStr("permanent_dir", a.files.permanentDir);
    putBool("echo", a.files.echo);

    putBool("molden_output", a.visualization.moldenOutput);
    putStr("molden_norm", a.visualization.moldenNorm);
    putBool("cube_output", a.visualization.cubeOutput);
    putStr("cube_type", a.visualization.cubeType);
    putInt("cube_root", a.visualization.cubeRoot);
    putStr("cube_spin", a.visualization.cubeSpin);
    putStr("cube_orbital", a.visualization.cubeOrbital);
    putInt("cube_index", a.visualization.cubeIndex);
    putStr("cube_filename", a.visualization.cubeFilename);
    putDouble("cube_padding", a.visualization.cubePadding);
    putInt("cube_divisions", a.visualization.cubeDivisions);
    putAxis("cube_x", a.visualization.cubeX);
    putAxis("cube_y", a.visualization.cubeY);
    putAxis("cube_z", a.visualization.cubeZ);
    return out;
}

QString shortDigest(const QString &text) {
    return QString::fromLatin1(
        QCryptographicHash::hash(text.trimmed().toUtf8(), QCryptographicHash::Sha256).toHex().left(16));
}

QString canonicalBasisKey(const NwchemConfig &cfg) {
    QString key = cfg.basis.trimmed().toLower();
    if (!cfg.basisOverrides.isEmpty()) {
        for (auto it = cfg.basisOverrides.begin(); it != cfg.basisOverrides.end(); ++it)
            key += QString("+%1:%2").arg(it.key(), it.value().trimmed().toLower());
    }
    if (!cfg.basisCustom.trimmed().isEmpty())
        key += "+custom:" + shortDigest(cfg.basisCustom);
    if (!cfg.ecpCustom.trimmed().isEmpty())
        key += "+ecp:" + shortDigest(cfg.ecpCustom);
    return key;
}

QString canonicalSolventKey(const NwchemConfig &cfg) {
    if (cfg.solvent == SolventModel::None)
        return "none";
    QString key;
    if (cfg.solvent == SolventModel::Cosmo) {
        if (cfg.solventName == "dielectric")
            key = QString("cosmo:%1").arg(cfg.dielectric, 0, 'g', 12);
        else
            key = "cosmo:" + cfg.solventName.toLower();
    } else if (cfg.solvent == SolventModel::Smd) {
        key = "smd:" + cfg.solventName.toLower();
    } else {
        key = cfg.raw["solvent"].toString().toLower();
    }
    if (cfg.advanced.cosmo.screen)
        key += ";screen=" + cfg.advanced.cosmo.screen->toLower();
    if (cfg.advanced.cosmo.minbem)
        key += ";minbem=" + QString::number(*cfg.advanced.cosmo.minbem);
    if (cfg.advanced.cosmo.ificos)
        key += ";ificos=" + *cfg.advanced.cosmo.ificos;
    if (cfg.advanced.cosmo.zeta)
        key += ";zeta=" + QString::number(*cfg.advanced.cosmo.zeta, 'g', 12);
    return key;
}

QString resolvedBasisFunctionsKey(const NwchemConfig &cfg) {
    if (cfg.basisFunctions == BasisFunctionKind::Spherical)
        return "spherical";
    if (cfg.basisFunctions == BasisFunctionKind::Cartesian)
        return "cartesian";
    if (cfg.basisFunctions == BasisFunctionKind::Auto)
        return nwchem_detail::cartesianByConvention(cfg.basis) ? "cartesian" : "spherical";
    return cfg.raw["basis_functions"].toString().toLower();
}

QString resolvedReferenceKey(const NwchemConfig &cfg, std::optional<int> multiplicity) {
    if (cfg.reference == NwchemReference::Rhf)
        return "rhf";
    if (cfg.reference == NwchemReference::Uhf)
        return "uhf";
    if (cfg.reference == NwchemReference::Rohf)
        return "rohf";
    if (cfg.reference == NwchemReference::Auto) {
        if (!multiplicity)
            return "auto";
        return *multiplicity == 1 ? "rhf" : (cfg.method == NwchemMethod::Hf ? "rohf" : "uhf");
    }
    return cfg.raw["reference"].toString().toLower();
}

CalculationSignature signatureFromConfig(const NwchemConfig &cfg, const QString &formula,
                                         std::optional<int> charge, std::optional<int> multiplicity,
                                         bool hasPointCharges, bool hasGhosts, const QString &energyMethod,
                                         const QString &energySource) {
    CalculationSignature sig;
    sig.formula = formula;
    sig.charge = charge;
    sig.multiplicity = multiplicity;

    const auto calc = cfg.calculation();
    sig.methodKey = nwchemMethodKey(cfg.method);
    if (sig.methodKey.isEmpty())
        sig.methodKey = cfg.raw["method"].toString().toLower();
    if (calc.dft()) {
        if (cfg.functional == "custom")
            sig.methodKey += "/xc:" + cfg.xcCustom.simplified().toLower();
        else
            sig.methodKey += "/" + cfg.functional.toLower();
    }
    if (cfg.tddft.enabled) {
        sig.methodKey += "+tddft";
        if (cfg.tddft.tda)
            sig.methodKey += "(tda)";
        if (cfg.task == NwchemTask::Optimize)
            sig.methodKey += QString("#%1").arg(cfg.tddft.root);
    }
    if (cfg.bsse)
        sig.methodKey += "+bsse";

    sig.basisKey = canonicalBasisKey(cfg);
    sig.dispersion = calc.dft() ? nwchemDispersionKey(cfg.dispersion) : QString("none");
    if (sig.dispersion.isEmpty())
        sig.dispersion = cfg.raw["dispersion"].toString().toLower();
    sig.basisFunctions = resolvedBasisFunctionsKey(cfg);
    sig.reference = resolvedReferenceKey(cfg, multiplicity);
    sig.solvent = canonicalSolventKey(cfg);
    sig.relativistic = relativisticMethodKey(cfg.relativistic);
    if (sig.relativistic.isEmpty())
        sig.relativistic = cfg.raw["relativistic"].toString().toLower();
    sig.grid = calc.dft() ? cfg.grid.toLower() : QString();
    sig.riJ = calc.dft() && cfg.riJ;
    if (calc.correlated()) {
        if (cfg.advanced.correlation.freeze.has_value()) {
            sig.corrFreeze = cfg.advanced.correlation.freeze;
            sig.freezeCore = false;
        } else {
            sig.freezeCore = cfg.freezeCore;
        }
    }
    sig.pointCharges = cfg.includePointCharges && hasPointCharges;
    sig.hasGhosts = hasGhosts;
    sig.energyKind = canonicalEnergyKind(energyMethod, energySource);
    return sig;
}
} // namespace

NwchemMethod nwchemMethodFromKey(QStringView key) {
    if (key == u"hf")
        return NwchemMethod::Hf;
    if (key == u"dft")
        return NwchemMethod::Dft;
    if (key == u"mp2")
        return NwchemMethod::Mp2;
    if (key == u"ccsd")
        return NwchemMethod::Ccsd;
    if (key == u"ccsd(t)")
        return NwchemMethod::CcsdT;
    return NwchemMethod::Unknown;
}
QString nwchemMethodKey(NwchemMethod method) {
    switch (method) {
    case NwchemMethod::Hf:
        return "hf";
    case NwchemMethod::Dft:
        return "dft";
    case NwchemMethod::Mp2:
        return "mp2";
    case NwchemMethod::Ccsd:
        return "ccsd";
    case NwchemMethod::CcsdT:
        return "ccsd(t)";
    case NwchemMethod::Unknown:
        break;
    }
    return {};
}
NwchemTask nwchemTaskFromKey(QStringView key) {
    if (key == u"energy")
        return NwchemTask::Energy;
    if (key == u"gradient")
        return NwchemTask::Gradient;
    if (key == u"optimize")
        return NwchemTask::Optimize;
    if (key == u"frequencies")
        return NwchemTask::Frequencies;
    if (key == u"optimize_frequencies")
        return NwchemTask::OptimizeFrequencies;
    if (key == u"saddle")
        return NwchemTask::Saddle;
    if (key == u"saddle_frequencies")
        return NwchemTask::SaddleFrequencies;
    if (key == u"irc")
        return NwchemTask::Irc;
    if (key == u"scan")
        return NwchemTask::Scan;
    if (key == u"neb")
        return NwchemTask::Neb;
    return NwchemTask::Unknown;
}
QString nwchemTaskKey(NwchemTask task) {
    switch (task) {
    case NwchemTask::Energy:
        return "energy";
    case NwchemTask::Gradient:
        return "gradient";
    case NwchemTask::Optimize:
        return "optimize";
    case NwchemTask::Frequencies:
        return "frequencies";
    case NwchemTask::OptimizeFrequencies:
        return "optimize_frequencies";
    case NwchemTask::Saddle:
        return "saddle";
    case NwchemTask::SaddleFrequencies:
        return "saddle_frequencies";
    case NwchemTask::Irc:
        return "irc";
    case NwchemTask::Scan:
        return "scan";
    case NwchemTask::Neb:
        return "neb";
    case NwchemTask::Unknown:
        break;
    }
    return {};
}
NwchemReference nwchemReferenceFromKey(QStringView key) {
    if (key == u"auto")
        return NwchemReference::Auto;
    if (key == u"rhf")
        return NwchemReference::Rhf;
    if (key == u"uhf")
        return NwchemReference::Uhf;
    if (key == u"rohf")
        return NwchemReference::Rohf;
    return NwchemReference::Unknown;
}
QString nwchemReferenceKey(NwchemReference ref) {
    switch (ref) {
    case NwchemReference::Auto:
        return "auto";
    case NwchemReference::Rhf:
        return "rhf";
    case NwchemReference::Uhf:
        return "uhf";
    case NwchemReference::Rohf:
        return "rohf";
    case NwchemReference::Unknown:
        break;
    }
    return {};
}
NwchemDispersion nwchemDispersionFromKey(QStringView key) {
    if (key == u"none")
        return NwchemDispersion::None;
    if (key == u"d3")
        return NwchemDispersion::D3;
    if (key == u"d3bj")
        return NwchemDispersion::D3Bj;
    return NwchemDispersion::Unknown;
}
QString nwchemDispersionKey(NwchemDispersion dispersion) {
    switch (dispersion) {
    case NwchemDispersion::None:
        return "none";
    case NwchemDispersion::D3:
        return "d3";
    case NwchemDispersion::D3Bj:
        return "d3bj";
    case NwchemDispersion::Unknown:
        break;
    }
    return {};
}
BasisFunctionKind basisFunctionKindFromKey(QStringView key) {
    if (key == u"auto")
        return BasisFunctionKind::Auto;
    if (key == u"spherical")
        return BasisFunctionKind::Spherical;
    if (key == u"cartesian")
        return BasisFunctionKind::Cartesian;
    return BasisFunctionKind::Unknown;
}
QString basisFunctionKindKey(BasisFunctionKind kind) {
    switch (kind) {
    case BasisFunctionKind::Auto:
        return "auto";
    case BasisFunctionKind::Spherical:
        return "spherical";
    case BasisFunctionKind::Cartesian:
        return "cartesian";
    case BasisFunctionKind::Unknown:
        break;
    }
    return {};
}
RelativisticMethod relativisticMethodFromKey(QStringView key) {
    if (key == u"none")
        return RelativisticMethod::None;
    if (key == u"zora")
        return RelativisticMethod::Zora;
    if (key == u"dkh")
        return RelativisticMethod::Dkh;
    if (key == u"x2c")
        return RelativisticMethod::X2c;
    return RelativisticMethod::Unknown;
}
QString relativisticMethodKey(RelativisticMethod method) {
    switch (method) {
    case RelativisticMethod::None:
        return "none";
    case RelativisticMethod::Zora:
        return "zora";
    case RelativisticMethod::Dkh:
        return "dkh";
    case RelativisticMethod::X2c:
        return "x2c";
    case RelativisticMethod::Unknown:
        break;
    }
    return {};
}
SolventModel solventModelFromKey(QStringView key) {
    if (key == u"none")
        return SolventModel::None;
    if (key == u"cosmo")
        return SolventModel::Cosmo;
    if (key == u"smd")
        return SolventModel::Smd;
    return SolventModel::Unknown;
}
QString solventModelKey(SolventModel model) {
    switch (model) {
    case SolventModel::None:
        return "none";
    case SolventModel::Cosmo:
        return "cosmo";
    case SolventModel::Smd:
        return "smd";
    case SolventModel::Unknown:
        break;
    }
    return {};
}
IrcDirection ircDirectionFromKey(QStringView key) {
    if (key == u"both")
        return IrcDirection::Both;
    if (key == u"forward")
        return IrcDirection::Forward;
    if (key == u"backward")
        return IrcDirection::Backward;
    return IrcDirection::Unknown;
}
QString ircDirectionKey(IrcDirection direction) {
    switch (direction) {
    case IrcDirection::Both:
        return "both";
    case IrcDirection::Forward:
        return "forward";
    case IrcDirection::Backward:
        return "backward";
    case IrcDirection::Unknown:
        break;
    }
    return {};
}
SpinSpinPairs spinSpinPairsFromKey(QStringView key) {
    if (key == u"hfp")
        return SpinSpinPairs::Hfp;
    if (key == u"all")
        return SpinSpinPairs::All;
    return SpinSpinPairs::Unknown;
}
QString spinSpinPairsKey(SpinSpinPairs pairs) {
    switch (pairs) {
    case SpinSpinPairs::Hfp:
        return "hfp";
    case SpinSpinPairs::All:
        return "all";
    case SpinSpinPairs::Unknown:
        break;
    }
    return {};
}

NwchemCalculation NwchemConfig::calculation() const {
    return NwchemCalculation(method, task, scan.relaxed);
}

NwchemConfig nwchemConfigFromJson(const QJsonObject &stored, const Document *document) {
    NwchemConfig cfg;
    QJsonObject merged = nwchemDefaults();
    const QJsonObject normalized = migrateBasisFunctions(stored);
    for (auto it = normalized.begin(); it != normalized.end(); ++it)
        merged[it.key()] = it.value();
    cfg.raw = merged;

    static const QSet<QString> knownKeys = [] {
        QSet<QString> keys{"advanced"};
        for (const auto &spec : nwchemSettingSpecs())
            if (!spec.structural)
                keys.insert(spec.key);
        return keys;
    }();
    for (auto it = normalized.begin(); it != normalized.end(); ++it)
        if (!knownKeys.contains(it.key()))
            cfg.unknown[it.key()] = it.value();

    // General
    cfg.start = merged["start"].toString("molforma");
    cfg.title = merged["title"].toString("MolForma calculation");
    cfg.memoryMb = merged["memory_mb"].toInt(1024);
    cfg.geometryUnits =
        merged["geometry_units"].toString() == "bohr" ? CoordinateUnit::Bohr : CoordinateUnit::Angstrom;
    cfg.extraInput = merged["extra_input"].toString();
    cfg.extraTasks = merged["extra_tasks"].toString();

    // Electronic structure
    cfg.method = nwchemMethodFromKey(merged["method"].toString());
    cfg.task = nwchemTaskFromKey(merged["task"].toString());
    cfg.basis = merged["basis"].toString("sto-3g");
    cfg.functional = merged["functional"].toString("b3lyp");
    cfg.xcCustom = merged["xc_custom"].toString();
    cfg.reference = nwchemReferenceFromKey(merged["reference"].toString());
    cfg.dispersion = nwchemDispersionFromKey(merged["dispersion"].toString());
    cfg.basisFunctions = basisFunctionKindFromKey(merged["basis_functions"].toString());
    const auto overrides = merged["basis_overrides"].toObject();
    for (auto it = overrides.begin(); it != overrides.end(); ++it)
        if (it.value().isString())
            cfg.basisOverrides.insert(it.key(), it.value().toString());
    cfg.basisCustom = merged["basis_custom"].toString();
    cfg.ecpCustom = merged["ecp_custom"].toString();
    cfg.scfMaxiter = merged["scf_maxiter"].toInt(100);
    cfg.scfConvergence = merged["scf_convergence"].toString("tight");
    cfg.grid = merged["grid"].toString("fine");
    cfg.relativistic = relativisticMethodFromKey(merged["relativistic"].toString());
    cfg.riJ = merged["ri_j"].toBool();
    cfg.freezeCore = merged["freeze_core"].toBool();
    cfg.bsse = merged["bsse"].toBool();
    cfg.ccMaxiter = merged["cc_maxiter"].toInt(50);

    // Optimization, paths, fragments
    cfg.optMaxiter = merged["opt_maxiter"].toInt(100);
    cfg.optConvergence = merged["opt_convergence"].toString("default");
    cfg.numericalFrequencies = merged["numerical_frequencies"].toBool();

    for (const auto &value : merged["constraints"].toArray()) {
        const auto obj = value.toObject();
        NwchemConstraint c;
        c.atomKeys = idsFromJson(obj["atoms"]);
        if (document)
            c.atoms = document->resolveAtoms(c.atomKeys);
        c.value = obj["value"].toDouble();
        c.free = obj["free"].toBool();
        cfg.constraints << c;
    }

    cfg.scan.axis1.atomKeys = idsFromJson(merged["scan_atoms"]);
    if (document)
        cfg.scan.axis1.atoms = document->resolveAtoms(cfg.scan.axis1.atomKeys);
    cfg.scan.axis1.start = merged["scan_start"].toDouble(1.0);
    cfg.scan.axis1.end = merged["scan_end"].toDouble(2.0);
    cfg.scan.axis1.steps = merged["scan_steps"].toInt(6);
    cfg.scan.relaxed = merged["scan_relaxed"].toBool(true);
    cfg.scan.axis2.atomKeys = idsFromJson(merged["scan2_atoms"]);
    if (document)
        cfg.scan.axis2.atoms = document->resolveAtoms(cfg.scan.axis2.atomKeys);
    cfg.scan.axis2.start = merged["scan2_start"].toDouble(1.0);
    cfg.scan.axis2.end = merged["scan2_end"].toDouble(2.0);
    cfg.scan.axis2.steps = merged["scan2_steps"].toInt(6);

    cfg.irc.points = merged["irc_points"].toInt(30);
    cfg.irc.stride = merged["irc_stride"].toDouble(0.1);
    cfg.irc.direction = ircDirectionFromKey(merged["irc_direction"].toString());

    cfg.neb.beads = merged["neb_beads"].toInt(10);
    cfg.neb.spring = merged["neb_spring"].toDouble(1.0);
    cfg.neb.maxiter = merged["neb_maxiter"].toInt(50);
    cfg.neb.stepsize = merged["neb_stepsize"].toDouble(0.1);
    cfg.neb.rawEnd = merged["neb_end"].toObject();
    for (auto it = cfg.neb.rawEnd.begin(); it != cfg.neb.rawEnd.end(); ++it) {
        const auto arr = it.value().toArray();
        const Vec pos(arr.at(0).toDouble(qQNaN()), arr.at(1).toDouble(qQNaN()), arr.at(2).toDouble(qQNaN()));
        if (arr.size() == 3 && pos.allFinite()) {
            cfg.neb.endPositions.insert(it.key(), pos);
            if (document)
                if (const AtomId aid = document->resolveAtom(it.key()); aid.valid())
                    cfg.neb.resolvedEndPositions.insert(aid, pos);
        }
    }

    for (const auto &value : merged["fragment_guess"].toArray()) {
        const auto obj = value.toObject();
        NwchemFragmentConfig f;
        f.atomKeys = idsFromJson(obj["atoms"]);
        if (document) {
            f.atoms = document->resolveAtoms(f.atomKeys);
            for (const auto &id : f.atomKeys)
                if (const int idx = document->indexOf(document->resolveAtom(id)); idx >= 0)
                    f.atomIndices << idx;
            std::sort(f.atomIndices.begin(), f.atomIndices.end());
        }
        f.charge = obj["charge"].toInt();
        f.multiplicity = obj["multiplicity"].toInt(1);
        cfg.fragmentGuess << f;
    }

    // Environment, excited states, followup, properties, restart
    cfg.solvent = solventModelFromKey(merged["solvent"].toString());
    cfg.solventName = merged["solvent_name"].toString("dielectric");
    cfg.dielectric = merged["dielectric"].toDouble(78.4);
    cfg.includePointCharges = merged["include_point_charges"].toBool();

    cfg.tddft.enabled = merged["tddft"].toBool();
    cfg.tddft.roots = merged["tddft_roots"].toInt(10);
    cfg.tddft.triplets = merged["tddft_triplets"].toBool();
    cfg.tddft.tda = merged["tddft_tda"].toBool();
    cfg.tddft.cdspectrum = merged["tddft_cdspectrum"].toBool();
    cfg.tddft.root = merged["tddft_root"].toInt(1);

    cfg.followup.enabled = merged["followup"].toBool();
    cfg.followup.method = nwchemMethodFromKey(merged["followup_method"].toString());
    cfg.followup.functional = merged["followup_functional"].toString("b3lyp");
    cfg.followup.dispersion = nwchemDispersionFromKey(merged["followup_dispersion"].toString());
    cfg.followup.basis = merged["followup_basis"].toString("def2-tzvp");

    cfg.properties.mulliken = merged["prop_mulliken"].toBool();
    cfg.properties.esp = merged["prop_esp"].toBool();
    cfg.properties.nmr = merged["prop_nmr"].toBool();
    cfg.properties.spinspin = merged["prop_spinspin"].toBool();
    cfg.properties.spinspinPairs = spinSpinPairsFromKey(merged["spinspin_pairs"].toString());
    cfg.properties.polarizability = merged["prop_polarizability"].toBool();
    cfg.properties.raman = merged["prop_raman"].toBool();
    cfg.properties.epr = merged["prop_epr"].toBool();
    cfg.properties.ord = merged["prop_ord"].toBool();
    cfg.properties.espGrid = merged["prop_esp_grid"].toBool();
    cfg.properties.efieldGrid = merged["prop_efield_grid"].toBool();
    cfg.properties.gridPadding = merged["property_grid_padding"].toDouble(4.0);
    cfg.properties.gridPoints = merged["property_grid_points"].toInt(50);
    cfg.properties.ordStartNm = merged["ord_start_nm"].toDouble(400.0);
    cfg.properties.ordEndNm = merged["ord_end_nm"].toDouble(700.0);
    cfg.properties.ordPoints = merged["ord_points"].toInt(7);
    cfg.properties.ramanWavelengthNm = merged["raman_wavelength_nm"].toDouble(532.0);

    cfg.restart = nwchemRestart(merged);
    cfg.advanced = parseAdvanced(merged["advanced"].toObject());

    // Record parse errors for malformed types/enum values without mutating raw values.
    for (const auto &spec : nwchemSettingSpecs()) {
        if (spec.structural || !normalized.contains(spec.key))
            continue;
        const auto v = normalized.value(spec.key);
        const bool typeOk =
            (spec.kind == NwchemSettingKind::String || spec.kind == NwchemSettingKind::Choice)  ? v.isString()
            : (spec.kind == NwchemSettingKind::Integer || spec.kind == NwchemSettingKind::Real) ? v.isDouble()
            : spec.kind == NwchemSettingKind::Flag                                              ? v.isBool()
            : spec.kind == NwchemSettingKind::Object                                            ? v.isObject()
                                                                                                : v.isArray();
        if (!typeOk)
            cfg.parseErrors << NwchemConfigParseError{
                spec.key, "settings.type", tr("設定 %1 の型が不正です。").arg(spec.key), std::nullopt};
    }
    return cfg;
}

QJsonObject nwchemConfigToJson(const NwchemConfig &cfg, const Document &doc) {
    QJsonObject out = cfg.unknown;
    out["start"] = cfg.start;
    out["title"] = cfg.title;
    out["memory_mb"] = cfg.memoryMb;
    out["geometry_units"] = cfg.geometryUnits == CoordinateUnit::Bohr ? "bohr" : "angstrom";
    out["extra_input"] = cfg.extraInput;
    out["extra_tasks"] = cfg.extraTasks;

    out["method"] =
        nwchemMethodKey(cfg.method).isEmpty() ? cfg.raw["method"] : QJsonValue(nwchemMethodKey(cfg.method));
    out["task"] = nwchemTaskKey(cfg.task).isEmpty() ? cfg.raw["task"] : QJsonValue(nwchemTaskKey(cfg.task));
    out["basis"] = cfg.basis;
    out["functional"] = cfg.functional;
    out["xc_custom"] = cfg.xcCustom;
    out["reference"] = nwchemReferenceKey(cfg.reference).isEmpty()
                           ? cfg.raw["reference"]
                           : QJsonValue(nwchemReferenceKey(cfg.reference));
    out["dispersion"] = nwchemDispersionKey(cfg.dispersion).isEmpty()
                            ? cfg.raw["dispersion"]
                            : QJsonValue(nwchemDispersionKey(cfg.dispersion));
    out["basis_functions"] = basisFunctionKindKey(cfg.basisFunctions).isEmpty()
                                 ? cfg.raw["basis_functions"]
                                 : QJsonValue(basisFunctionKindKey(cfg.basisFunctions));
    QJsonObject overrides;
    for (auto it = cfg.basisOverrides.begin(); it != cfg.basisOverrides.end(); ++it)
        overrides[it.key()] = it.value();
    out["basis_overrides"] = overrides;
    out["basis_custom"] = cfg.basisCustom;
    out["ecp_custom"] = cfg.ecpCustom;
    out["scf_maxiter"] = cfg.scfMaxiter;
    out["scf_convergence"] = cfg.scfConvergence;
    out["grid"] = cfg.grid;
    out["relativistic"] = relativisticMethodKey(cfg.relativistic).isEmpty()
                              ? cfg.raw["relativistic"]
                              : QJsonValue(relativisticMethodKey(cfg.relativistic));
    out["ri_j"] = cfg.riJ;
    out["freeze_core"] = cfg.freezeCore;
    out["bsse"] = cfg.bsse;
    out["cc_maxiter"] = cfg.ccMaxiter;

    out["opt_maxiter"] = cfg.optMaxiter;
    out["opt_convergence"] = cfg.optConvergence;
    out["numerical_frequencies"] = cfg.numericalFrequencies;

    const auto atomKeysFor = [&](const Ids &keys, const AtomIds &ids) {
        if (!keys.isEmpty())
            return idsToJson(keys);
        return idsToJson(doc.externalIds(ids));
    };

    QJsonArray constraints;
    for (const auto &c : cfg.constraints) {
        QJsonObject obj{{"atoms", atomKeysFor(c.atomKeys, c.atoms)}, {"free", c.free}};
        if (!c.free)
            obj["value"] = c.value;
        constraints.append(obj);
    }
    out["constraints"] = constraints;

    out["scan_atoms"] = atomKeysFor(cfg.scan.axis1.atomKeys, cfg.scan.axis1.atoms);
    out["scan_start"] = cfg.scan.axis1.start;
    out["scan_end"] = cfg.scan.axis1.end;
    out["scan_steps"] = cfg.scan.axis1.steps;
    out["scan_relaxed"] = cfg.scan.relaxed;
    out["scan2_atoms"] = atomKeysFor(cfg.scan.axis2.atomKeys, cfg.scan.axis2.atoms);
    out["scan2_start"] = cfg.scan.axis2.start;
    out["scan2_end"] = cfg.scan.axis2.end;
    out["scan2_steps"] = cfg.scan.axis2.steps;

    out["irc_points"] = cfg.irc.points;
    out["irc_stride"] = cfg.irc.stride;
    out["irc_direction"] = ircDirectionKey(cfg.irc.direction).isEmpty()
                               ? cfg.raw["irc_direction"]
                               : QJsonValue(ircDirectionKey(cfg.irc.direction));

    out["neb_beads"] = cfg.neb.beads;
    out["neb_spring"] = cfg.neb.spring;
    out["neb_maxiter"] = cfg.neb.maxiter;
    out["neb_stepsize"] = cfg.neb.stepsize;
    if (!cfg.neb.endPositions.isEmpty()) {
        QJsonObject nebEnd;
        for (auto it = cfg.neb.endPositions.begin(); it != cfg.neb.endPositions.end(); ++it)
            nebEnd[it.key()] = vectorToJson(it.value());
        out["neb_end"] = nebEnd;
    } else {
        out["neb_end"] = cfg.neb.rawEnd;
    }

    QJsonArray fragments;
    for (const auto &f : cfg.fragmentGuess)
        fragments.append(QJsonObject{{"atoms", atomKeysFor(f.atomKeys, f.atoms)},
                                     {"charge", f.charge},
                                     {"multiplicity", f.multiplicity}});
    out["fragment_guess"] = fragments;

    out["solvent"] = solventModelKey(cfg.solvent).isEmpty() ? cfg.raw["solvent"]
                                                            : QJsonValue(solventModelKey(cfg.solvent));
    out["solvent_name"] = cfg.solventName;
    out["dielectric"] = cfg.dielectric;
    out["include_point_charges"] = cfg.includePointCharges;

    out["tddft"] = cfg.tddft.enabled;
    out["tddft_roots"] = cfg.tddft.roots;
    out["tddft_triplets"] = cfg.tddft.triplets;
    out["tddft_tda"] = cfg.tddft.tda;
    out["tddft_cdspectrum"] = cfg.tddft.cdspectrum;
    out["tddft_root"] = cfg.tddft.root;

    out["followup"] = cfg.followup.enabled;
    out["followup_method"] = nwchemMethodKey(cfg.followup.method).isEmpty()
                                 ? cfg.raw["followup_method"]
                                 : QJsonValue(nwchemMethodKey(cfg.followup.method));
    out["followup_functional"] = cfg.followup.functional;
    out["followup_dispersion"] = nwchemDispersionKey(cfg.followup.dispersion).isEmpty()
                                     ? cfg.raw["followup_dispersion"]
                                     : QJsonValue(nwchemDispersionKey(cfg.followup.dispersion));
    out["followup_basis"] = cfg.followup.basis;

    out["prop_mulliken"] = cfg.properties.mulliken;
    out["prop_esp"] = cfg.properties.esp;
    out["prop_nmr"] = cfg.properties.nmr;
    out["prop_spinspin"] = cfg.properties.spinspin;
    out["spinspin_pairs"] = spinSpinPairsKey(cfg.properties.spinspinPairs).isEmpty()
                                ? cfg.raw["spinspin_pairs"]
                                : QJsonValue(spinSpinPairsKey(cfg.properties.spinspinPairs));
    out["prop_polarizability"] = cfg.properties.polarizability;
    out["prop_raman"] = cfg.properties.raman;
    out["prop_epr"] = cfg.properties.epr;
    out["prop_ord"] = cfg.properties.ord;
    out["prop_esp_grid"] = cfg.properties.espGrid;
    out["prop_efield_grid"] = cfg.properties.efieldGrid;
    out["property_grid_padding"] = cfg.properties.gridPadding;
    out["property_grid_points"] = cfg.properties.gridPoints;
    out["ord_start_nm"] = cfg.properties.ordStartNm;
    out["ord_end_nm"] = cfg.properties.ordEndNm;
    out["ord_points"] = cfg.properties.ordPoints;
    out["raman_wavelength_nm"] = cfg.properties.ramanWavelengthNm;

    QJsonObject restartObj;
    if (cfg.restart.active()) {
        restartObj["mode"] = cfg.restart.mode;
        restartObj["job"] = cfg.restart.job;
        if (!cfg.restart.geometry.isEmpty())
            restartObj["geometry"] = cfg.restart.geometry;
        if (!cfg.restart.done.isEmpty())
            restartObj["done"] = QJsonArray::fromStringList(cfg.restart.done);
    }
    out["restart"] = restartObj;

    const auto adv = serializeAdvanced(cfg.advanced);
    if (!adv.isEmpty())
        out["advanced"] = adv;
    return out;
}

void setNwchemConfig(Document &document, const NwchemConfig &config) {
    document.setDataEntry("nwchem", nwchemConfigToJson(config, document));
}

const NwchemConfig &nwchemConfig(const Document &document) {
    struct Entry {
        Document document;
        bool english;
        NwchemConfig config;
    };
    constexpr std::size_t capacity = 16;
    thread_local std::list<Entry> cache;
    const bool lang = english();
    for (auto it = cache.begin(); it != cache.end(); ++it) {
        if (it->english == lang && it->document == document) {
            if (it != cache.begin())
                cache.splice(cache.begin(), cache, it);
            return cache.front().config;
        }
    }
    cache.push_front(
        Entry{document, lang, nwchemConfigFromJson(document.data().value("nwchem").toObject(), &document)});
    if (cache.size() > capacity)
        cache.pop_back();
    return cache.front().config;
}

bool nwchemScopeApplies(NwchemScope scope, const NwchemConfig &cfg, const Document *d) {
    const auto c = cfg.calculation();
    using Scope = NwchemScope;
    switch (scope) {
    case Scope::Always:
        return true;
    case Scope::Dft:
        return c.dft();
    case Scope::ReferenceScf:
        return !c.dft();
    case Scope::CustomXc:
        return c.dft() && cfg.functional == "custom";
    case Scope::Correlation:
        return c.correlated();
    case Scope::Mp2:
        return c.method == NwchemMethod::Mp2;
    case Scope::Ccsd:
        return c.ccsd();
    case Scope::Driver:
        return c.driver();
    case Scope::DriverOrIrc:
        return c.driver() || c.task == NwchemTask::Irc;
    case Scope::Optimization:
        return c.optimization();
    case Scope::UnconstrainedOptimization:
        return c.optimization() && cfg.constraints.isEmpty();
    case Scope::Frequency:
        return c.frequencies();
    case Scope::NumericalHessian:
        return c.frequencies() && d && nwchemNumericalFrequencies(*d);
    case Scope::AnalyticHessian:
        return c.frequencies() && d && !nwchemNumericalFrequencies(*d);
    case Scope::Irc:
        return c.task == NwchemTask::Irc;
    case Scope::Scan:
        return c.task == NwchemTask::Scan;
    case Scope::Neb:
        return c.task == NwchemTask::Neb;
    case Scope::Followup:
        return cfg.followup.enabled;
    case Scope::FollowupDft:
        return cfg.followup.enabled && cfg.followup.method == NwchemMethod::Dft;
    case Scope::Solvent:
        return cfg.solvent != SolventModel::None;
    case Scope::Dielectric:
        return cfg.solvent == SolventModel::Cosmo && cfg.solventName == "dielectric";
    case Scope::Cosmo:
        return cfg.solvent != SolventModel::None && (c.method == NwchemMethod::Hf || c.dft());
    case Scope::ExcitedToggle:
        return c.dft() && (c.task == NwchemTask::Energy || c.task == NwchemTask::Optimize);
    case Scope::Excited:
        return c.dft() && cfg.tddft.enabled;
    case Scope::ExcitedOptimization:
        return c.dft() && cfg.tddft.enabled && c.task == NwchemTask::Optimize;
    case Scope::Relativistic:
        return c.method == NwchemMethod::Hf || c.dft();
    case Scope::SpinSpin:
        return cfg.properties.spinspin;
    case Scope::Scan2:
        return c.task == NwchemTask::Scan && cfg.scan.twoDimensional();
    }
    return false;
}

QString canonicalEnergyKind(const QString &energyMethod, const QString &energySource) {
    const QString legacyBsse = QStringLiteral("・BSSE補正"); // i18n-exempt
    QString base = energyMethod.trimmed();
    bool bsse = energySource == "bsse_corrected";
    if (base.endsWith(legacyBsse)) {
        base.chop(legacyBsse.size());
        bsse = true;
    }
    if (base.isEmpty())
        return bsse ? QStringLiteral("|bsse") : QString();
    return bsse ? base + QStringLiteral("|bsse") : base;
}

bool CalculationSignature::sameConditions(const CalculationSignature &other) const {
    return dispersion == other.dispersion && basisFunctions == other.basisFunctions &&
           reference == other.reference && solvent == other.solvent && relativistic == other.relativistic &&
           grid == other.grid && riJ == other.riJ && freezeCore == other.freezeCore &&
           corrFreeze == other.corrFreeze && pointCharges == other.pointCharges &&
           hasGhosts == other.hasGhosts;
}

QJsonObject CalculationSignature::toJson() const {
    QJsonObject obj{{"formula", formula},
                    {"method_key", methodKey},
                    {"basis_key", basisKey},
                    {"dispersion", dispersion},
                    {"basis_functions", basisFunctions},
                    {"reference", reference},
                    {"solvent", solvent},
                    {"relativistic", relativistic},
                    {"grid", grid},
                    {"ri_j", riJ},
                    {"freeze_core", freezeCore},
                    {"point_charges", pointCharges},
                    {"has_ghosts", hasGhosts}};
    if (charge)
        obj["charge"] = *charge;
    if (multiplicity)
        obj["multiplicity"] = *multiplicity;
    if (corrFreeze)
        obj["corr_freeze"] = *corrFreeze;
    if (!energyKind.isEmpty())
        obj["energy_kind"] = energyKind;
    return obj;
}

CalculationSignature CalculationSignature::fromJson(const QJsonObject &json) {
    CalculationSignature sig;
    sig.formula = json["formula"].toString();
    if (json["charge"].isDouble())
        sig.charge = json["charge"].toInt();
    if (json["multiplicity"].isDouble())
        sig.multiplicity = json["multiplicity"].toInt();
    sig.methodKey = json["method_key"].toString();
    sig.basisKey = json["basis_key"].toString();
    sig.dispersion = json["dispersion"].toString("none");
    sig.basisFunctions = json["basis_functions"].toString();
    sig.reference = json["reference"].toString();
    sig.solvent = json["solvent"].toString("none");
    sig.relativistic = json["relativistic"].toString("none");
    sig.grid = json["grid"].toString();
    sig.riJ = json["ri_j"].toBool();
    sig.freezeCore = json["freeze_core"].toBool();
    if (json["corr_freeze"].isDouble())
        sig.corrFreeze = json["corr_freeze"].toInt();
    sig.pointCharges = json["point_charges"].toBool();
    sig.hasGhosts = json["has_ghosts"].toBool();
    sig.energyKind = json["energy_kind"].toString();
    return sig;
}

CalculationSignature calculationSignature(const Document &document, const QString &energyMethod,
                                          const QString &energySource) {
    const auto &initialCfg = nwchemConfig(document);
    const bool hasFollowup = initialCfg.followup.enabled;
    const Document finalDoc = hasFollowup ? nwchem_detail::followupDocument(document) : document;
    const auto &cfg = hasFollowup ? nwchemConfig(finalDoc) : initialCfg;
    const bool hasGhosts =
        std::any_of(finalDoc.atoms().begin(), finalDoc.atoms().end(), [](const Atom &a) { return a.ghost; });
    return signatureFromConfig(cfg, finalDoc.formula(), finalDoc.charge(), finalDoc.multiplicity(),
                               !finalDoc.pointCharges().isEmpty(), hasGhosts, energyMethod, energySource);
}

CalculationSignature calculationSignatureFromSettings(const QJsonObject &calculation, const QString &formula,
                                                      std::optional<int> charge,
                                                      std::optional<int> multiplicity, bool hasPointCharges,
                                                      bool hasGhosts, const QString &energyMethod,
                                                      const QString &energySource) {
    QJsonObject effective = calculation;
    auto cfg = nwchemConfigFromJson(effective);
    if (cfg.followup.enabled) {
        effective = cfg.raw;
        effective["method"] = effective["followup_method"];
        effective["functional"] = effective["followup_functional"];
        effective["dispersion"] = effective["followup_dispersion"];
        effective["basis"] = effective["followup_basis"];
        effective["xc_custom"] = "";
        effective["basis_overrides"] = QJsonObject();
        effective["basis_custom"] = "";
        effective["ecp_custom"] = "";
        effective["task"] = "energy";
        effective["tddft"] = false;
        effective["followup"] = false;
        effective["bsse"] = false;
        cfg = nwchemConfigFromJson(effective);
    }
    return signatureFromConfig(cfg, formula, charge, multiplicity, hasPointCharges, hasGhosts, energyMethod,
                               energySource);
}

} // namespace mf
