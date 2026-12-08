// SPDX-License-Identifier: GPL-2.0-or-later
#include "nwchem/nwchem_deck.h"
#include "foundation/i18n.h"
#include "nwchem/nwchem_advanced.h"
#include "nwchem/nwchem_catalog.h"
#include "nwchem/nwchem_geometry.h"
#include "nwchem/nwchem_output.h"
#include "nwchem/nwchem_paths.h"
#include <QLocale>
#include <algorithm>

namespace mf {
using namespace nwchem_detail;

ResolvedCalculation::ResolvedCalculation(const ResolvedCalculation &other)
    : realAtoms(other.realAtoms), fixedAtoms(other.fixedAtoms), ghostAtoms(other.ghostAtoms),
      movableAtoms(other.movableAtoms), electrons(other.electrons), alphaElectrons(other.alphaElectrons),
      betaElectrons(other.betaElectrons), ecpElectrons(other.ecpElectrons),
      frozenOrbitals(other.frozenOrbitals), closedShell(other.closedShell), openShell(other.openShell),
      numericalFrequencies(other.numericalFrequencies), nonRelativisticBasis(other.nonRelativisticBasis),
      reference(other.reference), referenceKey(other.referenceKey), basisFunctions(other.basisFunctions),
      effectiveTheory(other.effectiveTheory), elements(other.elements), realElements(other.realElements),
      ghostElements(other.ghostElements), ecpElements(other.ecpElements),
      unsupportedBasis(other.unsupportedBasis), unfittedElements(other.unfittedElements),
      ecpLibraries(other.ecpLibraries), bsseMonomers(other.bsseMonomers), followupDoc(other.followupDoc),
      followup(other.followup ? std::make_unique<ResolvedCalculation>(*other.followup) : nullptr),
      signature(other.signature) {}

ResolvedCalculation &ResolvedCalculation::operator=(const ResolvedCalculation &other) {
    if (this == &other)
        return *this;
    ResolvedCalculation copy(other);
    *this = std::move(copy);
    return *this;
}

namespace {
QString shortest(double n) {
    return QString::number(n, 'g', QLocale::FloatingPointShortest);
}

QStringList sorted(const QSet<QString> &set) {
    auto list = set.values();
    std::sort(list.begin(), list.end());
    return list;
}

QVector<DeckLine> plainLines(const QString &text, const QStringList &keys = {}, bool advanced = false,
                             bool extra = false) {
    QVector<DeckLine> out;
    if (text.isEmpty())
        return out;
    auto trimmed = text;
    if (trimmed.endsWith('\n'))
        trimmed.chop(1);
    for (const auto &line : trimmed.split('\n'))
        out << DeckLine{line, advanced, extra, keys};
    return out;
}

void appendGeometryBlocks(NwchemDeck &deck, const Document &d, CoordinateUnit unit,
                          const NwchemGeometryOptions &options, bool cartesianOverride,
                          const QString &setting = {}) {
    const auto part = nwchemGeometryFragment(d, unit, options);
    const auto split = part.geometry.indexOf('\n');
    DeckBlock geom;
    geom.keyword = "geometry";
    geom.title = tr("geometry（%n 原子）", nullptr, d.atomCount());
    geom.setting = setting;
    geom.group = "driver";
    geom.targets = {SettingTarget::Molecule};
    geom.lines << DeckLine{part.geometry.left(split), cartesianOverride, false, {"driver_cartesian"}};
    if (split >= 0 && split + 1 < part.geometry.size())
        geom.lines << plainLines(part.geometry.mid(split + 1));
    deck.items << std::move(geom);

    if (!part.constraints.isEmpty()) {
        DeckBlock cons;
        cons.keyword = "constraints";
        cons.targets = {SettingTarget::Molecule};
        cons.leadingBlank = part.constraints.startsWith('\n');
        auto body = part.constraints;
        while (body.startsWith('\n'))
            body.remove(0, 1);
        cons.lines = plainLines(body);
        deck.items << std::move(cons);
    }
}

void appendBasisBlocks(NwchemDeck &deck, const NwchemConfig &cfg, const ResolvedCalculation &resolved,
                       bool allGhosts, const QString &basisSetting = "basis") {
    const auto &s = cfg.raw;
    const auto calc = cfg.calculation();
    const auto &basis = cfg.basis;
    const bool spherical = resolved.basisFunctions == BasisFunctionKind::Spherical;
    const auto p = pasted(s);
    QSet<QString> real = resolved.realElements, ghosts = resolved.ghostElements;
    if (allGhosts)
        ghosts.unite(real);
    const QString type = spherical ? QString(" spherical") : QString(" cartesian");

    const bool perElement = std::any_of(real.begin(), real.end(), [&](const auto &symbol) {
        return elementBasis(s, symbol) != basis || p.basis.lines.contains(symbol);
    });

    const auto appendPasted = [&](QVector<DeckLine> &lines, const QString &symbol, const QString &tag) {
        for (const auto &line : p.basis.lines[symbol])
            lines << DeckLine{line.startsWith("  " + symbol + ' ') ? "  " + tag + line.mid(2 + symbol.size())
                                                                   : line};
    };

    DeckBlock basisBlock;
    basisBlock.keyword = "basis";
    basisBlock.setting = p.basis.lines.isEmpty() ? basisSetting : QString("basis_custom");
    basisBlock.title = perElement ? QString() : "basis \"" + basis + '"';
    basisBlock.leadingBlank = true;
    basisBlock.lines << DeckLine{"basis" + type};
    if (perElement) {
        for (const auto &symbol : sorted(real)) {
            if (p.basis.lines.contains(symbol))
                appendPasted(basisBlock.lines, symbol, symbol);
            else
                basisBlock.lines << DeckLine{
                    QString("  %1 library \"%2\"").arg(symbol, elementBasis(s, symbol))};
        }
    } else {
        basisBlock.lines << DeckLine{"  * library \"" + basis + "\""};
    }
    for (const auto &symbol : sorted(ghosts)) {
        if (p.basis.lines.contains(symbol))
            appendPasted(basisBlock.lines, symbol, "bq" + symbol);
        else
            basisBlock.lines << DeckLine{
                QString("  bq%1 library %1 \"%2\"").arg(symbol, elementBasis(s, symbol))};
    }
    basisBlock.lines << DeckLine{"end"};
    deck.items << std::move(basisBlock);

    if (calc.dft() && cfg.riJ) {
        DeckBlock cd;
        cd.keyword = "basis";
        cd.setting = "ri_j";
        cd.leadingBlank = true;
        cd.lines << DeckLine{"basis \"cd basis\"" + type}
                 << DeckLine{"  * library \"weigend coulomb fitting\""};
        for (const auto &symbol : sorted(ghosts))
            cd.lines << DeckLine{QString("  bq%1 library %1 \"weigend coulomb fitting\"").arg(symbol)};
        cd.lines << DeckLine{"end"};
        deck.items << std::move(cd);
    }

    if (!resolved.ecpElements.isEmpty()) {
        DeckBlock ecpBlock;
        ecpBlock.keyword = "ecp";
        ecpBlock.setting = p.ecp.lines.isEmpty() ? basisSetting : QString("ecp_custom");
        ecpBlock.leadingBlank = true;
        ecpBlock.lines << DeckLine{"ecp"};
        for (const auto &symbol : sorted(resolved.ecpElements)) {
            if (p.ecp.lines.contains(symbol)) {
                for (const auto &line : p.ecp.lines[symbol])
                    ecpBlock.lines << DeckLine{line};
            } else {
                ecpBlock.lines << DeckLine{
                    QString("  %1 library \"%2\"").arg(symbol, libraryBasis(elementBasis(s, symbol))->ecp)};
            }
        }
        ecpBlock.lines << DeckLine{"end"};
        deck.items << std::move(ecpBlock);
    }
}

void appendMethodBlocks(NwchemDeck &deck, const Document &d, const NwchemConfig &cfg,
                        const ResolvedCalculation &resolved, const QString &methodSetting = "method") {
    const auto &s = cfg.raw;
    const auto &advanced = cfg.advanced.rawOverrides;
    const auto calc = cfg.calculation();
    const bool own = cfg.scfConvergence == "default";
    const QString threshold = nwchemScfThreshold(s);

    if (calc.dft()) {
        const auto *f = functional(cfg.functional);
        DeckBlock dft;
        dft.keyword = "dft";
        dft.setting = methodSetting;
        dft.group = "dft";
        dft.leadingBlank = true;
        dft.lines << DeckLine{"dft"}
                  << DeckLine{"  xc " + (f && QString(f->value) == "custom" ? cfg.xcCustom.simplified()
                                         : f                                ? QString(f->xc)
                                                                            : QString())};
        if (f && *f->extra)
            dft.lines << DeckLine{QString("  ") + f->extra};
        dft.lines << DeckLine{"  mult " + QString::number(d.multiplicity())};
        if (resolved.referenceKey == "uhf")
            dft.lines << DeckLine{"  odft"};
        QString convergence;
        QStringList keys;
        bool overridden = false;
        for (const auto &[key, keyword] :
             {std::pair{"dft_energy", "energy"}, std::pair{"dft_density", "density"},
              std::pair{"dft_gradient", "gradient"}}) {
            if (!own || advanced.contains(key)) {
                convergence += QString(" ") + keyword + ' ' + nwchemAdvancedNumber(d, key, threshold);
                keys << key;
                overridden |= advanced.contains(key);
            }
        }
        dft.lines << DeckLine{"  iterations " + QString::number(cfg.scfMaxiter)};
        if (!convergence.isEmpty())
            dft.lines << DeckLine{"  convergence" + convergence, overridden, false, keys};
        dft.lines << DeckLine{"  grid " + cfg.grid + (cfg.advanced.dft.gridNodisk ? " nodisk" : ""),
                              cfg.advanced.dft.gridNodisk,
                              false,
                              {"dft_grid_nodisk"}};
        dft.lines << nwchemAdvancedDeckLines(d, "dft");
        dft.lines << nwchemAdvancedDeckLines(d, "vectors");
        if (cfg.dispersion != NwchemDispersion::None)
            dft.lines << DeckLine{cfg.dispersion == NwchemDispersion::D3 ? "  disp vdw 3" : "  disp vdw 4"};
        dft.lines << DeckLine{"end"};
        deck.items << std::move(dft);
    } else {
        DeckBlock scf;
        scf.keyword = "scf";
        scf.setting = methodSetting;
        scf.group = "scf";
        scf.leadingBlank = true;
        scf.lines << DeckLine{"scf"} << DeckLine{"  " + resolved.referenceKey}
                  << DeckLine{"  nopen " + QString::number(d.multiplicity() - 1)}
                  << DeckLine{"  maxiter " + QString::number(cfg.scfMaxiter)};
        if (!own || advanced.contains("scf_thresh"))
            scf.lines << DeckLine{"  thresh " + nwchemAdvancedNumber(d, "scf_thresh", threshold),
                                  advanced.contains("scf_thresh"),
                                  false,
                                  {"scf_thresh"}};
        scf.lines << nwchemAdvancedDeckLines(d, "scf");
        scf.lines << nwchemAdvancedDeckLines(d, "vectors");
        scf.lines << DeckLine{"end"};
        deck.items << std::move(scf);

        if (calc.correlated()) {
            DeckBlock corr;
            corr.keyword = calc.method == NwchemMethod::Mp2 ? "mp2" : "ccsd";
            corr.setting = methodSetting;
            corr.group = "correlation";
            corr.leadingBlank = true;
            corr.lines << DeckLine{corr.keyword}
                       << DeckLine{"  freeze " + nwchemAdvancedNumber(d, "corr_freeze",
                                                                      cfg.freezeCore ? "atomic" : "0"),
                                   advanced.contains("corr_freeze"),
                                   false,
                                   {"corr_freeze"}};
            if (calc.method != NwchemMethod::Mp2) {
                corr.lines << DeckLine{"  maxiter " + QString::number(cfg.ccMaxiter)};
                corr.lines << DeckLine{"  thresh " + nwchemAdvancedNumber(d, "cc_thresh", "1e-7"),
                                       advanced.contains("cc_thresh"),
                                       false,
                                       {"cc_thresh"}};
            }
            corr.lines << nwchemAdvancedDeckLines(d, "correlation");
            corr.lines << DeckLine{"end"};
            deck.items << std::move(corr);
        }
    }
}

void appendFragmentGuess(NwchemDeck &deck, const Document &d, const NwchemConfig &cfg,
                         const ResolvedCalculation &resolved, bool planOnly) {
    const auto fragments = nwchemFragments(d);
    if (fragments.isEmpty())
        return;
    const bool dft = cfg.calculation().dft();
    const QString fragTheory = dft ? QString("dft") : QString("scf");
    const auto makeFragBlock = [&](int multiplicity, const QString &vectors) {
        DeckBlock b;
        b.keyword = fragTheory;
        b.setting = "fragment_guess";
        if (dft) {
            b.lines << DeckLine{"dft"} << DeckLine{"  mult " + QString::number(multiplicity)};
            if (resolved.referenceKey == "uhf")
                b.lines << DeckLine{"  odft"};
            b.lines << DeckLine{"  vectors " + vectors} << DeckLine{"end"};
        } else {
            b.lines << DeckLine{"scf"} << DeckLine{"  " + resolved.referenceKey}
                    << DeckLine{"  nopen " + QString::number(multiplicity - 1)}
                    << DeckLine{"  vectors " + vectors} << DeckLine{"end"};
        }
        return b;
    };

    QStringList files;
    if (!planOnly) {
        deck.items << DeckLine{""} << DeckLine{"# Initial orbitals from the fragments"};
    }
    for (int k = 0; k < fragments.size(); ++k) {
        const auto file = QString("%1_frag%2.movecs").arg(cfg.start).arg(k + 1);
        files << file;
        if (!planOnly) {
            DeckBlock setBlock;
            setBlock.keyword = "set";
            setBlock.setting = "fragment_guess";
            setBlock.leadingBlank = (k > 0);
            setBlock.lines << DeckLine{QString("set geometry frag%1").arg(k + 1)}
                           << DeckLine{QString("charge %1").arg(fragments[k].charge)};
            deck.items << std::move(setBlock);
            deck.items << makeFragBlock(fragments[k].multiplicity, "input atomic output " + file);
        }
        deck.items << DeckTask{.phase = NwchemTaskPhase::Fragments,
                               .command = QString("task %1 energy").arg(fragTheory),
                               .setting = "fragment_guess"};
    }
    if (!planOnly) {
        const auto output = cfg.advanced.files.vectorsOutput.value_or(QString());
        DeckBlock resetBlock;
        resetBlock.keyword = "set";
        resetBlock.setting = "fragment_guess";
        resetBlock.leadingBlank = true;
        resetBlock.lines << DeckLine{"set geometry geometry"}
                         << DeckLine{"charge " + QString::number(d.charge())};
        deck.items << std::move(resetBlock);
        deck.items << makeFragBlock(d.multiplicity(),
                                    "input fragment " + files.join(' ') +
                                        (output.isEmpty() ? QString() : " output \"" + output + '"'));
    }
}
} // namespace

ResolvedCalculation resolveCalculation(const Document &d, const NwchemConfig &cfg) {
    ResolvedCalculation res;
    const auto &s = cfg.raw;
    const auto calc = cfg.calculation();
    const auto paste = pasted(s);
    const auto &basis = cfg.basis;
    const int mult = d.multiplicity();
    const int charge = d.charge();

    for (const auto &a : d.atoms()) {
        res.elements.insert(a.element);
        int z = 0;
        try {
            z = element(a.element).number;
        } catch (const std::exception &) {
            continue;
        }
        const auto own = elementBasis(s, a.element);
        const bool ownPasted = paste.basis.lines.contains(a.element);
        if (!ownPasted && !basisCovers(own, z))
            res.unsupportedBasis.insert(own == basis ? a.element : tr("%1（%2）").arg(a.element, own));
        if (!fittingCovers(z))
            res.unfittedElements.insert(a.element);
        if (const auto *b = libraryBasis(own); !ownPasted && b && !b->relativistic && z > 36)
            res.nonRelativisticBasis = true;
        if (a.fixed)
            ++res.fixedAtoms;
        if (a.ghost) {
            ++res.ghostAtoms;
            res.ghostElements.insert(a.element);
        } else {
            ++res.realAtoms;
            res.realElements.insert(a.element);
            if (!a.fixed)
                ++res.movableAtoms;
            const int core = coreElectrons(s, paste, a.element, z);
            if (core) {
                res.ecpElements.insert(a.element);
                res.ecpLibraries.insert(paste.ecp.cores.contains(a.element)
                                            ? tr("貼り付けたECP")
                                            : QString(libraryBasis(own)->ecp));
            }
            res.ecpElectrons += core;
            res.electrons += z - core;
            if (!core && calc.correlated() && cfg.freezeCore)
                res.frozenOrbitals += atomicCoreOrbitals(z);
        }
    }

    res.electrons -= charge;
    if (calc.correlated() && cfg.advanced.rawOverrides.contains("corr_freeze"))
        res.frozenOrbitals = cfg.advanced.rawOverrides["corr_freeze"].toInt();
    if (res.electrons >= 1 && mult <= res.electrons + 1 && (res.electrons - mult + 1) % 2 == 0) {
        res.alphaElectrons = (res.electrons + mult - 1) / 2;
        res.betaElectrons = (res.electrons - mult + 1) / 2;
    }

    res.referenceKey = s["reference"].toString();
    if (res.referenceKey == "auto")
        res.referenceKey = mult == 1 ? "rhf" : (calc.method == NwchemMethod::Hf ? "rohf" : "uhf");
    res.reference = nwchemReferenceFromKey(res.referenceKey);
    res.closedShell = (res.reference == NwchemReference::Rhf && mult == 1);
    res.openShell = !res.closedShell;

    const bool spherical = cfg.basisFunctions == BasisFunctionKind::Spherical ||
                           (cfg.basisFunctions == BasisFunctionKind::Auto && !cartesianByConvention(basis));
    res.basisFunctions = spherical ? BasisFunctionKind::Spherical : BasisFunctionKind::Cartesian;
    res.effectiveTheory = theoryOf(s["method"].toString());
    res.numericalFrequencies = nwchemNumericalFrequencies(d);
    if (cfg.bsse)
        res.bsseMonomers = bsseMonomers(d);

    if (cfg.followup.enabled) {
        res.followupDoc = followupDocument(d);
        const auto &followCfg = nwchemConfig(*res.followupDoc);
        res.followup = std::make_unique<ResolvedCalculation>(resolveCalculation(*res.followupDoc, followCfg));
    }
    res.signature = calculationSignature(d);
    return res;
}

NwchemDeck buildNwchemDeck(const Document &d, const NwchemConfig &cfg, const ResolvedCalculation &resolved,
                           bool planOnly) {
    NwchemDeck deck;
    const auto &s = cfg.raw;
    const auto &advanced = cfg.advanced.rawOverrides;
    const auto calc = cfg.calculation();
    const auto &theory = resolved.effectiveTheory;
    const auto &restart = cfg.restart;
    const auto unit = cfg.geometryUnits;
    const double scale = coordinateScale(unit);
    const bool scan = calc.task == NwchemTask::Scan;
    const bool relaxedScan = scan && cfg.scan.relaxed;

    if (!planOnly) {
        deck.items << DeckLine{"# Generated by MolForma for NWChem"};
        if (restart.active())
            deck.items << DeckBlock{
                .keyword = "restart", .setting = "restart", .lines = {DeckLine{"restart " + cfg.start}}};
        else
            deck.items << DeckBlock{
                .keyword = "start", .setting = "start", .lines = {DeckLine{"start " + cfg.start}}};
        if (!cfg.title.isEmpty())
            deck.items << DeckBlock{
                .keyword = "title", .setting = "title", .lines = {DeckLine{"title \"" + cfg.title + "\""}}};
        deck.items << DeckBlock{.keyword = "memory",
                                .setting = "memory_mb",
                                .targets = {SettingTarget::Execution},
                                .lines = {DeckLine{"memory total " + QString::number(cfg.memoryMb) + " mb"}}};
        for (auto &block : nwchemAdvancedFileBlocks(d))
            deck.items << std::move(block);
        deck.items << DeckBlock{.keyword = "charge",
                                .setting = "charge",
                                .lines = {DeckLine{"charge " + QString::number(d.charge())}}};
        if (!restart.active())
            deck.items << DeckLine{""};

        if (!scan && !restart.active()) {
            Document geometry = d;
            if (calc.optimization())
                for (int i = 0; i < geometry.atomCount(); ++i)
                    if (geometry.atomAt(i).ghost)
                        geometry.updateAtomAt(i, [](Atom &a) { a.fixed = true; });
            NwchemGeometryOptions options;
            if (calc.optimization())
                options.zcoord = constraintLines(d, s, scale);
            options.autoz = nwchemAutoz(d);
            appendGeometryBlocks(deck, geometry, unit, options,
                                 cfg.advanced.driver.cartesian && calc.optimization());
            const auto fragments = nwchemFragments(d);
            for (int k = 0; k < fragments.size(); ++k) {
                Document piece;
                for (int i : fragments[k].atoms) {
                    Atom a = d.atomAt(i);
                    a.fixed = false;
                    piece.addAtom(std::move(a));
                }
                NwchemGeometryOptions fragOpts;
                fragOpts.name = QString("frag%1").arg(k + 1);
                fragOpts.constraints = false;
                appendGeometryBlocks(deck, piece, unit, fragOpts, false, "fragment_guess");
            }
            if (calc.task == NwchemTask::Neb) {
                NwchemGeometryOptions endOpts;
                endOpts.name = "endgeom";
                endOpts.constraints = false;
                appendGeometryBlocks(deck, *nwchemNebEnd(d).document, unit, endOpts, false);
            }
        }

        appendBasisBlocks(deck, cfg, resolved, cfg.bsse);

        if (cfg.includePointCharges && !d.pointCharges().isEmpty()) {
            DeckBlock bq;
            bq.keyword = "bq";
            bq.setting = "include_point_charges";
            bq.targets = {SettingTarget::Molecule, SettingTarget::Calculation};
            bq.leadingBlank = true;
            bq.lines << DeckLine{"bq units angstrom"};
            for (const auto &q : d.pointCharges())
                bq.lines << DeckLine{QString("  %1 %2 %3 %4")
                                         .arg(shortest(q.position.x()), shortest(q.position.y()),
                                              shortest(q.position.z()), shortest(q.charge))};
            bq.lines << DeckLine{"end"};
            deck.items << std::move(bq);
        }

        if (cfg.relativistic != RelativisticMethod::None) {
            DeckBlock rel;
            rel.keyword = "relativistic";
            rel.setting = "relativistic";
            rel.leadingBlank = true;
            rel.lines << DeckLine{"relativistic"}
                      << DeckLine{cfg.relativistic == RelativisticMethod::Zora  ? "  zora on"
                                  : cfg.relativistic == RelativisticMethod::Dkh ? "  douglas-kroll dkh"
                                                                                : "  x2c on"}
                      << DeckLine{"end"};
            deck.items << std::move(rel);
        }

        appendMethodBlocks(deck, d, cfg, resolved);

        if (cfg.solvent != SolventModel::None) {
            DeckBlock cosmo;
            cosmo.keyword = "cosmo";
            cosmo.setting = "solvent";
            cosmo.group = "cosmo";
            cosmo.leadingBlank = true;
            cosmo.lines << DeckLine{"cosmo"};
            if (cfg.solvent == SolventModel::Smd)
                cosmo.lines << DeckLine{"  do_cosmo_smd true"};
            cosmo.lines << DeckLine{cfg.solventName == "dielectric" ? "  dielec " + shortest(cfg.dielectric)
                                                                    : "  solvent " + cfg.solventName};
            cosmo.lines << nwchemAdvancedDeckLines(d, "cosmo");
            cosmo.lines << DeckLine{"end"};
            deck.items << std::move(cosmo);
        }

        if (calc.dft() && cfg.tddft.enabled) {
            DeckBlock tddft;
            tddft.keyword = "tddft";
            tddft.setting = "tddft";
            tddft.group = "visualization";
            tddft.leadingBlank = true;
            tddft.lines << DeckLine{"tddft"} << DeckLine{"  nroots " + QString::number(cfg.tddft.roots)};
            if (resolved.referenceKey == "rhf" && !cfg.tddft.triplets)
                tddft.lines << DeckLine{"  notriplet"};
            if (cfg.tddft.tda)
                tddft.lines << DeckLine{"  cis"};
            if (cfg.tddft.cdspectrum)
                tddft.lines << DeckLine{"  cdspectrum"};
            if (calc.task == NwchemTask::Optimize) {
                const auto root = QString::number(cfg.tddft.root);
                tddft.lines << DeckLine{"  civecs", false, false, {"tddft_root"}}
                            << DeckLine{"  target " + root, false, false, {"tddft_root"}}
                            << DeckLine{"  grad", false, false, {"tddft_root"}}
                            << DeckLine{"    root " + root, false, false, {"tddft_root"}}
                            << DeckLine{"  end", false, false, {"tddft_root"}};
            }
            if (cfg.advanced.visualization.cubeOutput &&
                nwchemCubeExcited(cfg.advanced.visualization.cubeType.value_or(QString()))) {
                tddft.lines << DeckLine{"  civecs", true, false, {"cube_output", "cube_type"}};
                if (nwchemCubeGradient(d)) {
                    const auto root = QString::number(nwchemCubeRoot(d));
                    const QStringList keys{"cube_output", "cube_type", "cube_root"};
                    tddft.lines << DeckLine{"  target " + root, true, false, keys}
                                << DeckLine{"  grad", true, false, keys}
                                << DeckLine{"    root " + root, true, false, keys}
                                << DeckLine{"  end", true, false, keys};
                }
            }
            tddft.lines << DeckLine{"end"};
            deck.items << std::move(tddft);
        }

        if (calc.driver()) {
            DeckBlock drv;
            drv.keyword = "driver";
            drv.setting = "opt_maxiter";
            drv.group = "driver";
            drv.leadingBlank = true;
            drv.lines << DeckLine{"driver"} << DeckLine{"  maxiter " + QString::number(cfg.optMaxiter)}
                      << DeckLine{"  " + cfg.optConvergence};
            if (restart.mode == "hessian") {
                drv.lines << DeckLine{"  clear", false, false, {"restart"}}
                          << DeckLine{"  inhess 2", false, false, {"restart"}};
            }
            drv.lines << nwchemAdvancedDeckLines(d, "driver");
            drv.lines << DeckLine{"end"};
            deck.items << std::move(drv);
        }

        if (calc.frequencies()) {
            const auto freqAdvLines = nwchemAdvancedDeckLines(d, "frequency");
            const bool reuse = restart.mode == "reuse";
            if (!freqAdvLines.isEmpty() || reuse) {
                DeckBlock freq;
                freq.keyword = "freq";
                freq.setting = reuse ? QString("restart") : QString();
                freq.group = "frequency";
                freq.leadingBlank = true;
                if (reuse) {
                    freq.lines << DeckLine{"freq", false, false, {"restart"}}
                               << DeckLine{"  reuse", false, false, {"restart"}};
                    for (int i = 0; i < d.atomCount(); ++i)
                        if (const double mass = nwchemAtomMass(d.atomAt(i)); mass > 0)
                            freq.lines << DeckLine{
                                QString("  mass %1 %2")
                                    .arg(i + 1)
                                    .arg(QString::number(mass, 'g', QLocale::FloatingPointShortest)),
                                false,
                                false,
                                {"restart"}};
                } else {
                    freq.lines << DeckLine{"freq", true, false, {"frequency"}};
                }
                freq.lines << freqAdvLines;
                freq.lines << DeckLine{"end", !reuse, false, {"frequency"}};
                deck.items << std::move(freq);
            }
            if (!reuse && !resolved.numericalFrequencies && advanced.contains("hessian_thresh")) {
                DeckBlock hess;
                hess.keyword = "hessian";
                hess.group = "frequency";
                hess.leadingBlank = true;
                hess.lines << DeckLine{"hessian", true, false, {"hessian_thresh"}}
                           << DeckLine{"  thresh " + nwchemAdvancedNumber(d, "hessian_thresh", "1e-6"),
                                       true,
                                       false,
                                       {"hessian_thresh"}}
                           << DeckLine{"end", true, false, {"hessian_thresh"}};
                deck.items << std::move(hess);
            }
        }

        if (calc.task == NwchemTask::Neb) {
            DeckBlock neb;
            neb.keyword = "neb";
            neb.setting = "neb_beads";
            neb.leadingBlank = true;
            neb.lines << DeckLine{"neb"} << DeckLine{"  nbeads " + QString::number(cfg.neb.beads)}
                      << DeckLine{"  kbeads " + shortest(cfg.neb.spring)}
                      << DeckLine{"  maxiter " + QString::number(cfg.neb.maxiter)}
                      << DeckLine{"  stepsize " + shortest(cfg.neb.stepsize)} << DeckLine{"  print_shift 1"}
                      << DeckLine{"end"};
            deck.items << std::move(neb);
        }

        if (calc.task == NwchemTask::Irc) {
            const auto direction = ircDirectionKey(cfg.irc.direction);
            DeckBlock mepgs;
            mepgs.keyword = "mepgs";
            mepgs.setting = "irc_points";
            mepgs.leadingBlank = true;
            mepgs.lines << DeckLine{"mepgs"} << DeckLine{"  maxmep " + QString::number(cfg.irc.points)}
                        << DeckLine{"  maxiter " + QString::number(cfg.optMaxiter)}
                        << DeckLine{"  stride " + shortest(cfg.irc.stride)};
            if (cfg.irc.direction != IrcDirection::Both && !direction.isEmpty())
                mepgs.lines << DeckLine{"  " + direction};
            mepgs.lines << DeckLine{"end"};
            deck.items << std::move(mepgs);
        }

        if (cfg.bsse) {
            DeckBlock bsseBlock;
            bsseBlock.keyword = "bsse";
            bsseBlock.setting = "bsse";
            bsseBlock.leadingBlank = true;
            bsseBlock.lines << DeckLine{"bsse"};
            const auto &monomers = resolved.bsseMonomers;
            for (int i = 0; i < monomers.size(); ++i) {
                QStringList numbers, lines;
                for (int atom : monomers[i])
                    numbers << QString::number(atom + 1);
                for (int k = 0; k < numbers.size(); k += 16)
                    lines << numbers.mid(k, 16).join(' ');
                const QString monText = QString("  mon m%1 %2").arg(i + 1).arg(lines.join(" \\\n    "));
                for (const auto &line : monText.split('\n'))
                    bsseBlock.lines << DeckLine{line};
                bsseBlock.lines << DeckLine{QString("  charge %1").arg(monomerCharge(d, monomers[i]))}
                                << DeckLine{"  mult 1"};
            }
            bsseBlock.lines << DeckLine{"end"};
            deck.items << std::move(bsseBlock);
        }
    }

    // Phase 1: Before (extra_input)
    if (!cfg.extraInput.trimmed().isEmpty()) {
        deck.items << DeckExtra{.key = "extra_input",
                                .rawText = cfg.extraInput,
                                .phase = NwchemTaskPhase::Before,
                                .parsedTaskCommands = nwchemTaskLines(cfg.extraInput)};
    }

    // Phase 2: Fragments
    if (!restart.active())
        appendFragmentGuess(deck, d, cfg, resolved, planOnly);

    if (!planOnly)
        deck.items << DeckLine{""};

    // Phase 3: Main
    if (scan) {
        const auto &ids = cfg.scan.axis1.atomKeys;
        const auto &second = cfg.scan.axis2.atomKeys;
        const bool plane = cfg.scan.twoDimensional();
        const int points = std::max(0, cfg.scan.axis1.steps);
        const int points2 = plane ? std::max(0, cfg.scan.axis2.steps) : 1;
        const auto named = [&](const Ids &atoms, double value) {
            return QString("%1 = %2").arg(zcoordLine(d, atoms, value, 1, "").section(' ', 0, atoms.size()),
                                          shortest(value));
        };
        for (int step = 0; step < points; ++step) {
            for (int step2 = 0; step2 < points2; ++step2) {
                if (!planOnly) {
                    const int point = step * points2 + step2 + 1;
                    const double value = scanValue(s, step), value2 = scanValue(s, step2, 2);
                    NwchemGeometryOptions options;
                    options.name = QString("scan%1").arg(point);
                    options.constraints = false;
                    if (relaxedScan) {
                        options.zcoord = constraintLines(d, s, scale)
                                         << zcoordLine(d, ids, value, scale, "mfscan");
                        if (plane)
                            options.zcoord << zcoordLine(d, second, value2, scale, "mfscan2");
                    }
                    deck.items << DeckBlock{.keyword = "title",
                                            .setting = "scan_steps",
                                            .lines = {DeckLine{QString("title \"MolForma scan %1/%2 %3\"")
                                                                   .arg(point)
                                                                   .arg(points * points2)
                                                                   .arg(plane ? named(ids, value) + " and " +
                                                                                    named(second, value2)
                                                                              : named(ids, value))}},
                                            .leadingBlank = true};
                    appendGeometryBlocks(deck, scanGeometry(d, s, step, step2), unit, options, false);
                    deck.items << DeckBlock{.keyword = "set",
                                            .setting = "scan_steps",
                                            .lines = {DeckLine{"set geometry " + options.name}}};
                }
                deck.items << DeckTask{.phase = NwchemTaskPhase::Main,
                                       .command = "task " + theory + (relaxedScan ? " optimize" : " energy"),
                                       .setting = "task"};
            }
        }
    } else if (calc.task == NwchemTask::Irc) {
        deck.items << DeckTask{
            .phase = NwchemTaskPhase::Main, .command = "task " + theory + " mepgs", .setting = "task"};
    } else if (calc.task == NwchemTask::Neb) {
        deck.items << DeckTask{
            .phase = NwchemTaskPhase::Main, .command = "task " + theory + " neb", .setting = "task"};
    } else {
        if (calc.optimization()) {
            deck.items << DeckTask{.phase = NwchemTaskPhase::Main,
                                   .command = "task " +
                                              (calc.dft() && cfg.tddft.enabled ? QString("tddft") : theory) +
                                              (calc.saddle() ? " saddle" : " optimize"),
                                   .setting = "task"};
        }
        if (calc.frequencies()) {
            deck.items << DeckTask{
                .phase = NwchemTaskPhase::Main,
                .command = "task " + theory + " frequencies" +
                           (resolved.numericalFrequencies && restart.mode != "reuse" ? " numerical" : ""),
                .isFrequency = true,
                .setting = "task",
                .settingKeys = {"numerical_frequencies"}};
        } else if (calc.dft() && cfg.tddft.enabled && !calc.optimization()) {
            deck.items << DeckTask{.phase = NwchemTaskPhase::Main,
                                   .command =
                                       nwchemCubeGradient(d) ? "task tddft gradient" : "task tddft energy",
                                   .setting = "task"};
        } else if (!calc.optimization()) {
            deck.items << DeckTask{.phase = NwchemTaskPhase::Main,
                                   .command = "task " + theory + ' ' + s["task"].toString(),
                                   .setting = "task"};
        }
    }

    // Phase 4: Followup
    const Document &lastDoc = resolved.followupDoc ? *resolved.followupDoc : d;
    const NwchemConfig &lastCfg = resolved.followupDoc ? nwchemConfig(lastDoc) : cfg;
    const ResolvedCalculation &lastResolved = resolved.followup ? *resolved.followup : resolved;
    const QString &finalTheory = lastResolved.effectiveTheory;

    if (cfg.followup.enabled) {
        if (!planOnly) {
            deck.items << DeckLine{""} << DeckLine{"# Follow-up single point at the optimized structure"};
            deck.items << DeckBlock{
                .keyword = "unset", .setting = "followup", .lines = {DeckLine{"unset scf:*"}}};
            deck.items << DeckBlock{
                .keyword = "unset", .setting = "followup", .lines = {DeckLine{"unset dft:*"}}};
            if (const auto nextCalc = lastCfg.calculation(); nextCalc.correlated()) {
                deck.items << DeckBlock{
                    .keyword = "unset",
                    .setting = "followup",
                    .lines = {DeckLine{nextCalc.method == NwchemMethod::Mp2 ? QString("unset mp2:*")
                                                                            : QString("unset ccsd:*")}}};
            }
            appendBasisBlocks(deck, lastCfg, lastResolved, false, "followup_basis");
            appendMethodBlocks(deck, lastDoc, lastCfg, lastResolved, "followup_method");
            deck.items << DeckLine{""};
        }
        deck.items << DeckTask{.phase = NwchemTaskPhase::Followup,
                               .command = "task " + finalTheory + " energy",
                               .setting = "followup"};
    }

    // Phase 5: Properties (shared property block)
    const bool hasProperties =
        cfg.properties.mulliken || cfg.properties.nmr || cfg.properties.polarizability || cfg.properties.epr;
    if (hasProperties) {
        if (!planOnly) {
            DeckBlock prop;
            prop.keyword = "property";
            prop.setting = "prop_mulliken";
            prop.leadingBlank = true;
            prop.lines << DeckLine{"property"};
            if (cfg.properties.mulliken)
                prop.lines << DeckLine{"  mulliken"};
            if (cfg.properties.nmr)
                prop.lines << DeckLine{"  shielding"};
            if (cfg.properties.epr)
                prop.lines << DeckLine{"  gshift"} << DeckLine{"  hyperfine"};
            if (cfg.properties.polarizability)
                prop.lines << DeckLine{"  aoresponse 1 0.0"};
            prop.lines << DeckLine{"end"};
            deck.items << std::move(prop);
        }
        deck.items << DeckTask{.phase = NwchemTaskPhase::Properties,
                               .command = "task " + finalTheory + " property",
                               .setting = "prop_mulliken"};
    }

    // Phase 6: ESP
    if (cfg.properties.esp) {
        if (!planOnly) {
            deck.items << DeckBlock{.keyword = "esp",
                                    .setting = "prop_esp",
                                    .lines = {DeckLine{"esp"}, DeckLine{"  restrain"}, DeckLine{"end"}},
                                    .leadingBlank = true};
        }
        deck.items << DeckTask{.phase = NwchemTaskPhase::Esp, .command = "task esp", .setting = "prop_esp"};
    }

    // Phase 7: Grids (esp_grid, efield_grid)
    const bool hasGrids = cfg.properties.espGrid || cfg.properties.efieldGrid;
    for (const auto &[enabled, kind] : {std::pair{cfg.properties.espGrid, QString("esp")},
                                        std::pair{cfg.properties.efieldGrid, QString("efield")}}) {
        if (!enabled)
            continue;
        const QString key = "prop_" + kind + "_grid";
        if (!planOnly) {
            deck.items << DeckBlock{.keyword = "unset",
                                    .setting = key,
                                    .lines = {DeckLine{"unset prop:*"}},
                                    .leadingBlank = true};
            deck.items << DeckBlock{
                .keyword = "property",
                .setting = key,
                .lines = {DeckLine{"property"}, DeckLine{"  " + kind},
                          DeckLine{"  grid pad " + shortest(cfg.properties.gridPadding) + " ngrid " +
                                   QString::number(cfg.properties.gridPoints) + " output " + cfg.start + "_" +
                                   kind + "_grid.cube"},
                          DeckLine{"end"}}};
        }
        deck.items << DeckTask{
            .phase = NwchemTaskPhase::Grids, .command = "task " + finalTheory + " property", .setting = key};
    }

    // Phase 8: Output (MOLDEN / CUBE) — single source of truth in nwchem_output.cpp
    nwchemOutputDeck(deck, lastDoc, lastCfg, lastResolved, hasProperties || hasGrids, planOnly);

    // Phase 9: Raman
    if (cfg.properties.raman) {
        if (!planOnly) {
            const double frequency = 45.5633525316 / cfg.properties.ramanWavelengthNm; // hc/Eh in nm.
            deck.items << DeckBlock{.keyword = "unset",
                                    .setting = "prop_raman",
                                    .lines = {DeckLine{"unset prop:*"}},
                                    .leadingBlank = true};
            deck.items << DeckBlock{.keyword = "property",
                                    .setting = "raman_wavelength_nm",
                                    .lines = {DeckLine{"property"},
                                              DeckLine{"  response 1 " + QString::number(frequency, 'g', 14)},
                                              DeckLine{"end"}}};
            deck.items << DeckBlock{.keyword = "raman",
                                    .setting = "prop_raman",
                                    .lines = {DeckLine{"raman"}, DeckLine{"  normal"},
                                              DeckLine{"  lorentzian"}, DeckLine{"end"}}};
        }
        deck.items << DeckTask{
            .phase = NwchemTaskPhase::Raman, .command = "task dft raman", .setting = "prop_raman"};
    }

    // Phase 10: ORD
    if (cfg.properties.ord) {
        const int points = std::max(0, cfg.properties.ordPoints);
        for (int i = 0; i < points; ++i) {
            if (!planOnly) {
                const double wavelength =
                    points > 1 ? cfg.properties.ordStartNm +
                                     (cfg.properties.ordEndNm - cfg.properties.ordStartNm) * i / (points - 1)
                               : cfg.properties.ordStartNm;
                deck.items << DeckBlock{.keyword = "unset",
                                        .setting = "prop_ord",
                                        .lines = {DeckLine{"unset prop:*"}},
                                        .leadingBlank = true};
                deck.items << DeckBlock{
                    .keyword = "property",
                    .setting = "prop_ord",
                    .lines = {
                        DeckLine{"property"},
                        DeckLine{"  response 1 " + QString::number(45.5633525316 / wavelength, 'g', 14)},
                        DeckLine{"  giao"}, DeckLine{"end"}}};
            }
            deck.items << DeckTask{.phase = NwchemTaskPhase::Ord,
                                   .command = "task " + theory + " property",
                                   .setting = "prop_ord"};
        }
    }

    // Phase 11: SpinSpin (last: NWChem computes spin-spin couplings for UKS only; emit unset / dft /
    // property as distinct blocks so every outline block's first line matches its keyword!)
    if (cfg.properties.spinspin) {
        if (!planOnly) {
            deck.items << DeckBlock{.keyword = "unset",
                                    .setting = "prop_spinspin",
                                    .lines = {DeckLine{"unset prop:*"}},
                                    .leadingBlank = true};
            if (lastResolved.referenceKey == "rhf") {
                deck.items << DeckBlock{.keyword = "dft",
                                        .setting = "prop_spinspin",
                                        .lines = {DeckLine{"dft"}, DeckLine{"  odft"}, DeckLine{"end"}}};
            }
            QString line = "  spinspin";
            if (cfg.properties.spinspinPairs == SpinSpinPairs::Hfp) {
                const auto pairs = nwchemSpinSpinPairs(d);
                QStringList numbers{QString::number(pairs.size())};
                for (const auto &[a, b] : pairs)
                    numbers << QString::number(a + 1) << QString::number(b + 1);
                QStringList lines;
                for (int k = 0; k < numbers.size(); k += 16)
                    lines << numbers.mid(k, 16).join(' ');
                line += ' ' + lines.join(" \\\n    ");
            }
            DeckBlock prop;
            prop.keyword = "property";
            prop.setting = "prop_spinspin";
            prop.lines << DeckLine{"property"};
            for (const auto &part : line.split('\n'))
                prop.lines << DeckLine{part};
            prop.lines << DeckLine{"end"};
            deck.items << std::move(prop);
        }
        deck.items << DeckTask{
            .phase = NwchemTaskPhase::SpinSpin, .command = "task dft property", .setting = "prop_spinspin"};
    }

    // Phase 12: After (extra_tasks)
    if (!cfg.extraTasks.trimmed().isEmpty()) {
        deck.items << DeckExtra{.key = "extra_tasks",
                                .rawText = cfg.extraTasks,
                                .phase = NwchemTaskPhase::After,
                                .parsedTaskCommands = nwchemTaskLines(cfg.extraTasks)};
    }

    // Restart continue: mark the first generated tasks already finished in the previous job as skipped.
    if (restart.mode == "continue") {
        qsizetype beforeTasks = 0;
        for (const auto &item : deck.items)
            if (const auto *extra = std::get_if<DeckExtra>(&item);
                extra && extra->phase == NwchemTaskPhase::Before)
                beforeTasks += extra->parsedTaskCommands.size();
        const qsizetype done = restart.done.size() - beforeTasks;
        qsizetype skipped = 0;
        for (auto &item : deck.items) {
            if (auto *task = std::get_if<DeckTask>(&item); task && task->generated && skipped < done) {
                task->skipped = true;
                ++skipped;
            }
        }
    }

    return deck;
}

NwchemTaskPlan projectTaskPlan(const NwchemDeck &deck) {
    NwchemTaskPlan plan;
    int mainCount = 0;
    for (const auto &item : deck.items) {
        if (const auto *extra = std::get_if<DeckExtra>(&item)) {
            for (const auto &cmd : extra->parsedTaskCommands)
                plan.steps << NwchemTaskStep{extra->phase, cmd, false};
        } else if (const auto *task = std::get_if<DeckTask>(&item)) {
            if (task->phase == NwchemTaskPhase::Main) {
                if (task->isFrequency)
                    plan.frequency = mainCount;
                ++mainCount;
            }
            if (task->skipped)
                ++plan.finished;
            plan.steps << NwchemTaskStep{task->phase, task->command, task->skipped};
        }
    }
    return plan;
}

NwchemGeneratedInput renderNwchemDeck(const NwchemDeck &deck) {
    NwchemGeneratedInput result;
    int line = 0;
    bool deferredBlank = false;

    const auto resumeBlank = [&](bool startsWithBlank) {
        if (deferredBlank && !startsWithBlank) {
            result.text += '\n';
            ++line;
        }
        deferredBlank = false;
    };

    const auto emitLine = [&](const DeckLine &dl) {
        if (!dl.text.trimmed().isEmpty()) {
            for (const auto &key : dl.settingKeys)
                result.outline.settings[key].insert(line);
            if (dl.advanced)
                result.outline.advanced.insert(line);
            if (dl.extra)
                result.outline.extra.insert(line);
        }
        result.text += dl.text + '\n';
        ++line;
    };

    const auto emitBlock = [&](const DeckBlock &blk) {
        if (blk.lines.isEmpty())
            return;
        resumeBlank(blk.leadingBlank);
        if (blk.leadingBlank) {
            result.text += '\n';
            ++line;
        }
        const int firstLine = line;
        bool hasAdvanced = false;
        for (const auto &dl : blk.lines) {
            if (dl.advanced && !dl.text.trimmed().isEmpty())
                hasAdvanced = true;
            emitLine(dl);
        }
        NwchemInputBlock info{firstLine,
                              line - firstLine,
                              blk.keyword,
                              blk.title.isEmpty() ? blk.lines.first().text.trimmed() : blk.title,
                              blk.targets,
                              blk.setting,
                              hasAdvanced ? blk.group : QString()};
        if (hasAdvanced && !info.targets.contains(SettingTarget::Calculation))
            info.targets << SettingTarget::Calculation;
        result.outline.blocks << std::move(info);
    };

    for (const auto &item : deck.items) {
        if (const auto *dl = std::get_if<DeckLine>(&item)) {
            resumeBlank(dl->text.isEmpty());
            emitLine(*dl);
        } else if (const auto *blk = std::get_if<DeckBlock>(&item)) {
            emitBlock(*blk);
        } else if (const auto *extra = std::get_if<DeckExtra>(&item)) {
            const auto trimmed = extra->rawText.trimmed();
            if (trimmed.isEmpty())
                continue;
            DeckBlock blk;
            blk.keyword = "additional";
            blk.title = trimmed.section('\n', 0, 0);
            blk.setting = extra->key;
            blk.targets = {SettingTarget::Calculation};
            blk.leadingBlank = true;
            blk.lines << DeckLine{"# Additional input (not checked by MolForma)", false, true, {extra->key}};
            for (const auto &rawLine : trimmed.split('\n'))
                blk.lines << DeckLine{rawLine, false, true, {extra->key}};
            emitBlock(blk);
        } else if (const auto *task = std::get_if<DeckTask>(&item)) {
            if (!task->skipped) {
                DeckBlock blk;
                blk.keyword = "task";
                blk.setting = task->setting;
                blk.group = task->group;
                blk.lines << DeckLine{task->command, task->advanced, false, task->settingKeys};
                emitBlock(blk);
            } else {
                resumeBlank(false);
                for (const auto &key : task->settingKeys)
                    if (!result.outline.settings.contains(key))
                        result.outline.settings.insert(key, {});
                if (result.text.endsWith("\n\n") || result.text == "\n") {
                    result.text.chop(1);
                    --line;
                    deferredBlank = true;
                }
            }
        }
    }

    return result;
}

} // namespace mf
