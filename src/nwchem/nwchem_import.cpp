// SPDX-License-Identifier: GPL-2.0-or-later
#include "nwchem/nwchem_import.h"
#include "editing/chemistry.h"
#include "foundation/i18n.h"
#include "model/numbers.h"
#include "model/units.h"
#include "nwchem/nwchem.h"
#include "nwchem/nwchem_syntax.h"
#include <QSet>
#include <algorithm>
#include <cmath>

namespace mf {
namespace {
bool number(const QString &text, double &value) {
    const auto n = fortranNumber(text);
    value = n.value_or(0);
    return n.has_value();
}

// NWChem atom tags: the element symbol followed by any label ("C1", "H_a"), "bq" for ghosts.
QString tagElement(QString tag, bool &ghost) {
    ghost = false;
    if (tag.compare("bq", Qt::CaseInsensitive) == 0 || tag.compare("x", Qt::CaseInsensitive) == 0)
        return {}; // Point charges and dummy centers carry no element.
    if (tag.startsWith("bq", Qt::CaseInsensitive) && tag.size() > 2) {
        ghost = true;
        tag = tag.mid(2);
    }
    const auto valid = [](const QString &symbol) {
        try {
            element(symbol);
            return true;
        } catch (const std::exception &) {
            return false;
        }
    };
    if (tag.size() >= 2 && tag[1].isLetter()) {
        const auto two = tag.left(1).toUpper() + tag.mid(1, 1).toLower();
        if (valid(two))
            return two;
    }
    const auto one = tag.left(1).toUpper();
    return valid(one) ? one : QString();
}
} // namespace

QStringList nwchemStatements(const QString &text) {
    QStringList out;
    const auto stmts = parseNwchemStatements(text);
    out.reserve(stmts.size());
    for (const auto &stmt : stmts)
        out << stmt.raw;
    return out;
}

NwchemImport importNwchemInput(const QString &text) {
    NwchemImport result;
    auto &d = result.document;
    auto &notes = result.notes;
    auto settings = nwchemDefaults();
    const auto parsed = parseNwchemInput(text);
    QStringList tasks;
    bool haveGeometry = false;
    int multiplicity = 0;
    double responseFrequency = 0;
    QVector<double> ordWavelengths;
    bool normalRaman = true;
    QJsonObject overrides;
    QSet<int> fixedAtoms;
    int fixedBudget = 1000000;   // Atom numbers expanded from ranges, however often they repeat.
    QMap<int, int> atomOfCenter; // 1-based NWChem center number → MolForma atom index.
    // The SCF thresholds of the scf block (thresh) and of the dft block (convergence energy, density
    // and gradient), read once the method is known.
    QStringList scfThresholds, dftThresholds;
    struct NebEndAtom {
        QString element;
        bool ghost = false;
        Vec position;
    };
    QVector<NebEndAtom> nebEnd; // The end of an NEB path ("geometry endgeom"), in Å.
    int tddftRoot = 0;          // The excited state of a TDDFT gradient ("grad; root n").

    for (const auto &node : parsed.nodes) {
        const auto &header = node.isBlock ? node.block.header : node.statement;
        const auto w = header.words();
        const auto keyword = node.isBlock ? node.block.keyword : node.statement.keyword();
        const auto &body = node.block.body;

        // The DFT block that turns UKS on for MolForma's spin–spin coupling task.
        if (node.isBlock && !tasks.isEmpty() && keyword == "dft" && body.size() == 1 &&
            body[0].keyword() == "odft")
            continue;
        // Method blocks after the first task belong to later steps (e.g. a follow-up single point).
        if (node.isBlock && !tasks.isEmpty() &&
            QStringList{"basis", "ecp", "scf", "dft", "mp2", "ccsd", "cosmo", "relativistic", "tddft"}
                .contains(keyword)) {
            notes << tr("最初のtaskより後の計算条件（後続の計算）は取り込みません。");
            continue;
        }

        if (!node.isBlock) {
            if (keyword == "start" || keyword == "restart") {
                if (w.size() > 1)
                    settings["start"] = w[1];
            } else if (keyword == "title") {
                settings["title"] = w.mid(1).join(' ').left(120);
            } else if (keyword == "charge") {
                double q;
                if (number(w.value(1), q) && q == std::floor(q) && std::abs(q) <= 1000)
                    d.setCharge(int(q));
            } else if (keyword == "memory") {
                // memory [total] <n> <unit> [heap <n> <unit>] [stack ...] [global ...]: MolForma keeps the
                // total in MB; without "total", heap + stack + global.
                double total = 0, parts = 0;
                for (int k = 1; k + 1 < w.size(); ++k) {
                    double n;
                    if (!number(w[k], n))
                        continue;
                    const auto unit = w[k + 1].toLower();
                    const double mb = unit == "gb"   ? n * 1024
                                      : unit == "mb" ? n
                                      : unit == "kb" ? n / 1024
                                                     : -1;
                    if (mb <= 0)
                        continue;
                    if (QStringList{"heap", "stack", "global"}.contains(w[k - 1].toLower()))
                        parts += mb;
                    else
                        total = mb;
                }
                if (total > 0 || parts > 0) // Out of range values stay out of range, as validation reports.
                    settings["memory_mb"] = int(std::round(std::min(total > 0 ? total : parts, 1e9)));
            } else if (keyword == "task") {
                tasks << w.mid(1).join(' ').toLower();
            } else if (!QStringList{"echo", "print", "noprint", "scratch_dir", "permanent_dir"}.contains(
                           keyword)) {
                notes << tr("取り込まない指示: %1").arg(header.raw.left(80));
            }
            continue;
        }

        if (keyword == "geometry" && w.value(1).toLower() == "endgeom") {
            double scale = 1;
            for (int k = 1; k + 1 < w.size(); ++k)
                if (w[k].toLower() == "units")
                    scale = w[k + 1].toLower().startsWith("a") && w[k + 1].toLower() != "au" &&
                                    w[k + 1].toLower() != "atomic"
                                ? 1
                                : BohrToAngstrom;
            for (const auto &stmt : body) {
                const auto row = stmt.words();
                double x, y, z;
                bool ghost = false;
                if (row.size() >= 4 && number(row[1], x) && number(row[2], y) && number(row[3], z))
                    nebEnd.append({tagElement(row[0], ghost), ghost, Vec(x, y, z) * scale});
            }
        } else if (keyword == "geometry") {
            if (haveGeometry) {
                notes << tr("2番目以降のGEOMETRYは取り込みません。");
                continue;
            }
            haveGeometry = true;
            double scale = 1;
            for (int k = 1; k + 1 < w.size(); ++k)
                if (w[k].toLower() == "units") {
                    const auto unit = w[k + 1].toLower();
                    scale = unit.startsWith("a") && unit != "au" && unit != "atomic" ? 1
                            : unit == "nm" || unit == "nanometers"                   ? 10
                            : unit == "pm" || unit == "picometers"                   ? 0.01
                                                                                     : BohrToAngstrom;
                }
            settings["geometry_units"] = scale == BohrToAngstrom ? "bohr" : "angstrom";
            for (const auto &child : node.block.children) {
                if (child.keyword == "zmatrix")
                    fail(tr("Z-matrix形式のGEOMETRYは取り込めません。Cartesian座標の入力を使ってください。"));
                notes << tr("GEOMETRYの%1は取り込みません。").arg(child.keyword);
            }
            int centers = 0; // NWChem numbers every center, including skipped point charges.
            for (const auto &stmt : body) {
                const auto row = stmt.words();
                const auto first = stmt.keyword();
                if (first == "symmetry" || first == "load")
                    continue;
                double x, y, z;
                if (row.size() < 4 || !number(row[1], x) || !number(row[2], y) || !number(row[3], z))
                    continue;
                bool ghost;
                const auto symbol = tagElement(row[0], ghost);
                ++centers;
                if (symbol.isEmpty()) {
                    notes << tr("元素を判定できない中心を取り込みません: %1").arg(row[0]);
                    continue;
                }
                atomOfCenter[centers] = d.atomCount();
                Atom a;
                a.element = symbol;
                a.ghost = ghost;
                a.position = Vec(x, y, z) * scale;
                for (int k = 4; k + 1 < row.size(); ++k)
                    if (row[k].toLower() == "mass") {
                        double m;
                        if (number(row[k + 1], m) && m > 0)
                            a.mass = m;
                    }
                d.addAtom(std::move(a));
            }
        } else if (keyword == "basis") {
            static const QSet<QString> qualifiers{"spherical", "cartesian", "segment", "nosegment",
                                                  "rel",       "print",     "noprint"};
            QString name = "ao basis";
            for (int k = 1; k < w.size(); ++k) {
                const auto low = w[k].toLower();
                if (!qualifiers.contains(low)) {
                    name = low;
                    break;
                }
            }
            if (name != "ao basis") {
                if (name == "cd basis")
                    settings["ri_j"] = true;
                else
                    notes << tr("名前付きの基底「%1」は取り込みません。").arg(name);
                continue;
            }
            for (const auto &option : w.mid(1))
                if (option.toLower() == "spherical" || option.toLower() == "cartesian")
                    settings["basis_functions"] = option.toLower();
            const auto known = [](const QString &basis) {
                for (const auto &c : nwchemChoices("basis"))
                    if (c.value == basis)
                        return true;
                return false;
            };
            // Shells written out (not from the library) are pasted bases; those of ghosts follow the
            // element's.
            QStringList pasted;
            bool ghostShells = false;
            for (const auto &stmt : body) {
                const auto row = stmt.words();
                if (row.value(1).toLower() == "library")
                    continue;
                double n;
                if (!row.isEmpty() && !number(row[0], n))
                    ghostShells = row[0].startsWith("bq", Qt::CaseInsensitive);
                if (!ghostShells && !row.isEmpty()) // As MolForma writes them: numbers below their shell.
                    pasted << (number(row[0], n) ? "    " : "  ") + row.join(' ');
            }
            if (!pasted.isEmpty()) {
                const auto pastedText = pasted.join('\n') + '\n';
                if (const auto read = nwchemPastedBasis(pastedText, false); read.error.isEmpty())
                    settings["basis_custom"] = pastedText;
                else
                    notes << tr("基底の指定を取り込みません: %1").arg(read.error);
            }
            for (const auto &stmt : body) {
                const auto row = stmt.words();
                if (row.size() < 3 || row[1].toLower() != "library")
                    continue;
                const auto library = row.last().toLower();
                if (row[0].startsWith("bq", Qt::CaseInsensitive))
                    continue; // Ghost entries follow the element's basis.
                if (!known(library)) {
                    notes << tr("基底「%1」（%2）はMolFormaの一覧にないため取り込みません。")
                                 .arg(library, row[0]);
                    continue;
                }
                if (row[0] == "*")
                    settings["basis"] = library;
                else {
                    bool ghost;
                    const auto symbol = tagElement(row[0], ghost);
                    if (!symbol.isEmpty())
                        overrides[symbol] = library;
                }
            }
        } else if (keyword == "scf") {
            for (const auto &stmt : body) {
                const auto row = stmt.words();
                const auto option = stmt.keyword();
                const QStringList spins{"singlet", "doublet", "triplet", "quartet",
                                        "quintet", "sextet",  "septet",  "octet"};
                if (option == "rhf" || option == "uhf" || option == "rohf")
                    settings["reference"] = option;
                else if (spins.contains(option))
                    multiplicity = spins.indexOf(option) + 1;
                else if (option == "nopen")
                    multiplicity = std::clamp(row.value(1).toInt(), 0, 1000) + 1;
                else if (option == "maxiter")
                    settings["scf_maxiter"] = row.value(1).toInt();
                else if (option == "thresh")
                    scfThresholds << row.value(1);
            }
        } else if (keyword == "dft") {
            bool hasCam = false;
            for (const auto &stmt : body) {
                const auto row = stmt.words();
                const auto option = stmt.keyword();
                if (option == "xc") {
                    const auto xc = row.mid(1).join(' ').toLower().simplified();
                    QString match = "custom";
                    for (const auto &c : nwchemChoices("functional"))
                        if (nwchemFunctionalXc(c.value).toLower() == xc)
                            match = c.value;
                    settings["functional"] = match;
                    if (match == "custom")
                        settings["xc_custom"] = row.mid(1).join(' ');
                } else if (option == "cam")
                    hasCam = true;
                else if (option == "mult")
                    multiplicity = row.value(1).toInt();
                else if (option == "odft")
                    settings["reference"] = "uhf";
                else if (option == "iterations")
                    settings["scf_maxiter"] = row.value(1).toInt();
                else if (option == "grid") {
                    for (const auto &value : row.mid(1))
                        if (QStringList{"coarse", "medium", "fine", "xfine", "huge"}.contains(
                                value.toLower()))
                            settings["grid"] = value.toLower();
                } else if (option == "convergence") {
                    for (int k = 1; k + 1 < row.size(); ++k)
                        if (QStringList{"energy", "density", "gradient"}.contains(row[k].toLower()))
                            dftThresholds << row[k + 1];
                } else if (option == "disp")
                    for (int k = 1; k + 1 < row.size(); ++k)
                        if (row[k].toLower() == "vdw")
                            settings["dispersion"] = row[k + 1] == "3"   ? "d3"
                                                     : row[k + 1] == "4" ? "d3bj"
                                                                         : "none";
            }
            if (settings["functional"] == "cam-b3lyp" && !hasCam)
                notes << tr(
                    "CAM-B3LYPの交換項に対応するcamパラメータがありません。汎関数を確認してください。");
        } else if (keyword == "mp2" || keyword == "ccsd") {
            // "freeze atomic" (or "freeze core atomic") is the frozen-core choice; "freeze 0" is none.
            for (const auto &stmt : body) {
                const auto row = stmt.words();
                if (keyword == "ccsd" && stmt.keyword() == "maxiter")
                    settings["cc_maxiter"] = row.value(1).toInt();
                if (stmt.keyword() != "freeze")
                    continue;
                double n;
                if (row.mid(1).join(' ').toLower().contains("atomic"))
                    settings["freeze_core"] = true;
                else if (number(row.last(), n) && n > 0)
                    notes << tr("凍結軌道数（freeze %1）は取り込みません。「2 計算条件」の詳細設定"
                                "（凍結する占有軌道数）で指定してください。")
                                 .arg(n);
            }
        } else if (keyword == "tddft") {
            settings["tddft"] = true;
            bool triplets = true;
            for (const auto &stmt : body) {
                const auto row = stmt.words();
                const auto option = stmt.keyword();
                if (option == "nroots")
                    settings["tddft_roots"] = row.value(1).toInt();
                else if (option == "cdspectrum")
                    settings["tddft_cdspectrum"] = true;
                else if (option == "cis")
                    settings["tddft_tda"] = true;
                else if (option == "notriplet" || option == "singlet")
                    triplets = false;
                else if (option == "triplet")
                    triplets = true;
                else if (option == "root" && row.value(1).toInt() > 0)
                    tddftRoot = row.value(1).toInt();
            }
            for (const auto &child : node.block.children) {
                if (child.keyword != "grad")
                    continue;
                for (const auto &stmt : child.body)
                    if (stmt.keyword() == "root" && stmt.words().value(1).toInt() > 0)
                        tddftRoot = stmt.words().value(1).toInt();
            }
            settings["tddft_triplets"] = triplets;
        } else if (keyword == "cosmo") {
            settings["solvent"] = "cosmo";
            for (const auto &stmt : body) {
                const auto row = stmt.words();
                const auto option = stmt.keyword();
                double value;
                if (option == "dielec" && number(row.value(1), value))
                    settings["dielectric"] = value;
                else if (option == "solvent")
                    settings["solvent_name"] = row.value(1).toLower();
                else if (option == "do_cosmo_smd" && row.value(1).toLower().startsWith('t'))
                    settings["solvent"] = "smd";
            }
        } else if (keyword == "relativistic") {
            QString mode = "none";
            for (const auto &stmt : body) {
                const auto row = stmt.words();
                const auto option = stmt.keyword();
                QString kind;
                if (option == "zora")
                    kind = "zora";
                else if (option == "douglas-kroll")
                    kind = "dkh";
                else if (option == "x2c")
                    kind = "x2c";
                else
                    continue;
                const auto rest = row.mid(1);
                const bool disabled = std::any_of(rest.cbegin(), rest.cend(), [](const QString &tok) {
                    const auto low = tok.toLower();
                    return low == "off" || low == "false";
                });
                if (disabled) {
                    if (mode == kind)
                        mode = "none";
                } else
                    mode = kind;
            }
            settings["relativistic"] = mode;
        } else if (keyword == "driver") {
            for (const auto &stmt : body) {
                const auto row = stmt.words();
                const auto option = stmt.keyword();
                if (option == "maxiter")
                    settings["opt_maxiter"] = row.value(1).toInt();
                else if (option == "tight" || option == "loose")
                    settings["opt_convergence"] = option;
            }
        } else if (keyword == "property") {
            bool hasGshift = false, hasHyperfine = false;
            double blockFrequency = 0;
            QString gridKind;
            QStringList grid;
            bool giao = false;
            for (const auto &stmt : body) {
                const auto lower = stmt.lowerWords();
                const auto option = stmt.keyword();
                if (lower.contains("gshift"))
                    hasGshift = true;
                if (lower.contains("hyperfine"))
                    hasHyperfine = true;
                if (option == "giao")
                    giao = true;
                if (option == "esp" || option == "efield")
                    gridKind = option;
                if (option == "grid")
                    grid = lower;
                if (option == "response" || option == "aoresponse")
                    number(lower.value(2), blockFrequency);
                if (option == "spinspin") {
                    settings["prop_spinspin"] = true;
                    // A list of pairs is MolForma's H, F and P pairs; without one, every pair.
                    settings["spinspin_pairs"] = lower.size() > 1 ? "hfp" : "all";
                }
                if (option == "mulliken")
                    settings["prop_mulliken"] = true;
                else if (option == "shielding")
                    settings["prop_nmr"] = true;
                else if (option == "aoresponse" || option == "response") {
                    if (number(lower.value(2), responseFrequency) && responseFrequency == 0)
                        settings["prop_polarizability"] = true;
                }
            }
            if (hasGshift && hasHyperfine)
                settings["prop_epr"] = true;
            if (giao && blockFrequency > 0)
                ordWavelengths.append(45.5633525316 / blockFrequency);
            if (!gridKind.isEmpty() && !grid.isEmpty()) {
                settings["prop_" + gridKind + "_grid"] = true;
                const int pad = grid.indexOf("pad"), ngrid = grid.indexOf("ngrid");
                double padding;
                if (pad >= 0 && number(grid.value(pad + 1), padding))
                    settings["property_grid_padding"] = padding;
                if (ngrid >= 0)
                    settings["property_grid_points"] = grid.value(ngrid + 1).toInt();
            }
        } else if (keyword == "raman") {
            for (const auto &stmt : body)
                if (stmt.keyword() == "resonance")
                    normalRaman = false;
        } else if (keyword == "constraints") {
            for (const auto &stmt : body) {
                const auto row = stmt.words();
                if (stmt.keyword() == "fix" && row.value(1).toLower() == "atom") {
                    for (const auto &item : row.mid(2)) {
                        // Atom numbers and ranges such as 1:5.
                        const int first = item.section(':', 0, 0).toInt(),
                                  last = item.section(':', -1).toInt();
                        for (int n = first; n >= 1 && n <= last && n <= 100000 && fixedBudget > 0;
                             ++n, --fixedBudget)
                            fixedAtoms.insert(n);
                    }
                } else if (!QStringList{"clear", ""}.contains(stmt.keyword()))
                    notes << tr("constraintsの指示を取り込みません: %1").arg(stmt.raw.left(60));
            }
        } else if (keyword == "bsse") {
            settings["bsse"] = true;
            notes << tr("BSSEの単量体はMolFormaが結合から決め直します。");
        } else if (keyword == "mepgs") {
            for (const auto &stmt : body) {
                const auto row = stmt.words();
                const auto option = stmt.keyword();
                double value;
                if (option == "maxmep")
                    settings["irc_points"] = row.value(1).toInt();
                else if (option == "maxiter")
                    settings["opt_maxiter"] = row.value(1).toInt();
                else if (option == "stride" && number(row.value(1), value))
                    settings["irc_stride"] = value;
                else if (option == "forward" || option == "backward")
                    settings["irc_direction"] = option;
            }
        } else if (keyword == "neb") {
            for (const auto &stmt : body) {
                const auto row = stmt.words();
                const auto key = stmt.keyword();
                double value;
                if (!number(row.value(1), value))
                    continue;
                if (key == "nbeads")
                    settings["neb_beads"] = int(value);
                else if (key == "kbeads")
                    settings["neb_spring"] = value;
                else if (key == "maxiter")
                    settings["neb_maxiter"] = int(value);
                else if (key == "stepsize")
                    settings["neb_stepsize"] = value;
            }
        } else if (keyword == "ecp") {
            // MolForma chooses the ECP that belongs to the library basis; ECPs written out are pasted ones.
            QStringList pasted;
            for (const auto &stmt : body)
                if (const auto row = stmt.words(); !row.isEmpty() && row.value(1).toLower() != "library") {
                    double n;
                    pasted << (number(row[0], n) ? "    " : "  ") + row.join(' ');
                }
            if (!pasted.isEmpty()) {
                const auto pastedText = pasted.join('\n') + '\n';
                if (const auto read = nwchemPastedBasis(pastedText, true); read.error.isEmpty())
                    settings["ecp_custom"] = pastedText;
                else
                    notes << tr("ECPの指定を取り込みません: %1").arg(read.error);
            }
        } else {
            notes << tr("%1ブロックは取り込みません。").arg(keyword);
        }
    }
    if (d.isEmpty())
        fail(tr("NWChem入力にCartesian座標のGEOMETRYがありません。"));
    if (ordWavelengths.size() >= 2 && ordWavelengths.size() <= 50) {
        std::sort(ordWavelengths.begin(), ordWavelengths.end());
        bool uniform = ordWavelengths.last() > ordWavelengths.first();
        for (int i = 0; i < ordWavelengths.size(); ++i)
            uniform &= std::abs(ordWavelengths[i] -
                                (ordWavelengths.first() + (ordWavelengths.last() - ordWavelengths.first()) *
                                                              i / (ordWavelengths.size() - 1))) < 1e-4;
        if (uniform) {
            settings["prop_ord"] = true;
            settings["ord_start_nm"] = ordWavelengths.first();
            settings["ord_end_nm"] = ordWavelengths.last();
            settings["ord_points"] = int(ordWavelengths.size());
        } else
            notes << tr("等間隔でないORD波長列は取り込みません。");
    } else if (!ordWavelengths.isEmpty())
        notes << tr("ORD波長列は2〜50点を取り込めます。");
    // Tasks: theory and operation; optimization followed by frequencies becomes one choice.
    QStringList operations;
    QString theory;
    for (const auto &task : tasks) {
        const auto parts = task.split(' ', Qt::SkipEmptyParts);
        const auto first = parts.value(0), operation = parts.value(1, "energy");
        if (first == "esp") {
            settings["prop_esp"] = true;
            continue;
        }
        if (first == "tddft") {
            settings["tddft"] = true;
            theory = "dft";
            // An excited state's optimization: the state of the gradient.
            if (operation == "optimize") {
                operations << "optimize";
                if (tddftRoot > 0)
                    settings["tddft_root"] = tddftRoot;
            }
            continue;
        }
        if (first == "dft" && operation == "raman" && normalRaman) {
            settings["prop_raman"] = true;
            if (responseFrequency > 0)
                settings["raman_wavelength_nm"] = 45.5633525316 / responseFrequency;
            if (!operations.contains("frequencies"))
                operations << "frequencies";
            if (theory.isEmpty())
                theory = "dft";
            if (parts.contains("numerical"))
                settings["numerical_frequencies"] = true;
            continue;
        }
        if (!QStringList{"scf", "dft", "mp2", "ccsd", "ccsd(t)"}.contains(first)) {
            notes << tr("取り込まないtask: %1").arg(task);
            continue;
        }
        if (theory.isEmpty())
            theory = first;
        else if (theory != first && operation != "property")
            notes << tr("手法の異なるtask（%1）は取り込みません。").arg(task);
        if (operation != "property")
            operations << (operation.startsWith("freq") ? "frequencies" : operation);
        if (operation.startsWith("freq") && parts.contains("numerical"))
            settings["numerical_frequencies"] = true;
    }
    if (!theory.isEmpty())
        settings["method"] = theory == "scf" ? "hf" : theory;
    // SCF convergence: the level whose thresholds the method's block sets; NWChem's own without any.
    if (const auto &values = settings["method"] == "dft" ? dftThresholds : scfThresholds; values.isEmpty())
        settings["scf_convergence"] = "default";
    else {
        QString level;
        for (const auto *candidate : {"normal", "tight", "verytight"}) {
            const double target = nwchemScfThreshold({{"scf_convergence", candidate}}).toDouble();
            if (std::all_of(values.begin(), values.end(), [&](const QString &value) {
                    double n;
                    return number(value, n) && std::abs(n / target - 1) < 1e-9;
                }))
                level = candidate;
        }
        if (level.isEmpty())
            notes << tr("SCFの収束閾値（%1）は取り込みません。「2 計算条件」の詳細設定で指定してください。")
                         .arg(values.join(' '));
        else
            settings["scf_convergence"] = level;
    }
    if (operations.contains("mepgs"))
        settings["task"] = "irc";
    else if (operations.contains("neb"))
        settings["task"] = "neb";
    else if (operations.contains("saddle"))
        settings["task"] = operations.contains("frequencies") ? "saddle_frequencies" : "saddle";
    else if (operations.contains("optimize"))
        settings["task"] = operations.contains("frequencies") ? "optimize_frequencies" : "optimize";
    else if (operations.contains("frequencies"))
        settings["task"] = "frequencies";
    else if (operations.contains("gradient"))
        settings["task"] = "gradient";
    if (!overrides.isEmpty())
        settings["basis_overrides"] = overrides;
    if (multiplicity > 0)
        d.setMultiplicity(multiplicity);
    // Store only values that differ from the defaults, as the calculation tab does.
    QJsonObject stored;
    const auto defaults = nwchemDefaults();
    for (auto it = settings.begin(); it != settings.end(); ++it)
        if (defaults[it.key()] != it.value())
            stored[it.key()] = it.value();
    d.setDataEntry("nwchem", stored);
    // Bonds and their orders from the geometry, as for XYZ files.
    perceiveBonds(d);
    for (int n : fixedAtoms)
        if (atomOfCenter.contains(n))
            d.updateAtomAt(atomOfCenter[n], [](Atom &a) { a.fixed = true; });
    // The end of an NEB path, atom by atom in the same order as the geometry.
    if (!nebEnd.isEmpty()) {
        bool same = nebEnd.size() == d.atomCount();
        QJsonObject end;
        for (int i = 0; same && i < d.atomCount(); ++i) {
            const auto &atom = d.atomAt(i);
            same = nebEnd[i].element == atom.element && nebEnd[i].ghost == atom.ghost;
            end[d.externalId(atom.id)] = vectorToJson(nebEnd[i].position);
        }
        if (same) {
            auto stored = d.data()["nwchem"].toObject();
            stored["neb_end"] = end;
            d.setDataEntry("nwchem", stored);
        } else
            notes << tr("NEBの終点（geometry endgeom）の原子が始点と一致しないため、終点を取り込みません。");
    }
    notes.removeDuplicates();
    return result;
}
} // namespace mf
