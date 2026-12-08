// SPDX-License-Identifier: GPL-2.0-or-later
#include "results/result_properties.h"
#include <QJsonArray>
#include <cmath>

namespace mf {
namespace {
QJsonArray doubleArray(const QVector<double> &values) {
    QJsonArray out;
    for (double v : values)
        out.append(v);
    return out;
}

QJsonArray tensorArray(const std::array<double, 9> &values) {
    QJsonArray out;
    for (double v : values)
        out.append(v);
    return out;
}

QVector<double> readDoubleArray(const QJsonArray &arr) {
    QVector<double> out;
    out.reserve(arr.size());
    for (const auto &v : arr)
        out.append(v.toDouble());
    return out;
}

std::array<double, 9> readTensorArray(const QJsonArray &arr) {
    std::array<double, 9> out{};
    for (int i = 0; i < 9 && i < arr.size(); ++i)
        out[i] = arr[i].toDouble();
    return out;
}

ResultThresholds readThresholds(const QJsonObject &o) {
    ResultThresholds t;
    if (o.contains("gmax"))
        t.gmax = o["gmax"].toDouble();
    if (o.contains("grms"))
        t.grms = o["grms"].toDouble();
    if (o.contains("xmax"))
        t.xmax = o["xmax"].toDouble();
    if (o.contains("xrms"))
        t.xrms = o["xrms"].toDouble();
    return t;
}

std::optional<int> matchingFrameIndex(const ResultData &data, const QString &xyz) {
    if (xyz.isEmpty())
        return std::nullopt;
    for (int i = int(data.frames.size()) - 1; i >= 0; --i)
        if (data.frames[i].molecule.xyz() == xyz)
            return i;
    return std::nullopt;
}
} // namespace

std::optional<ResultFinalEnergy> resultFinalEnergy(const ResultData &data) {
    return data.finalEnergy;
}

std::optional<bool> resultOptimizationConverged(const ResultData &data) {
    return data.optimization.converged;
}

std::optional<ResultDipole> resultDipole(const ResultData &data) {
    return data.dipole;
}

const Document *resultDipoleGeometry(const ResultData &data) {
    if (!data.dipole)
        return nullptr;
    if (data.dipole->frameIndex && *data.dipole->frameIndex >= 0 &&
        *data.dipole->frameIndex < data.frames.size())
        return &data.frames[*data.dipole->frameIndex].molecule;
    if (data.dipole->fallbackGeometry)
        return &*data.dipole->fallbackGeometry;
    return nullptr;
}

const Document *resultPolarizabilityGeometry(const ResultData &data) {
    if (!data.polarizability)
        return nullptr;
    if (data.polarizability->frameIndex && *data.polarizability->frameIndex >= 0 &&
        *data.polarizability->frameIndex < data.frames.size())
        return &data.frames[*data.polarizability->frameIndex].molecule;
    if (data.polarizability->fallbackGeometry)
        return &*data.polarizability->fallbackGeometry;
    return nullptr;
}

QJsonObject resultFinalEnergyJson(const ResultFinalEnergy &energy) {
    return {{"hartree", energy.hartree},
            {"method", energy.method},
            {"source", resultEnergySourceName(energy.source)}};
}

QJsonObject resultBsseJson(const ResultBsse &bsse) {
    QJsonObject o{
        {"error", bsse.error}, {"supermolecular", bsse.supermolecular}, {"corrected", bsse.corrected}};
    if (bsse.nwchemError)
        o["nwchem_error"] = *bsse.nwchemError;
    if (bsse.interaction)
        o["interaction"] = *bsse.interaction;
    if (bsse.interactionUncorrected)
        o["interaction_uncorrected"] = *bsse.interactionUncorrected;
    return o;
}

QJsonObject resultThresholdsJson(const ResultThresholds &thresholds) {
    QJsonObject o;
    if (thresholds.gmax)
        o["gmax"] = *thresholds.gmax;
    if (thresholds.grms)
        o["grms"] = *thresholds.grms;
    if (thresholds.xmax)
        o["xmax"] = *thresholds.xmax;
    if (thresholds.xrms)
        o["xrms"] = *thresholds.xrms;
    return o;
}

QJsonArray resultThermochemistryJson(const QVector<ResultThermochemistry> &items) {
    QJsonArray out;
    for (const auto &t : items) {
        QJsonObject o{{"temperature", t.temperature}};
        if (t.zpeKcal)
            o["zpe_kcal"] = *t.zpeKcal;
        if (t.energyKcal)
            o["energy_kcal"] = *t.energyKcal;
        if (t.enthalpyKcal)
            o["enthalpy_kcal"] = *t.enthalpyKcal;
        if (t.entropyCal)
            o["entropy_cal"] = *t.entropyCal;
        if (t.cvCal)
            o["cv_cal"] = *t.cvCal;
        if (t.entropyTranslationalCal)
            o["entropy_translational_cal"] = *t.entropyTranslationalCal;
        if (t.entropyRotationalCal)
            o["entropy_rotational_cal"] = *t.entropyRotationalCal;
        if (t.entropyVibrationalCal)
            o["entropy_vibrational_cal"] = *t.entropyVibrationalCal;
        if (t.frequencyScale)
            o["nwchem_frequency_scale"] = *t.frequencyScale;
        if (t.symmetryNumber)
            o["symmetry_number"] = *t.symmetryNumber;
        out.append(o);
    }
    return out;
}

QJsonObject resultPropertiesJson(const ResultData &data) {
    QJsonObject p;
    if (data.finalEnergy)
        p["final_energy"] = resultFinalEnergyJson(*data.finalEnergy);
    if (data.bsse)
        p["bsse"] = resultBsseJson(*data.bsse);
    if (data.optimization.converged)
        p["optimization"] = *data.optimization.converged ? "converged" : "not_converged";
    if (!data.optimization.thresholds.isEmpty())
        p["thresholds"] = resultThresholdsJson(data.optimization.thresholds);
    if (!data.thermochemistry.isEmpty())
        p["thermochemistry"] = resultThermochemistryJson(data.thermochemistry);
    if (data.solvation && !data.solvation->isEmpty()) {
        QJsonObject s;
        if (data.solvation->gas)
            s["gas"] = *data.solvation->gas;
        if (data.solvation->solution)
            s["solution"] = *data.solvation->solution;
        if (data.solvation->smdDg)
            s["smd_dg"] = *data.solvation->smdDg;
        if (data.solvation->smdTotal)
            s["smd_total"] = *data.solvation->smdTotal;
        p["solvation"] = s;
    }
    if (data.spinMultiplicity)
        p["spin_multiplicity"] = *data.spinMultiplicity;
    if (!data.scan.isEmpty()) {
        QJsonArray rows;
        for (const auto &pt : data.scan) {
            QJsonObject o{{"point", pt.point},
                          {"points", pt.points},
                          {"coordinate", pt.coordinate},
                          {"value", pt.value},
                          {"energy", pt.energy}};
            if (pt.value2) {
                o["coordinate2"] = pt.coordinate2;
                o["value2"] = *pt.value2;
            }
            if (pt.frame)
                o["frame"] = *pt.frame;
            rows.append(o);
        }
        p["scan"] = rows;
    }
    if (data.neb) {
        QJsonObject o;
        QJsonArray pts;
        for (const auto &pt : data.neb->points) {
            QJsonObject po{{"bead", pt.bead}, {"energy", pt.energy}};
            if (pt.frame)
                po["frame"] = *pt.frame;
            if (pt.distance)
                po["distance"] = *pt.distance;
            pts.append(po);
        }
        o["points"] = pts;
        o["iteration"] = data.neb->iteration;
        if (!data.neb->steps.isEmpty()) {
            QJsonArray steps;
            for (const auto &st : data.neb->steps)
                steps.append(QJsonObject{{"step", st.step},
                                         {"energy", st.energy},
                                         {"midpoint", st.midpoint},
                                         {"minimum", st.minimum},
                                         {"maximum", st.maximum},
                                         {"gmax", st.gmax},
                                         {"grms", st.grms},
                                         {"xrms", st.xrms},
                                         {"xmax", st.xmax}});
            o["steps"] = steps;
        }
        if (!data.neb->thresholds.isEmpty())
            o["thresholds"] = resultThresholdsJson(data.neb->thresholds);
        if (data.neb->converged)
            o["converged"] = *data.neb->converged;
        p["neb"] = o;
    }
    if (data.irc) {
        QJsonObject o;
        QJsonArray pts;
        for (const auto &pt : data.irc->points)
            pts.append(QJsonObject{{"direction", pt.direction},
                                   {"point", pt.point},
                                   {"energy", pt.energy},
                                   {"s", pt.s},
                                   {"frame", pt.frame}});
        o["points"] = pts;
        o["directions"] = QJsonArray::fromStringList(data.irc->directions);
        o["complete"] = data.irc->complete;
        if (data.irc->tsEnergy)
            o["ts_energy"] = *data.irc->tsEnergy;
        if (data.irc->tsFrame >= 0 || data.irc->tsEnergy)
            o["ts_frame"] = data.irc->tsFrame;
        p["irc"] = o;
    }
    if (data.bundleName)
        p["result_bundle"] = QJsonObject{{"name", *data.bundleName}};
    if (data.nmrDisplay)
        p["nmr_display"] = QJsonObject{{"references", data.nmrDisplay->references},
                                       {"reference_name", data.nmrDisplay->referenceName},
                                       {"parameters", data.nmrDisplay->parameters},
                                       {"automatic_width", data.nmrDisplay->automaticWidth}};
    if (data.dipole) {
        QJsonObject o{{"x", data.dipole->au.x()},
                      {"y", data.dipole->au.y()},
                      {"z", data.dipole->au.z()},
                      {"debye", data.dipole->debye},
                      {"origin", data.dipole->origin}};
        if (const auto *geom = resultDipoleGeometry(data))
            o["geometry"] = geom->xyz();
        p["dipole"] = o;
    }
    if (data.polarizability) {
        QJsonObject o{{"isotropic", data.polarizability->isotropic},
                      {"tensor", tensorArray(data.polarizability->tensor)}};
        if (data.polarizability->anisotropy)
            o["anisotropy"] = *data.polarizability->anisotropy;
        if (data.polarizability->frequency)
            o["frequency"] = *data.polarizability->frequency;
        if (const auto *geom = resultPolarizabilityGeometry(data))
            o["geometry"] = geom->xyz();
        p["polarizability"] = o;
    }
    if (!data.population.mulliken.isEmpty())
        p["mulliken"] = doubleArray(data.population.mulliken);
    if (!data.population.valency.isEmpty())
        p["valency"] = doubleArray(data.population.valency);
    if (!data.population.freeElectrons.isEmpty())
        p["free_electrons"] = doubleArray(data.population.freeElectrons);
    if (data.population.hasBondIndices || !data.population.bondIndices.isEmpty()) {
        QJsonArray rows;
        for (const auto &b : data.population.bondIndices)
            rows.append(QJsonObject{{"a", b.a}, {"b", b.b}, {"value", b.value}});
        p["bond_indices"] = rows;
    }
    if (data.population.bondIndicesOmitted > 0)
        p["bond_indices_omitted"] = double(data.population.bondIndicesOmitted);
    if (!data.population.esp.isEmpty())
        p["esp"] = doubleArray(data.population.esp);
    if (!data.population.resp.isEmpty())
        p["resp"] = doubleArray(data.population.resp);
    if (!data.shielding.isEmpty()) {
        QJsonArray rows;
        for (const auto &s : data.shielding) {
            QJsonObject o{{"atom", s.atom}, {"element", s.element}, {"isotropic", s.isotropic}};
            if (s.anisotropy)
                o["anisotropy"] = *s.anisotropy;
            rows.append(o);
        }
        p["shielding"] = rows;
    }
    if (!data.spinspin.isEmpty()) {
        QJsonArray rows;
        for (const auto &c : data.spinspin)
            rows.append(QJsonObject{
                {"a", c.a}, {"b", c.b}, {"isotope_a", c.isotopeA}, {"isotope_b", c.isotopeB}, {"hz", c.hz}});
        p["spinspin"] = rows;
    }
    if (data.epr.gshiftPpt)
        p["epr_gshift_ppt"] = tensorArray(*data.epr.gshiftPpt);
    if (!data.epr.hyperfine.isEmpty()) {
        QJsonArray rows;
        for (const auto &h : data.epr.hyperfine)
            rows.append(QJsonObject{
                {"atom", h.atom}, {"element", h.element}, {"tensor_mhz", tensorArray(h.tensorMhz)}});
        p["epr_hyperfine"] = rows;
    }
    if (data.tddft)
        p["tddft"] = QJsonObject{{"alpha_electrons", data.tddft->alphaElectrons},
                                 {"beta_electrons", data.tddft->betaElectrons}};
    if (!data.ecd.isEmpty()) {
        QJsonArray rows;
        for (const auto &e : data.ecd)
            rows.append(QJsonObject{{"root", e.root},
                                    {"spin", e.spin},
                                    {"ev", e.ev},
                                    {"strength", e.strength},
                                    {"unit", e.unit},
                                    {"gauge", e.gauge},
                                    {"excitation", e.excitation}});
        p["ecd"] = rows;
    }
    if (!data.ord.isEmpty()) {
        QJsonArray rows;
        for (const auto &o : data.ord)
            rows.append(QJsonObject{{"frequency_au", o.frequencyAu},
                                    {"wavelength_nm", o.wavelengthNm},
                                    {"isotropic", o.isotropic},
                                    {"tensor", tensorArray(o.tensor)},
                                    {"unit", o.unit},
                                    {"gauge", o.gauge}});
        p["ord"] = rows;
    }
    if (!data.raman.isEmpty()) {
        QJsonArray rows;
        for (const auto &r : data.raman) {
            QJsonObject o{
                {"raman_index", r.ramanIndex}, {"frequency", r.frequency}, {"activity", r.activity}};
            if (r.mode)
                o["mode"] = *r.mode;
            rows.append(o);
        }
        p["raman"] = rows;
    }
    if (data.ramanWavelengthNm)
        p["raman_wavelength_nm"] = *data.ramanWavelengthNm;
    return p;
}

void applyResultPropertiesJson(ResultData &data, const QJsonObject &p) {
    if (const auto fe = p.value("final_energy").toObject(); !fe.isEmpty())
        data.finalEnergy = ResultFinalEnergy{fe["hartree"].toDouble(), fe["method"].toString(),
                                             parseResultEnergySource(fe["source"].toString())};
    if (const auto b = p.value("bsse").toObject(); !b.isEmpty()) {
        ResultBsse bsse{b["error"].toDouble(), b["supermolecular"].toDouble(), b["corrected"].toDouble()};
        if (b.contains("nwchem_error"))
            bsse.nwchemError = b["nwchem_error"].toDouble();
        if (b.contains("interaction"))
            bsse.interaction = b["interaction"].toDouble();
        if (b.contains("interaction_uncorrected"))
            bsse.interactionUncorrected = b["interaction_uncorrected"].toDouble();
        data.bsse = bsse;
    }
    if (p.contains("optimization"))
        data.optimization.converged = p.value("optimization").toString() == "converged";
    if (const auto t = p.value("thresholds").toObject(); !t.isEmpty())
        data.optimization.thresholds = readThresholds(t);
    for (const auto &v : p.value("thermochemistry").toArray()) {
        const auto o = v.toObject();
        ResultThermochemistry t;
        t.temperature = o["temperature"].toDouble();
        if (o.contains("zpe_kcal"))
            t.zpeKcal = o["zpe_kcal"].toDouble();
        if (o.contains("energy_kcal"))
            t.energyKcal = o["energy_kcal"].toDouble();
        if (o.contains("enthalpy_kcal"))
            t.enthalpyKcal = o["enthalpy_kcal"].toDouble();
        if (o.contains("entropy_cal"))
            t.entropyCal = o["entropy_cal"].toDouble();
        if (o.contains("cv_cal"))
            t.cvCal = o["cv_cal"].toDouble();
        if (o.contains("entropy_translational_cal"))
            t.entropyTranslationalCal = o["entropy_translational_cal"].toDouble();
        if (o.contains("entropy_rotational_cal"))
            t.entropyRotationalCal = o["entropy_rotational_cal"].toDouble();
        if (o.contains("entropy_vibrational_cal"))
            t.entropyVibrationalCal = o["entropy_vibrational_cal"].toDouble();
        if (o.contains("nwchem_frequency_scale"))
            t.frequencyScale = o["nwchem_frequency_scale"].toDouble();
        if (o.contains("symmetry_number"))
            t.symmetryNumber = o["symmetry_number"].toDouble();
        data.thermochemistry.append(t);
    }
    if (const auto s = p.value("solvation").toObject(); !s.isEmpty()) {
        ResultSolvation solv;
        if (s.contains("gas"))
            solv.gas = s["gas"].toDouble();
        if (s.contains("solution"))
            solv.solution = s["solution"].toDouble();
        if (s.contains("smd_dg"))
            solv.smdDg = s["smd_dg"].toDouble();
        if (s.contains("smd_total"))
            solv.smdTotal = s["smd_total"].toDouble();
        data.solvation = solv;
    }
    if (p.contains("spin_multiplicity"))
        data.spinMultiplicity = p.value("spin_multiplicity").toDouble();
    for (const auto &v : p.value("scan").toArray()) {
        const auto o = v.toObject();
        ResultScanPoint pt;
        pt.point = o["point"].toInt();
        pt.points = o["points"].toInt();
        pt.coordinate = o["coordinate"].toString();
        pt.value = o["value"].toDouble();
        pt.energy = o["energy"].toDouble();
        if (o.contains("value2")) {
            pt.coordinate2 = o["coordinate2"].toString();
            pt.value2 = o["value2"].toDouble();
        }
        if (o.contains("frame"))
            pt.frame = o["frame"].toInt();
        data.scan.append(pt);
    }
    if (const auto n = p.value("neb").toObject(); !n.isEmpty()) {
        ResultNeb neb;
        neb.iteration = n["iteration"].toInt();
        for (const auto &v : n["points"].toArray()) {
            const auto o = v.toObject();
            ResultNebPoint pt{o["bead"].toInt(), o["energy"].toDouble()};
            if (o.contains("frame"))
                pt.frame = o["frame"].toInt();
            if (o.contains("distance"))
                pt.distance = o["distance"].toDouble();
            neb.points.append(pt);
        }
        for (const auto &v : n["steps"].toArray()) {
            const auto o = v.toObject();
            neb.steps.append(ResultNebStep{o["step"].toInt(), o["energy"].toDouble(),
                                           o["midpoint"].toDouble(), o["minimum"].toDouble(),
                                           o["maximum"].toDouble(), o["gmax"].toDouble(),
                                           o["grms"].toDouble(), o["xrms"].toDouble(), o["xmax"].toDouble()});
        }
        neb.thresholds = readThresholds(n["thresholds"].toObject());
        if (n.contains("converged"))
            neb.converged = n["converged"].toBool();
        data.neb = std::move(neb);
    }
    if (const auto ic = p.value("irc").toObject(); !ic.isEmpty()) {
        ResultIrc irc;
        for (const auto &v : ic["points"].toArray()) {
            const auto o = v.toObject();
            irc.points.append(ResultIrcPoint{o["direction"].toString(), o["point"].toInt(),
                                             o["energy"].toDouble(), o["s"].toDouble(),
                                             o["frame"].toInt(-1)});
        }
        for (const auto &v : ic["directions"].toArray())
            irc.directions.append(v.toString());
        irc.complete = ic["complete"].toBool();
        if (ic.contains("ts_energy"))
            irc.tsEnergy = ic["ts_energy"].toDouble();
        irc.tsFrame = ic["ts_frame"].toInt(-1);
        data.irc = std::move(irc);
    }
    if (const auto b = p.value("result_bundle").toObject(); !b.isEmpty())
        data.bundleName = b["name"].toString();
    if (const auto nd = p.value("nmr_display").toObject(); !nd.isEmpty())
        data.nmrDisplay = NmrDisplay{nd["references"].toObject(), nd["parameters"].toObject(),
                                     nd["reference_name"].toString(), nd["automatic_width"].toBool(true)};
    if (const auto d = p.value("dipole").toObject(); !d.isEmpty()) {
        ResultDipole dip;
        dip.au = Vec(d["x"].toDouble(), d["y"].toDouble(), d["z"].toDouble());
        dip.debye = d["debye"].toDouble();
        dip.origin = d["origin"].toString("nwchem_multipole_origin");
        if (const auto geom = d["geometry"].toString(); !geom.isEmpty()) {
            if (const auto idx = matchingFrameIndex(data, geom))
                dip.frameIndex = *idx;
            else
                dip.fallbackGeometry = Document::fromXyz(geom);
        }
        data.dipole = std::move(dip);
    }
    if (const auto pol = p.value("polarizability").toObject(); !pol.isEmpty()) {
        ResultPolarizability rp;
        rp.isotropic = pol["isotropic"].toDouble();
        if (pol.contains("anisotropy"))
            rp.anisotropy = pol["anisotropy"].toDouble();
        if (pol.contains("frequency"))
            rp.frequency = pol["frequency"].toDouble();
        rp.tensor = readTensorArray(pol["tensor"].toArray());
        if (const auto geom = pol["geometry"].toString(); !geom.isEmpty()) {
            if (const auto idx = matchingFrameIndex(data, geom))
                rp.frameIndex = *idx;
            else
                rp.fallbackGeometry = Document::fromXyz(geom);
        }
        data.polarizability = std::move(rp);
    }
    if (p.contains("mulliken"))
        data.population.mulliken = readDoubleArray(p["mulliken"].toArray());
    if (p.contains("valency"))
        data.population.valency = readDoubleArray(p["valency"].toArray());
    if (p.contains("free_electrons"))
        data.population.freeElectrons = readDoubleArray(p["free_electrons"].toArray());
    if (p.contains("bond_indices")) {
        data.population.hasBondIndices = true;
        for (const auto &v : p["bond_indices"].toArray()) {
            const auto o = v.toObject();
            data.population.bondIndices.append(
                ResultBondIndex{o["a"].toInt(), o["b"].toInt(), o["value"].toDouble()});
        }
    }
    if (p.contains("bond_indices_omitted"))
        data.population.bondIndicesOmitted = qint64(p["bond_indices_omitted"].toDouble());
    if (p.contains("esp"))
        data.population.esp = readDoubleArray(p["esp"].toArray());
    if (p.contains("resp"))
        data.population.resp = readDoubleArray(p["resp"].toArray());
    for (const auto &v : p.value("shielding").toArray()) {
        const auto o = v.toObject();
        ResultShielding s{o["atom"].toInt(), o["element"].toString(), o["isotropic"].toDouble()};
        if (o.contains("anisotropy"))
            s.anisotropy = o["anisotropy"].toDouble();
        data.shielding.append(s);
    }
    for (const auto &v : p.value("spinspin").toArray()) {
        const auto o = v.toObject();
        data.spinspin.append(ResultSpinSpin{o["a"].toInt(), o["b"].toInt(), o["isotope_a"].toString(),
                                            o["isotope_b"].toString(), o["hz"].toDouble()});
    }
    if (p.contains("epr_gshift_ppt"))
        data.epr.gshiftPpt = readTensorArray(p["epr_gshift_ppt"].toArray());
    for (const auto &v : p.value("epr_hyperfine").toArray()) {
        const auto o = v.toObject();
        data.epr.hyperfine.append(ResultEprHyperfine{o["atom"].toInt(), o["element"].toString(),
                                                     readTensorArray(o["tensor_mhz"].toArray())});
    }
    if (const auto td = p.value("tddft").toObject(); !td.isEmpty())
        data.tddft = ResultTddftInfo{td["alpha_electrons"].toInt(), td["beta_electrons"].toInt()};
    for (const auto &v : p.value("ecd").toArray()) {
        const auto o = v.toObject();
        data.ecd.append(ResultEcd{o["root"].toInt(), o["spin"].toString(), o["ev"].toDouble(),
                                  o["strength"].toDouble(), o["unit"].toString("1e-40 esu^2 cm^2"),
                                  o["gauge"].toString("length"), o["excitation"].toInt(-1)});
    }
    for (const auto &v : p.value("ord").toArray()) {
        const auto o = v.toObject();
        data.ord.append(ResultOrd{o["frequency_au"].toDouble(), o["wavelength_nm"].toDouble(),
                                  o["isotropic"].toDouble(), readTensorArray(o["tensor"].toArray()),
                                  o["unit"].toString("au"), o["gauge"].toString("giao")});
    }
    for (const auto &v : p.value("raman").toArray()) {
        const auto o = v.toObject();
        ResultRaman r{o["raman_index"].toInt(), o["frequency"].toDouble(), o["activity"].toDouble()};
        if (o.contains("mode"))
            r.mode = o["mode"].toInt();
        data.raman.append(r);
    }
    if (p.contains("raman_wavelength_nm"))
        data.ramanWavelengthNm = p.value("raman_wavelength_nm").toDouble();
}
} // namespace mf
