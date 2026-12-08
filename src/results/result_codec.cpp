// SPDX-License-Identifier: GPL-2.0-or-later
#include "results/result_codec.h"
#include "foundation/files.h"
#include "foundation/i18n.h"
#include "results/result_parsing.h"
#include "results/results.h"
#include <QDataStream>
#include <QIODevice>
#include <QJsonDocument>
#include <cmath>
#include <cstring>

namespace mf {
namespace result_detail {
namespace {
constexpr quint16 AtomFlagGhost = 1u << 0;
constexpr quint16 AtomFlagFixed = 1u << 1;
constexpr quint16 AtomFlagAutomaticH = 1u << 2;
constexpr quint16 AtomFlagName = 1u << 3;
constexpr quint16 AtomFlagStereo = 1u << 4;
constexpr quint16 AtomFlagCharge = 1u << 5;
constexpr quint16 AtomFlagRadical = 1u << 6;
constexpr quint16 AtomFlagIsotope = 1u << 7;
constexpr quint16 AtomFlagMass = 1u << 8;

bool canPackCompact(const Document &d) {
    if (!d.residues().isEmpty() || !d.chains().isEmpty() || !d.parts().isEmpty() || !d.centers().isEmpty() ||
        !d.pointCharges().isEmpty() || !d.envelope().isEmpty())
        return false;
    const auto &data = d.data();
    if (data.size() > 1 || (data.size() == 1 && !data.contains("id")))
        return false;
    for (const auto &a : d.atoms())
        if (!a.extra.isEmpty())
            return false;
    return true;
}

void writeVec(QDataStream &s, const Vec &v) {
    s << v.x() << v.y() << v.z();
}

Vec readVec(QDataStream &s) {
    double x = 0, y = 0, z = 0;
    s >> x >> y >> z;
    return Vec(x, y, z);
}

void writeOptDouble(QDataStream &s, const std::optional<double> &v) {
    s << v.has_value();
    if (v)
        s << *v;
}

std::optional<double> readOptDouble(QDataStream &s) {
    bool present = false;
    s >> present;
    if (!present)
        return std::nullopt;
    double value = 0;
    s >> value;
    return value;
}

void writeOptInt(QDataStream &s, const std::optional<int> &v) {
    s << v.has_value();
    if (v)
        s << qint32(*v);
}

std::optional<int> readOptInt(QDataStream &s) {
    bool present = false;
    s >> present;
    if (!present)
        return std::nullopt;
    qint32 value = 0;
    s >> value;
    return int(value);
}

void writeOptBool(QDataStream &s, const std::optional<bool> &v) {
    s << quint8(!v ? 0 : (*v ? 2 : 1));
}

std::optional<bool> readOptBool(QDataStream &s) {
    quint8 tag = 0;
    s >> tag;
    if (tag == 0)
        return std::nullopt;
    if (tag == 1)
        return false;
    if (tag == 2)
        return true;
    fail(tr("結果の転送形式が不正です。"));
}

void writeTensor(QDataStream &s, const std::array<double, 9> &t) {
    for (double v : t)
        s << v;
}

std::array<double, 9> readTensor(QDataStream &s) {
    std::array<double, 9> t{};
    for (double &v : t)
        s >> v;
    return t;
}

void writeThresholds(QDataStream &s, const ResultThresholds &t) {
    writeOptDouble(s, t.gmax);
    writeOptDouble(s, t.grms);
    writeOptDouble(s, t.xmax);
    writeOptDouble(s, t.xrms);
}

ResultThresholds readThresholds(QDataStream &s) {
    ResultThresholds t;
    t.gmax = readOptDouble(s);
    t.grms = readOptDouble(s);
    t.xmax = readOptDouble(s);
    t.xrms = readOptDouble(s);
    return t;
}

void writeDoubleVector(QDataStream &s, const QVector<double> &values) {
    s << qint32(values.size());
    for (double v : values)
        s << v;
}

int readCount(QDataStream &s, int max) {
    qint32 n = 0;
    s >> n;
    if (s.status() != QDataStream::Ok || n < 0 || n > max)
        fail(tr("結果の転送件数が不正です。"));
    return n;
}

QVector<double> readDoubleVector(QDataStream &s, int max) {
    const int n = readCount(s, max);
    QVector<double> out;
    out.reserve(n);
    for (int i = 0; i < n; ++i) {
        double v = 0;
        s >> v;
        out.append(v);
    }
    return out;
}

void writeCompactDocument(QDataStream &s, const Document &d) {
    if (!canPackCompact(d)) {
        s << quint8(2) << QJsonDocument(d.toJson()).toJson(QJsonDocument::Compact);
        return;
    }
    const QString docId = d.data().value("id").toString();
    if (d.isEmpty() && d.bonds().isEmpty()) {
        s << quint8(0) << docId << qint32(d.charge()) << qint32(d.multiplicity());
        return;
    }
    s << quint8(1) << docId << qint32(d.charge()) << qint32(d.multiplicity()) << qint32(d.atomCount());
    for (const auto &a : d.atoms()) {
        const auto &el = element(a.element);
        const quint8 z =
            (el.symbol == a.element && el.number > 0 && el.number <= 255) ? quint8(el.number) : 0;
        s << z;
        if (z == 0)
            s << a.element;
        writeVec(s, a.position);
        quint16 flags = 0;
        if (a.ghost)
            flags |= AtomFlagGhost;
        if (a.fixed)
            flags |= AtomFlagFixed;
        if (a.automaticH)
            flags |= AtomFlagAutomaticH;
        if (!a.name.isEmpty())
            flags |= AtomFlagName;
        if (!a.stereo.isEmpty())
            flags |= AtomFlagStereo;
        if (a.charge != 0)
            flags |= AtomFlagCharge;
        if (a.radical != 0)
            flags |= AtomFlagRadical;
        if (a.isotope != 0)
            flags |= AtomFlagIsotope;
        if (a.mass != 0)
            flags |= AtomFlagMass;
        s << flags;
        if (flags & AtomFlagName)
            s << a.name;
        if (flags & AtomFlagStereo)
            s << a.stereo;
        if (flags & AtomFlagCharge)
            s << qint32(a.charge);
        if (flags & AtomFlagRadical)
            s << qint32(a.radical);
        if (flags & AtomFlagIsotope)
            s << qint32(a.isotope);
        if (flags & AtomFlagMass)
            s << a.mass;
        s << d.externalId(a.id).toUtf8();
    }
    s << qint32(d.bonds().size());
    for (const auto &b : d.bonds()) {
        const quint32 ia = quint32(d.indexOf(b.a));
        const quint32 ib = quint32(d.indexOf(b.b));
        s << ia << ib << quint8(b.kind) << quint8(b.source) << quint8(!b.stereo.isEmpty());
        if (!b.stereo.isEmpty())
            s << b.stereo;
    }
}

Document readCompactDocument(QDataStream &s) {
    quint8 mode = 0;
    s >> mode;
    if (s.status() != QDataStream::Ok)
        fail(tr("結果の転送形式が不正です。"));
    if (mode == 2) {
        QByteArray b;
        s >> b;
        return Document::fromJson(parseJson(b));
    }
    if (mode != 0 && mode != 1)
        fail(tr("結果の転送形式が不正です。"));
    QString docId;
    qint32 charge = 0, multiplicity = 1;
    s >> docId >> charge >> multiplicity;
    Document d;
    if (!docId.isEmpty())
        d.setDataEntry("id", docId);
    d.setCharge(charge);
    d.setMultiplicity(multiplicity);
    if (mode == 0)
        return d;
    const int atomCount = readCount(s, maxAtoms);
    QVector<AtomId> ids;
    ids.reserve(atomCount);
    for (int i = 0; i < atomCount; ++i) {
        Atom a;
        quint8 z = 0;
        s >> z;
        if (z == 0)
            s >> a.element;
        else
            a.element = symbol(z);
        a.position = readVec(s);
        quint16 flags = 0;
        s >> flags;
        a.ghost = (flags & AtomFlagGhost) != 0;
        a.fixed = (flags & AtomFlagFixed) != 0;
        a.automaticH = (flags & AtomFlagAutomaticH) != 0;
        if (flags & AtomFlagName)
            s >> a.name;
        if (flags & AtomFlagStereo)
            s >> a.stereo;
        if (flags & AtomFlagCharge) {
            qint32 c = 0;
            s >> c;
            a.charge = c;
        }
        if (flags & AtomFlagRadical) {
            qint32 rad = 0;
            s >> rad;
            a.radical = rad;
        }
        if (flags & AtomFlagIsotope) {
            qint32 iso = 0;
            s >> iso;
            a.isotope = iso;
        }
        if (flags & AtomFlagMass)
            s >> a.mass;
        QByteArray extId;
        s >> extId;
        if (s.status() != QDataStream::Ok)
            fail(tr("結果の転送形式が不正です。"));
        ids.append(d.addAtom(std::move(a), QString::fromUtf8(extId)));
    }
    const int bondCount = readCount(s, maxAtoms * 16);
    for (int i = 0; i < bondCount; ++i) {
        quint32 ia = 0, ib = 0;
        quint8 kind = 0, source = 0, hasStereo = 0;
        s >> ia >> ib >> kind >> source >> hasStereo;
        QString stereo;
        if (hasStereo)
            s >> stereo;
        if (s.status() != QDataStream::Ok || ia >= quint32(atomCount) || ib >= quint32(atomCount) ||
            ia == ib || kind > quint8(BondKind::Dative) || source > quint8(BondSource::Perceived))
            fail(tr("結果の転送形式が不正です。"));
        d.setBond(ids[ia], ids[ib], BondKind(kind), BondSource(source));
        if (hasStereo)
            d.setBondStereo(ids[ia], ids[ib], stereo);
    }
    return d;
}

void writeTypedFields(QDataStream &s, const ResultData &r) {
    // 1. finalEnergy
    s << r.finalEnergy.has_value();
    if (r.finalEnergy)
        s << r.finalEnergy->hartree << r.finalEnergy->method << quint8(r.finalEnergy->source);
    // 2. bsse
    s << r.bsse.has_value();
    if (r.bsse) {
        s << r.bsse->error << r.bsse->supermolecular << r.bsse->corrected;
        writeOptDouble(s, r.bsse->nwchemError);
        writeOptDouble(s, r.bsse->interaction);
        writeOptDouble(s, r.bsse->interactionUncorrected);
    }
    // 3. optimization
    writeOptBool(s, r.optimization.converged);
    writeThresholds(s, r.optimization.thresholds);
    // 4. thermochemistry
    s << qint32(r.thermochemistry.size());
    for (const auto &t : r.thermochemistry) {
        s << t.temperature;
        writeOptDouble(s, t.zpeKcal);
        writeOptDouble(s, t.energyKcal);
        writeOptDouble(s, t.enthalpyKcal);
        writeOptDouble(s, t.entropyCal);
        writeOptDouble(s, t.cvCal);
        writeOptDouble(s, t.entropyTranslationalCal);
        writeOptDouble(s, t.entropyRotationalCal);
        writeOptDouble(s, t.entropyVibrationalCal);
        writeOptDouble(s, t.frequencyScale);
        writeOptDouble(s, t.symmetryNumber);
    }
    // 5. solvation
    s << r.solvation.has_value();
    if (r.solvation) {
        writeOptDouble(s, r.solvation->gas);
        writeOptDouble(s, r.solvation->solution);
        writeOptDouble(s, r.solvation->smdDg);
        writeOptDouble(s, r.solvation->smdTotal);
    }
    // 6. spinMultiplicity
    writeOptDouble(s, r.spinMultiplicity);
    // 7. scan
    s << qint32(r.scan.size());
    for (const auto &pt : r.scan) {
        s << qint32(pt.point) << qint32(pt.points) << pt.coordinate << pt.value << pt.coordinate2;
        writeOptDouble(s, pt.value2);
        s << pt.energy;
        writeOptInt(s, pt.frame);
    }
    // 8. neb
    s << r.neb.has_value();
    if (r.neb) {
        s << qint32(r.neb->iteration) << qint32(r.neb->points.size());
        for (const auto &pt : r.neb->points) {
            s << qint32(pt.bead) << pt.energy;
            writeOptInt(s, pt.frame);
            writeOptDouble(s, pt.distance);
        }
        s << qint32(r.neb->steps.size());
        for (const auto &st : r.neb->steps)
            s << qint32(st.step) << st.energy << st.midpoint << st.minimum << st.maximum << st.gmax << st.grms
              << st.xrms << st.xmax;
        writeThresholds(s, r.neb->thresholds);
        writeOptBool(s, r.neb->converged);
    }
    // 9. irc
    s << r.irc.has_value();
    if (r.irc) {
        s << qint32(r.irc->points.size());
        for (const auto &pt : r.irc->points)
            s << pt.direction << qint32(pt.point) << pt.energy << pt.s << qint32(pt.frame);
        s << r.irc->directions << r.irc->complete;
        writeOptDouble(s, r.irc->tsEnergy);
        s << qint32(r.irc->tsFrame);
    }
    // 10. bundleName
    s << r.bundleName.has_value();
    if (r.bundleName)
        s << *r.bundleName;
    // 11. nmrDisplay
    s << r.nmrDisplay.has_value();
    if (r.nmrDisplay) {
        s << QJsonDocument(r.nmrDisplay->references).toJson(QJsonDocument::Compact)
          << QJsonDocument(r.nmrDisplay->parameters).toJson(QJsonDocument::Compact)
          << r.nmrDisplay->referenceName << r.nmrDisplay->automaticWidth;
    }
    // 12. dipole
    s << r.dipole.has_value();
    if (r.dipole) {
        writeVec(s, r.dipole->au);
        s << r.dipole->debye;
        writeOptInt(s, r.dipole->frameIndex);
        s << r.dipole->fallbackGeometry.has_value();
        if (r.dipole->fallbackGeometry)
            writeCompactDocument(s, *r.dipole->fallbackGeometry);
        s << r.dipole->origin;
    }
    // 13. polarizability
    s << r.polarizability.has_value();
    if (r.polarizability) {
        s << r.polarizability->isotropic;
        writeOptDouble(s, r.polarizability->anisotropy);
        writeOptDouble(s, r.polarizability->frequency);
        writeTensor(s, r.polarizability->tensor);
        writeOptInt(s, r.polarizability->frameIndex);
        s << r.polarizability->fallbackGeometry.has_value();
        if (r.polarizability->fallbackGeometry)
            writeCompactDocument(s, *r.polarizability->fallbackGeometry);
    }
    // 14. population
    writeDoubleVector(s, r.population.mulliken);
    writeDoubleVector(s, r.population.valency);
    writeDoubleVector(s, r.population.freeElectrons);
    writeDoubleVector(s, r.population.esp);
    writeDoubleVector(s, r.population.resp);
    s << r.population.hasBondIndices << qint32(r.population.bondIndices.size());
    for (const auto &b : r.population.bondIndices)
        s << qint32(b.a) << qint32(b.b) << b.value;
    s << r.population.bondIndicesOmitted;
    // 15. shielding
    s << qint32(r.shielding.size());
    for (const auto &sh : r.shielding) {
        s << qint32(sh.atom) << sh.element << sh.isotropic;
        writeOptDouble(s, sh.anisotropy);
    }
    // 16. spinspin
    s << qint32(r.spinspin.size());
    for (const auto &sp : r.spinspin)
        s << qint32(sp.a) << qint32(sp.b) << sp.isotopeA << sp.isotopeB << sp.hz;
    // 17. epr
    s << r.epr.gshiftPpt.has_value();
    if (r.epr.gshiftPpt)
        writeTensor(s, *r.epr.gshiftPpt);
    s << qint32(r.epr.hyperfine.size());
    for (const auto &h : r.epr.hyperfine) {
        s << qint32(h.atom) << h.element;
        writeTensor(s, h.tensorMhz);
    }
    // 18. tddft
    s << r.tddft.has_value();
    if (r.tddft)
        s << qint32(r.tddft->alphaElectrons) << qint32(r.tddft->betaElectrons);
    // 19. ecd
    s << qint32(r.ecd.size());
    for (const auto &e : r.ecd)
        s << qint32(e.root) << e.spin << e.ev << e.strength << e.unit << e.gauge << qint32(e.excitation);
    // 20. ord
    s << qint32(r.ord.size());
    for (const auto &o : r.ord) {
        s << o.frequencyAu << o.wavelengthNm << o.isotropic;
        writeTensor(s, o.tensor);
        s << o.unit << o.gauge;
    }
    // 21. raman & ramanWavelengthNm
    s << qint32(r.raman.size());
    for (const auto &rm : r.raman) {
        s << qint32(rm.ramanIndex) << rm.frequency << rm.activity;
        writeOptInt(s, rm.mode);
    }
    writeOptDouble(s, r.ramanWavelengthNm);
}

void readTypedFields(QDataStream &s, ResultData &r) {
    bool present = false;
    // 1. finalEnergy
    s >> present;
    if (present) {
        ResultFinalEnergy fe;
        quint8 source = 0;
        s >> fe.hartree >> fe.method >> source;
        if (source > quint8(ResultEnergySource::BsseCorrected))
            fail(tr("結果の転送形式が不正です。"));
        fe.source = ResultEnergySource(source);
        r.finalEnergy = std::move(fe);
    }
    // 2. bsse
    s >> present;
    if (present) {
        ResultBsse b;
        s >> b.error >> b.supermolecular >> b.corrected;
        b.nwchemError = readOptDouble(s);
        b.interaction = readOptDouble(s);
        b.interactionUncorrected = readOptDouble(s);
        r.bsse = b;
    }
    // 3. optimization
    r.optimization.converged = readOptBool(s);
    r.optimization.thresholds = readThresholds(s);
    // 4. thermochemistry
    for (int n = readCount(s, 100); n--;) {
        ResultThermochemistry t;
        s >> t.temperature;
        t.zpeKcal = readOptDouble(s);
        t.energyKcal = readOptDouble(s);
        t.enthalpyKcal = readOptDouble(s);
        t.entropyCal = readOptDouble(s);
        t.cvCal = readOptDouble(s);
        t.entropyTranslationalCal = readOptDouble(s);
        t.entropyRotationalCal = readOptDouble(s);
        t.entropyVibrationalCal = readOptDouble(s);
        t.frequencyScale = readOptDouble(s);
        t.symmetryNumber = readOptDouble(s);
        r.thermochemistry.append(t);
    }
    // 5. solvation
    s >> present;
    if (present) {
        ResultSolvation solv;
        solv.gas = readOptDouble(s);
        solv.solution = readOptDouble(s);
        solv.smdDg = readOptDouble(s);
        solv.smdTotal = readOptDouble(s);
        r.solvation = solv;
    }
    // 6. spinMultiplicity
    r.spinMultiplicity = readOptDouble(s);
    // 7. scan
    for (int n = readCount(s, 2000); n--;) {
        ResultScanPoint pt;
        qint32 p = 0, total = 0;
        s >> p >> total >> pt.coordinate >> pt.value >> pt.coordinate2;
        pt.point = p;
        pt.points = total;
        pt.value2 = readOptDouble(s);
        s >> pt.energy;
        pt.frame = readOptInt(s);
        r.scan.append(std::move(pt));
    }
    // 8. neb
    s >> present;
    if (present) {
        ResultNeb neb;
        qint32 iter = 0;
        s >> iter;
        neb.iteration = iter;
        for (int n = readCount(s, 2000); n--;) {
            ResultNebPoint pt;
            qint32 bead = 0;
            s >> bead >> pt.energy;
            pt.bead = bead;
            pt.frame = readOptInt(s);
            pt.distance = readOptDouble(s);
            neb.points.append(pt);
        }
        for (int n = readCount(s, 20000); n--;) {
            ResultNebStep st;
            qint32 step = 0;
            s >> step >> st.energy >> st.midpoint >> st.minimum >> st.maximum >> st.gmax >> st.grms >>
                st.xrms >> st.xmax;
            st.step = step;
            neb.steps.append(st);
        }
        neb.thresholds = readThresholds(s);
        neb.converged = readOptBool(s);
        r.neb = std::move(neb);
    }
    // 9. irc
    s >> present;
    if (present) {
        ResultIrc irc;
        for (int n = readCount(s, 10000); n--;) {
            ResultIrcPoint pt;
            qint32 num = 0, frame = -1;
            s >> pt.direction >> num >> pt.energy >> pt.s >> frame;
            pt.point = num;
            pt.frame = frame;
            irc.points.append(std::move(pt));
        }
        qint32 tsFrame = -1;
        s >> irc.directions >> irc.complete;
        irc.tsEnergy = readOptDouble(s);
        s >> tsFrame;
        irc.tsFrame = tsFrame;
        r.irc = std::move(irc);
    }
    // 10. bundleName
    s >> present;
    if (present) {
        QString name;
        s >> name;
        r.bundleName = std::move(name);
    }
    // 11. nmrDisplay
    s >> present;
    if (present) {
        QByteArray refs, params;
        NmrDisplay nd;
        s >> refs >> params >> nd.referenceName >> nd.automaticWidth;
        nd.references = QJsonDocument::fromJson(refs).object();
        nd.parameters = QJsonDocument::fromJson(params).object();
        r.nmrDisplay = std::move(nd);
    }
    // 12. dipole
    s >> present;
    if (present) {
        ResultDipole dip;
        dip.au = readVec(s);
        s >> dip.debye;
        dip.frameIndex = readOptInt(s);
        bool hasFallback = false;
        s >> hasFallback;
        if (hasFallback)
            dip.fallbackGeometry = readCompactDocument(s);
        s >> dip.origin;
        r.dipole = std::move(dip);
    }
    // 13. polarizability
    s >> present;
    if (present) {
        ResultPolarizability pol;
        s >> pol.isotropic;
        pol.anisotropy = readOptDouble(s);
        pol.frequency = readOptDouble(s);
        pol.tensor = readTensor(s);
        pol.frameIndex = readOptInt(s);
        bool hasFallback = false;
        s >> hasFallback;
        if (hasFallback)
            pol.fallbackGeometry = readCompactDocument(s);
        r.polarizability = std::move(pol);
    }
    // 14. population
    r.population.mulliken = readDoubleVector(s, maxAtoms);
    r.population.valency = readDoubleVector(s, maxAtoms);
    r.population.freeElectrons = readDoubleVector(s, maxAtoms);
    r.population.esp = readDoubleVector(s, maxAtoms);
    r.population.resp = readDoubleVector(s, maxAtoms);
    s >> r.population.hasBondIndices;
    for (int n = readCount(s, maxBondIndices); n--;) {
        qint32 a = 0, b = 0;
        double value = 0;
        s >> a >> b >> value;
        r.population.bondIndices.append(ResultBondIndex{a, b, value});
    }
    s >> r.population.bondIndicesOmitted;
    // 15. shielding
    for (int n = readCount(s, maxAtoms); n--;) {
        ResultShielding sh;
        qint32 atom = 0;
        s >> atom >> sh.element >> sh.isotropic;
        sh.atom = atom;
        sh.anisotropy = readOptDouble(s);
        r.shielding.append(std::move(sh));
    }
    // 16. spinspin
    for (int n = readCount(s, 20000); n--;) {
        ResultSpinSpin sp;
        qint32 a = 0, b = 0;
        s >> a >> b >> sp.isotopeA >> sp.isotopeB >> sp.hz;
        sp.a = a;
        sp.b = b;
        r.spinspin.append(std::move(sp));
    }
    // 17. epr
    s >> present;
    if (present)
        r.epr.gshiftPpt = readTensor(s);
    for (int n = readCount(s, 4096); n--;) {
        ResultEprHyperfine h;
        qint32 atom = 0;
        s >> atom >> h.element;
        h.atom = atom;
        h.tensorMhz = readTensor(s);
        r.epr.hyperfine.append(std::move(h));
    }
    // 18. tddft
    s >> present;
    if (present) {
        qint32 alpha = 0, beta = 0;
        s >> alpha >> beta;
        r.tddft = ResultTddftInfo{alpha, beta};
    }
    // 19. ecd
    for (int n = readCount(s, 2000); n--;) {
        ResultEcd e;
        qint32 root = 0, exc = -1;
        s >> root >> e.spin >> e.ev >> e.strength >> e.unit >> e.gauge >> exc;
        e.root = root;
        e.excitation = exc;
        r.ecd.append(std::move(e));
    }
    // 20. ord
    for (int n = readCount(s, 2000); n--;) {
        ResultOrd o;
        s >> o.frequencyAu >> o.wavelengthNm >> o.isotropic;
        o.tensor = readTensor(s);
        s >> o.unit >> o.gauge;
        r.ord.append(std::move(o));
    }
    // 21. raman & ramanWavelengthNm
    for (int n = readCount(s, 4096); n--;) {
        ResultRaman rm;
        qint32 idx = 0;
        s >> idx >> rm.frequency >> rm.activity;
        rm.ramanIndex = idx;
        rm.mode = readOptInt(s);
        r.raman.append(rm);
    }
    r.ramanWavelengthNm = readOptDouble(s);
}
} // namespace

QByteArray resultBytes(const ResultData &r) {
    QByteArray bytes;
    QDataStream s(&bytes, QIODevice::WriteOnly);
    s.setVersion(QDataStream::Qt_6_4);
    s << QString("MolFormaResult9") << r.source << r.format << r.status << r.log << r.warnings
      << qint32(r.outcome);
    s << r.orbitalBasis << qint32(r.selectedOrbital) << qint32(r.orbitalFrame) << qint32(r.orbitalDivisions)
      << r.orbitalError << r.orbitalNormalization << r.normalizationRequest;
    s << qint32(r.frames.size());
    for (const auto &f : r.frames) {
        writeCompactDocument(s, f.molecule);
        s << f.label << f.bondsInferred;
    }
    s << qint32(r.energies.size());
    for (const auto &e : r.energies)
        s << e.method << e.hartree << qint32(e.line);
    s << qint32(r.orbitals.size());
    for (const auto &o : r.orbitals)
        s << o.symmetry << o.spin << o.energy << o.occupation << qint32(o.number);
    writeCompactDocument(s, r.vibrationGeometry);
    s << qint32(r.modes.size());
    for (const auto &m : r.modes) {
        s << m.frequency << m.intensity << qint32(m.displacement.size());
        for (const auto &v : m.displacement)
            writeVec(s, v);
    }
    s << qint32(r.surface.size());
    for (const auto &t : r.surface) {
        writeVec(s, t.a);
        writeVec(s, t.b);
        writeVec(s, t.c);
        s << t.positive;
        for (const auto &normal : {t.na, t.nb, t.nc})
            s << float(normal.x()) << float(normal.y()) << float(normal.z());
    }
    s << r.datasets << qint32(r.dataset) << r.isovalue << r.minimum << r.maximum;
    for (int n : r.grid)
        s << qint32(n);
    s << qint32(r.excitations.size());
    for (const auto &x : r.excitations) {
        s << qint32(x.root) << x.spin << x.symmetry << x.ev << x.oscillator << x.s2
          << qint32(x.contributions.size());
        for (const auto &c : x.contributions)
            s << qint32(c.from) << qint32(c.to) << c.spin << c.coefficient << c.deexcitation;
    }
    s << qint32(r.steps.size());
    for (const auto &t : r.steps)
        s << qint32(t.step) << t.energy << t.deltaE << t.gmax << t.grms << t.xrms << t.xmax << t.seconds;
    writeTypedFields(s, r);
    writeVec(s, r.gridOrigin);
    for (int i = 0; i < 9; ++i)
        s << r.gridAxes.data()[i];
    s << qint32(r.values.size());
    if (!r.values.isEmpty()) {
        const int rawBytes = int(r.values.size() * qsizetype(sizeof(double)));
        if (s.writeRawData(reinterpret_cast<const char *>(r.values.constData()), rawBytes) != rawBytes)
            fail(tr("結果の転送データを保存できません。"));
    }
    if (s.status() != QDataStream::Ok)
        fail(tr("結果の転送データを保存できません。"));
    return bytes;
}

ResultData resultFromBytes(const QByteArray &bytes) {
    QDataStream s(bytes);
    s.setVersion(QDataStream::Qt_6_4);
    QString magic;
    s >> magic;
    if (magic != "MolFormaResult9")
        fail(tr("結果の転送形式が不正です。"));
    ResultData r;
    s >> r.source >> r.format >> r.status >> r.log >> r.warnings;
    qint32 outcome = 0;
    s >> outcome;
    if (outcome < int(ResultOutcome::NotApplicable) || outcome > int(ResultOutcome::Error))
        fail(tr("結果の転送形式が不正です。"));
    r.outcome = ResultOutcome(outcome);
    qint32 orbital = -1, orbitalFrame = -1, divisions = 40;
    s >> r.orbitalBasis >> orbital >> orbitalFrame >> divisions >> r.orbitalError >> r.orbitalNormalization >>
        r.normalizationRequest;
    r.selectedOrbital = orbital;
    r.orbitalFrame = orbitalFrame;
    r.orbitalDivisions = divisions;
    const int frameCount = readCount(s, maxFrames);
    r.frames.reserve(frameCount);
    for (int n = frameCount; n--;) {
        ResultFrame f;
        f.molecule = readCompactDocument(s);
        s >> f.label >> f.bondsInferred;
        r.frames << std::move(f);
    }
    const int energyCount = readCount(s, 20000);
    r.energies.reserve(energyCount);
    for (int n = energyCount; n--;) {
        ResultEnergy e;
        qint32 line = 0;
        s >> e.method >> e.hartree >> line;
        e.line = line;
        r.energies << std::move(e);
    }
    const int orbitalCount = readCount(s, 20000);
    r.orbitals.reserve(orbitalCount);
    for (int n = orbitalCount; n--;) {
        ResultOrbital o;
        qint32 number = 0;
        s >> o.symmetry >> o.spin >> o.energy >> o.occupation >> number;
        o.number = number;
        r.orbitals << std::move(o);
    }
    r.vibrationGeometry = readCompactDocument(s);
    const int modeCount = readCount(s, 6000);
    r.modes.reserve(modeCount);
    for (int n = modeCount; n--;) {
        ResultMode m;
        s >> m.frequency >> m.intensity;
        const int dispCount = readCount(s, maxAtoms);
        m.displacement.reserve(dispCount);
        for (int k = dispCount; k--;)
            m.displacement << readVec(s);
        r.modes << std::move(m);
    }
    const int triCount = readCount(s, maxTriangles);
    r.surface.reserve(triCount);
    for (int n = triCount; n--;) {
        SurfaceTriangle t;
        t.a = readVec(s);
        t.b = readVec(s);
        t.c = readVec(s);
        s >> t.positive;
        for (auto *normal : {&t.na, &t.nb, &t.nc}) {
            float x = 0, y = 0, z = 0;
            s >> x >> y >> z;
            *normal = Vec(x, y, z);
            if (!normal->allFinite())
                normal->setZero();
        }
        r.surface << t;
    }
    qint32 dataset = 0;
    s >> r.datasets >> dataset >> r.isovalue >> r.minimum >> r.maximum;
    r.dataset = dataset;
    for (int &n : r.grid) {
        qint32 value = 0;
        s >> value;
        n = value;
    }
    const int excCount = readCount(s, 2000);
    r.excitations.reserve(excCount);
    for (int n = excCount; n--;) {
        ResultExcitation x;
        qint32 root = 0;
        s >> root >> x.spin >> x.symmetry >> x.ev >> x.oscillator >> x.s2;
        x.root = root;
        const int contribCount = readCount(s, ResultExcitation::maxContributions);
        x.contributions.reserve(contribCount);
        for (int k = contribCount; k--;) {
            ResultContribution c;
            qint32 from = 0, to = 0;
            s >> from >> to >> c.spin >> c.coefficient >> c.deexcitation;
            c.from = from;
            c.to = to;
            x.contributions << std::move(c);
        }
        r.excitations << std::move(x);
    }
    const int stepCount = readCount(s, 20000);
    r.steps.reserve(stepCount);
    for (int n = stepCount; n--;) {
        ResultStep t;
        qint32 step = 0;
        s >> step >> t.energy >> t.deltaE >> t.gmax >> t.grms >> t.xrms >> t.xmax >> t.seconds;
        t.step = step;
        r.steps << t;
    }
    readTypedFields(s, r);
    r.gridOrigin = readVec(s);
    for (int i = 0; i < 9; ++i)
        s >> r.gridAxes.data()[i];
    const int valueCount = readCount(s, maxPoints);
    if (valueCount > 0) {
        r.values.resize(valueCount);
        const int rawBytes = int(qsizetype(valueCount) * qsizetype(sizeof(double)));
        if (s.readRawData(reinterpret_cast<char *>(r.values.data()), rawBytes) != rawBytes)
            fail(tr("結果の転送データが不完全です。"));
        for (double value : std::as_const(r.values))
            if (!std::isfinite(value))
                fail(tr("結果ファイルの数値が不正です: %1").arg(value));
    }
    if (s.status() != QDataStream::Ok || !s.atEnd())
        fail(tr("結果の転送データが不完全です。"));
    return r;
}
} // namespace result_detail

using namespace result_detail;
void saveResultData(const QString &path, const ResultData &r) {
    writeFile(path, resultBytes(r));
}
ResultData loadResultData(const QString &path) {
    return resultFromBytes(boundedRead(path));
}

} // namespace mf
