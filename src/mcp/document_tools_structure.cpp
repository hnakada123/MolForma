// SPDX-License-Identifier: GPL-2.0-or-later
#include "editing/atom_properties.h"
#include "editing/library.h"
#include "editing/operations.h"
#include "editing/peptide.h"
#include "editing/solvation.h"
#include "mcp/json_schema.h"
#include "mcp/server.h"
#include "mcp/server_detail.h"
#include "mcp/tools.h"
#include "model/geometry.h"
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <algorithm>

// Structure inspection, template placement, solvation, geometry editing, measurements,
// atom properties and history navigation tools for McpServer.
namespace mf {
using namespace mcp_detail;
namespace {
// For documents too large to read whole: each chain with the number and the range of numbers of its polymer
// residues (amino acids, nucleotides) and its waters, every other residue (ligands, ions, sugars) on its own.
QJsonObject residueSummary(const Document &d) {
    QVector<QJsonObject> chains;
    QHash<QString, int> chainIndex;
    QJsonArray others;
    qsizetype registered = 0;
    for (const auto &r : d.residues()) {
        registered += r.atoms.size();
        const auto chain = r.metadata.value("pdb_chain").toString();
        const bool polymer = polymerResidue(r), water = waterResidue(r.code);
        if (!polymer && !water) {
            others.append(QJsonObject{
                {"chain", chain}, {"number", r.number}, {"code", r.code}, {"atoms", r.atoms.size()}});
            continue;
        }
        auto it = chainIndex.find(chain);
        if (it == chainIndex.end()) {
            it = chainIndex.insert(chain, chains.size());
            chains.append({{"chain", chain}, {"polymer", 0}, {"waters", 0}});
        }
        auto &o = chains[*it];
        if (water) {
            o["waters"] = o["waters"].toInt() + 1;
            continue;
        }
        o["first"] = o["polymer"].toInt() ? std::min(o["first"].toInt(), r.number) : r.number;
        o["last"] = o["polymer"].toInt() ? std::max(o["last"].toInt(), r.number) : r.number;
        o["polymer"] = o["polymer"].toInt() + 1;
    }
    QJsonArray list;
    for (const auto &o : chains)
        list.append(o);
    return {{"chains", list}, {"others", others}, {"atomsOutsideResidues", d.atomCount() - registered}};
}
} // namespace

void McpServer::registerStructureTools() {
    const auto text = type("string");
    const auto requireAtoms = [](const Document &d, const Ids &ids) { return d.resolveAtoms(ids); };

    addTool({.name = "list_documents",
             .title = "List documents",
             .description = "List the workspace owned by this process. Its ID expires on process exit.",
             .global = true,
             .output = object(
                 {{"documents", QJsonObject{{"type", "array"},
                                            {"items", object({{"documentId", text},
                                                              {"revision", text},
                                                              {"uri", text},
                                                              {"gui", type("boolean")}},
                                                             {"documentId", "revision", "uri", "gui"})}}}},
                 {"documents"})},
            [this](const QJsonObject &) -> QJsonObject {
                return {{"documents", QJsonArray{QJsonObject{{"documentId", id},
                                                             {"revision", revision()},
                                                             {"uri", "molforma://documents/" + id},
                                                             {"gui", bool(editor.document)}}}}};
            });
    addTool({.name = "get_document",
             .title = "Read document",
             .description =
                 "Read the revision with the committed project and/or separate candidate (stable atom "
                 "IDs). include defaults to both; [] returns only metadata (atomCount among it). "
                 "residues summarizes the residues of a document too large to read whole: each chain "
                 "(author chain ID) with the count and number range of its polymer residues and its "
                 "waters, and every other residue (ligands, ions, sugars) with chain, number and code, "
                 "as cut_out_site takes them.",
             .properties = {{"include", QJsonObject{{"type", "array"},
                                                    {"items", choice({"project", "candidate", "residues"})},
                                                    {"uniqueItems", true}}}},
             .output = object({{"documentId", text},
                               {"revision", text},
                               {"formula", text},
                               {"atomCount", type("integer")},
                               {"project", type("object")},
                               {"candidate", QJsonObject{{"type", QJsonArray{"object", "null"}}}},
                               {"hasCandidate", type("boolean")},
                               {"residues", type("object")}},
                              {"documentId", "revision", "formula", "atomCount"}),
             .meta = {{"anthropic/maxResultSizeChars", McpLargeResultChars}}},
            [this](const QJsonObject &args) {
                // Only the parts asked for are made: the project of a large document is megabytes of JSON.
                const auto include =
                    args.contains("include") ? args["include"].toArray() : QJsonArray{"project", "candidate"};
                const auto d = document();
                const auto c = candidate();
                QJsonObject out{{"documentId", id},
                                {"revision", revision()},
                                {"formula", d.formula()},
                                {"atomCount", d.atomCount()}};
                if (include.contains("project"))
                    out["project"] = d.project();
                if (include.contains("candidate"))
                    out["candidate"] = c ? QJsonValue(c->project()) : QJsonValue();
                if (include.contains("residues"))
                    out["residues"] = residueSummary(d);
                if (args.contains("include"))
                    out["hasCandidate"] = c.has_value();
                return out;
            });
    addTool({.name = "list_templates",
             .title = "List templates",
             .description = "List built-in molecular templates and their IDs.",
             .global = true,
             .output = object(
                 {{"templates", QJsonObject{{"type", "array"}, {"items", object({{"id", text}}, {"id"})}}}},
                 {"templates"})},
            [](const QJsonObject &) -> QJsonObject {
                QJsonArray entries;
                for (const auto &t : templates())
                    entries.append(QJsonObject{{"id", t.id},
                                               {"name", t.nameJa},
                                               {"nameEn", t.nameEn},
                                               {"category", templateCategoryName(t.category)}});
                return {{"templates", entries}};
            });
    addEditTool({.name = "place_template",
                 .title = "Place template",
                 .description = "Place a built-in template at an angstrom position.",
                 .properties = {{"templateId", text}, {"position", vectorSchema()}},
                 .required = {"templateId", "position"}},
                [](Document &next, const QJsonObject &args) {
                    placeTemplate(next, findTemplate(args["templateId"].toString()),
                                  vectorFromJson(args["position"]));
                });
    addEditTool(
        {.name = "solvate",
         .title = "Place a solvation shell",
         .description =
             "Place count rigid solvent molecules (default 6) around the atoms ids (default: the whole "
             "molecule): first in contact with them (the solvent's O or N toward cations and polar atoms, "
             "its hydrogens toward anions), then outward, never overlapping. Places fewer when there is no "
             "room. Refine the result (xTB, force field) before a calculation.",
         .properties = {{"solvent", choice(solventTemplates())},
                        {"count", integer(1, 1000)},
                        {"ids", idsSchema()}},
         .required = {"solvent"}},
        [requireAtoms](Document &next, const QJsonObject &args) {
            SolvationOptions options;
            options.count = args["count"].toInt(6);
            if (args.contains("ids"))
                options.around = requireAtoms(next, idsFromJson(args["ids"]));
            solvate(next, findTemplate(args["solvent"].toString()), options);
        });
    addEditTool(
        {.name = "add_atom",
         .title = "Add atom",
         .description = "Add an atom; hydrogen completion defaults to false. Optionally bond to anchorId.",
         .properties = {{"element", text},
                        {"position", vectorSchema()},
                        {"anchorId", text},
                        {"hydrogens", type("boolean")}},
         .required = {"element", "position"}},
        [requireAtoms](Document &next, const QJsonObject &args) {
            const auto anchorExt = args["anchorId"].toString();
            const AtomId anchor = anchorExt.isEmpty() ? AtomId{} : requireAtoms(next, {anchorExt}).first();
            addAtom(next, args["element"].toString(), vectorFromJson(args["position"]), anchor,
                    BondKind::Single, args["hydrogens"].toBool());
        });
    addEditTool(
        {.name = "set_positions",
         .title = "Set atom positions",
         .description = "Set atom positions by stable ID in angstrom. Fixed atoms cannot move.",
         .properties = {{"positions",
                         QJsonObject{
                             {"type", "array"},
                             {"minItems", 1},
                             {"maxItems", MaxAtoms},
                             {"items", QJsonObject{{"type", "object"},
                                                   {"properties",
                                                    QJsonObject{{"id", text}, {"position", vectorSchema()}}},
                                                   {"required", QJsonArray{"id", "position"}},
                                                   {"additionalProperties", false}}}}}},
         .required = {"positions"}},
        [requireAtoms](Document &next, const QJsonObject &args) {
            QSet<AtomId> seen;
            for (const auto &v : args["positions"].toArray()) {
                const auto o = v.toObject();
                const AtomId atomId = requireAtoms(next, {o["id"].toString()}).first();
                if (seen.contains(atomId))
                    fail("Duplicate atom ID in positions.");
                seen.insert(atomId);
                const auto &a = next.atom(atomId);
                const auto p = vectorFromJson(o["position"]);
                if (a.fixed && a.position != p)
                    fail("Fixed atoms cannot move.");
                next.setAtomPosition(atomId, p);
            }
        });
    addEditTool(
        {.name = "set_bond",
         .title = "Set bond",
         .description = "Set or remove a bond between stable atom IDs.",
         .properties = {{"a", text},
                        {"b", text},
                        {"kind", choice({"single", "double", "triple", "aromatic", "dative", "none"})}},
         .required = {"a", "b", "kind"}},
        [requireAtoms](Document &next, const QJsonObject &args) {
            const auto ids = requireAtoms(next, {args["a"].toString(), args["b"].toString()});
            if (ids[0] == ids[1])
                fail("A bond requires two different atoms.");
            changeBond(next, ids[0], ids[1], args["kind"].toString());
        });
    addEditTool({.name = "delete_atoms",
                 .title = "Delete atoms",
                 .description = "Delete atoms and update dependent references.",
                 .properties = {{"ids", idsSchema()}},
                 .required = {"ids"}},
                [requireAtoms](Document &next, const QJsonObject &args) {
                    deleteAtoms(next, requireAtoms(next, idsFromJson(args["ids"])));
                });
    addEditTool({.name = "translate",
                 .title = "Translate atoms",
                 .description = "Translate atoms in angstrom; reject selections containing fixed atoms.",
                 .properties = {{"ids", idsSchema()}, {"offset", vectorSchema()}},
                 .required = {"ids", "offset"}},
                [requireAtoms](Document &next, const QJsonObject &args) {
                    const auto ids = requireAtoms(next, idsFromJson(args["ids"]));
                    for (AtomId atomId : ids)
                        if (next.atom(atomId).fixed)
                            fail("Fixed atoms cannot move.");
                    transform(next, ids, Mat::Identity(), vectorFromJson(args["offset"]));
                });
    addTool({.name = "measure",
             .title = "Measure geometry",
             .description = "Measure 2/3/4 ordered atoms: distance (angstrom), angle/dihedral (degrees).",
             .properties = {{"ids", idsSchema()}},
             .required = {"ids"},
             .output = object({{"value", type("number")}, {"unit", choice({"angstrom", "degree"})}},
                              {"value", "unit"})},
            [this, requireAtoms](const QJsonObject &args) -> QJsonObject {
                const auto d = document();
                const auto ids = requireAtoms(d, idsFromJson(args["ids"]));
                if (ids.size() < 2 || ids.size() > 4)
                    fail("measure requires 2, 3 or 4 atom IDs.");
                return {{"value", measure(d, ids)}, {"unit", ids.size() == 2 ? "angstrom" : "degree"}};
            });
    addEditTool({.name = "set_dimension",
                 .title = "Set distance, angle or dihedral",
                 .description =
                     "Set the distance (angstrom), angle or dihedral (degrees) of 2/3/4 ordered atoms, as in "
                     "the editor: the side of the later atom moves (for unbonded atoms of different "
                     "molecules, the whole later molecule). Fixed atoms cannot move.",
                 .properties = {{"ids", idsSchema()}, {"value", type("number")}},
                 .required = {"ids", "value"}},
                [requireAtoms](Document &next, const QJsonObject &args) {
                    const auto ids = requireAtoms(next, idsFromJson(args["ids"]));
                    setDimension(next, ids, args["value"].toDouble());
                });
    addEditTool(
        {.name = "set_atom_properties",
         .title = "Set atom properties",
         .description =
             "Set properties of atoms by stable ID, as in the editor's atom panel. element replaces the "
             "element (hydrogens: adjust automatic hydrogens); charge is the formal charge; radical the "
             "unpaired electrons; isotope a mass number (0 clears it) or mass an exact mass in amu; fixed "
             "keeps atoms still in edits and optimizations; ghost makes basis-only centers; name the atom "
             "name.",
         .properties = {{"ids", idsSchema()},
                        {"element", text},
                        {"hydrogens", type("boolean")},
                        {"charge", integer(MinimumAtomCharge, MaximumAtomCharge)},
                        {"radical", integer(0, MaximumAtomRadical)},
                        {"isotope", integer(0, 400)},
                        {"mass", QJsonObject{{"type", "number"}, {"exclusiveMinimum", 0}}},
                        {"fixed", type("boolean")},
                        {"ghost", type("boolean")},
                        {"name", text}},
         .required = {"ids"}},
        [requireAtoms](Document &next, const QJsonObject &args) {
            const auto extIds = idsFromJson(args["ids"]);
            if (extIds.isEmpty())
                fail("Specify atom IDs.");
            const auto ids = requireAtoms(next, extIds);
            if (args.contains("isotope") && args.contains("mass"))
                fail("Set either isotope or mass.");
            if (args.contains("element"))
                replaceElement(next, ids, args["element"].toString(), args["hydrogens"].toBool());
            AtomProperties properties;
            if (args.contains("charge"))
                properties.charge = args["charge"].toInt();
            if (args.contains("radical"))
                properties.radical = args["radical"].toInt();
            if (args.contains("isotope"))
                properties.isotope = args["isotope"].toInt();
            if (args.contains("mass"))
                properties.mass = args["mass"].toDouble();
            if (args.contains("fixed"))
                properties.fixed = args["fixed"].toBool();
            if (args.contains("ghost"))
                properties.ghost = args["ghost"].toBool();
            if (args.contains("name"))
                properties.name = args["name"].toString();
            setAtomProperties(next, ids, properties);
        });
    addTool({.name = "history",
             .title = "Confirm, cancel, undo or redo",
             .description = "Confirm/cancel a candidate, or undo/redo a committed edit.",
             .properties = {{"action", choice({"confirm", "cancel", "undo", "redo"})}},
             .required = {"action"},
             .mutation = true},
            [this](const QJsonObject &args) {
                history(args["action"].toString());
                return summary();
            });
}
} // namespace mf
