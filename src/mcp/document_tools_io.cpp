// SPDX-License-Identifier: GPL-2.0-or-later
#include "editing/chemistry.h"
#include "editing/coordinates.h"
#include "editing/operations.h"
#include "editing/site.h"
#include "foundation/files.h"
#include "foundation/structure_file.h"
#include "io/document_storage.h"
#include "io/structure_io.h"
#include "mcp/json_schema.h"
#include "mcp/server.h"
#include "mcp/server_detail.h"
#include "mcp/tools.h"
#include "nwchem/nwchem.h"
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>

// Document import, file loading, active-site cutout, export and project saving tools for McpServer.
namespace mf {
using namespace mcp_detail;
namespace {
constexpr qint64 MaxMcpStructureBytes = 8 * 1024 * 1024;

// Validates MCP path policy, checks regular file size and reads with a single bounded pass
// (eliminating double gzip decompression for .gz structure files).
StructureImport readBoundedStructureFile(const QString &path, StructureImportOptions options,
                                         const McpPolicy &policy) {
    policy.checkPath(path);
    const QFileInfo info(path);
    if (!info.isFile() || info.size() > MaxMcpStructureBytes)
        fail("Expected a regular structure file no larger than 8 MiB.");
    options.maxBytes = MaxMcpStructureBytes;
    return importStructureWithNotes(path, options);
}
} // namespace

void McpServer::registerIoTools() {
    const auto text = type("string");

    addEditTool(
        {.name = "import_document",
         .title = "Import structure",
         .description =
             "Replace structure from XYZ text (preserving project metadata) or a complete MolForma "
             "project JSON string (.molforma.json, version 1 or 2). With format xyz and append true, "
             "the XYZ molecule is added 3 Å beside the current one instead (e.g. to build a dimer). "
             "This is undoable.",
         .properties = {{"format", choice({"xyz", "project"})}, {"text", text}, {"append", type("boolean")}},
         .required = {"format", "text"}},
        [](Document &next, const QJsonObject &args) {
            if (args["append"].toBool() && args["format"] != "xyz")
                fail("append is available for XYZ text only.");
            if (args["append"].toBool())
                insertFragment(next, xyzStructure(args["text"].toString()));
            else if (args["format"] == "xyz")
                replaceCoordinateStructure(next, xyzStructure(args["text"].toString()));
            else
                next = Document::fromProject(parseJson(args["text"].toString().toUtf8()));
        });
    addLoadTool(
        {.name = "open_file",
         .title = "Open structure file",
         .description =
             "Load a local XYZ/MOL/SDF/Mol2/CML/PDB/mmCIF/MolForma project file, NWChem input (.nw) or "
             "Gaussian input (.gjf/.com) as an undoable edit. Structure files keep the calculation settings; "
             "NWChem and Gaussian inputs also set charge and multiplicity, and NWChem inputs the calculation "
             "settings they share with MolForma. Multi-frame XYZ files need frame (0-based). PDB and mmCIF "
             "files read model (default 1), altloc (default: in each residue the location of the highest "
             "occupancy), chains (author chain IDs; default all) and the residue kinds polymer (proteins, "
             "nucleic acids), ligands (other hetero groups: ligands, ions, sugars) and water (default all). "
             "Small-molecule CIF files (fractional coordinates) read the formula unit (the molecules of the "
             "asymmetric unit, completed across the cell) or with cell the unit cell's contents; "
             "minorDisorder adds the minor disorder groups. Files may be gzip-compressed (.gz). Maximum file "
             "size: 8 MiB, also after decompressing. notes lists what the file holds that was not read: "
             "atoms of unknown elements (such as UNX, an unknown atom or ion, element X) and the directives "
             "of an NWChem input that MolForma does not convert.",
         .properties = {{"path", text},
                        {"frame", QJsonObject{{"type", "integer"}, {"minimum", 0}}},
                        {"model", QJsonObject{{"type", "integer"}, {"minimum", 1}}},
                        {"altloc", text},
                        {"chains", strings()},
                        {"polymer", type("boolean")},
                        {"ligands", type("boolean")},
                        {"water", type("boolean")},
                        {"cell", type("boolean")},
                        {"minorDisorder", type("boolean")}},
         .required = {"path"}},
        [this](Document &next, const QJsonObject &args) {
            const auto path = args["path"].toString();
            const auto suffix = structureSuffix(path);
            const int frame = args.contains("frame") ? args["frame"].toInt() : -1;
            MacromoleculeSelection selection;
            selection.model = args.contains("model") ? args["model"].toInt() : 1;
            selection.altloc = args["altloc"].toString();
            for (const auto &chain : args["chains"].toArray())
                selection.chains << chain.toString();
            selection.polymer = args["polymer"].toBool(true);
            selection.ligands = args["ligands"].toBool(true);
            selection.water = args["water"].toBool(true);
            CrystalSelection crystal;
            crystal.cell = args["cell"].toBool();
            crystal.minor = args["minorDisorder"].toBool();
            const auto read = readBoundedStructureFile(path, {selection, frame, crystal, {}, 0}, policy);
            if (suffix == "json") {
                next = read.document;
                return QStringList();
            }
            const auto &imported = read.document;
            replaceCoordinateStructure(next, imported);
            if (QStringList{"nw", "nwinp", "gjf", "com", "gau"}.contains(suffix)) {
                next.setCharge(imported.charge());
                next.setMultiplicity(imported.multiplicity());
            }
            if (suffix == "nw" || suffix == "nwinp") {
                auto settings = imported.data()["nwchem"].toObject();
                const auto current = next.data()["nwchem"].toObject();
                for (const auto *key : {"advanced", "extra_input", "extra_tasks"})
                    if (current.contains(key))
                        settings[key] = current[key];
                next.setDataEntry("nwchem", settings);
            }
            return read.notes;
        });
    addLoadTool(
        {.name = "cut_out_site",
         .title = "Cut out site",
         .description =
             "Cut out a site, such as the active site of a protein, as a cluster model for quantum "
             "chemistry: the center and the atoms within radius (angstrom, default 5) of it, whole residues "
             "(wholeResidues, default true) and water (water, default true) included; the rest is removed "
             "and each covalent bond so cut capped with a hydrogen along the bond. The center is ids (atom "
             "IDs of the current document) or residues, each matching the author chain ID (chain), number "
             "and "
             "residue name (code) given. fixCuts (default true) fixes the capped atoms. hydrogens (default "
             "true) adds hydrogens in the states of pH 7: Asp/Glu -1, Lys/Arg +1, charged chain ends, His "
             "protonated on the nitrogen not bound to a metal, ions and sulfate by their charge, bonds to "
             "metals made dative. pointCharges (default false) keeps the charged groups removed within "
             "chargeRadius (angstrom, default 15) as point charges and includes them in the NWChem input. "
             "With path, the structure is read from that file (with model, altloc and chains as open_file) "
             "and "
             "the site replaces the current structure, the total charge set to the site's and calculation "
             "settings kept, so that structures of more than 10,000 atoms can be cut; without path the "
             "current document is cut. Maximum file size: 8 MiB, also after decompressing. notes "
             "lists the atoms of the file that were not read, as in open_file.",
         .properties = {{"path", text},
                        {"model", QJsonObject{{"type", "integer"}, {"minimum", 1}}},
                        {"altloc", text},
                        {"chains", strings()},
                        {"ids", idsSchema()},
                        {"residues",
                         QJsonObject{
                             {"type", "array"},
                             {"minItems", 1},
                             {"items",
                              object({{"chain", text}, {"number", type("integer")}, {"code", text}}, {})}}},
                        {"radius", number(0, 30)},
                        {"wholeResidues", type("boolean")},
                        {"water", type("boolean")},
                        {"fixCuts", type("boolean")},
                        {"hydrogens", type("boolean")},
                        {"pointCharges", type("boolean")},
                        {"chargeRadius", number(0, 100)}}},
        [this](Document &next, const QJsonObject &args) {
            const auto path = args["path"].toString();
            Document source = next;
            QStringList notes;
            if (!path.isEmpty()) {
                if (args.contains("ids"))
                    fail("With path, give the center as residues: the file's atoms have no IDs yet.");
                MacromoleculeSelection selection;
                selection.model = args.contains("model") ? args["model"].toInt() : 1;
                selection.altloc = args["altloc"].toString();
                for (const auto &chain : args["chains"].toArray())
                    selection.chains << chain.toString();
                auto read = readBoundedStructureFile(path, {selection, -1, {}, {}, 0}, policy);
                source = std::move(read.document);
                notes = std::move(read.notes);
            }
            AtomIds center = args.contains("ids") ? source.resolveAtoms(idsFromJson(args["ids"])) : AtomIds();
            for (const auto &value : args["residues"].toArray()) {
                const auto selector = value.toObject();
                bool found = false;
                for (const auto &r : source.residues())
                    if ((!selector.contains("chain") ||
                         r.metadata["pdb_chain"].toString() == selector["chain"].toString()) &&
                        (!selector.contains("number") || r.number == selector["number"].toInt()) &&
                        (!selector.contains("code") || r.code == selector["code"].toString())) {
                        center += r.atoms.values();
                        found = true;
                    }
                if (selector.isEmpty() || !found)
                    fail("No residue matches " + QJsonDocument(selector).toJson(QJsonDocument::Compact) +
                         '.');
            }
            if (center.isEmpty())
                fail("Give the center as ids or residues.");
            const SiteOptions site{args.contains("radius") ? args["radius"].toDouble() : 5,
                                   args["wholeResidues"].toBool(true), args["water"].toBool(true)};
            const SiteCutOptions cut{args["fixCuts"].toBool(true), args["hydrogens"].toBool(true),
                                     args["pointCharges"].toBool(),
                                     args.contains("chargeRadius") ? args["chargeRadius"].toDouble() : 15};
            const auto kept = siteAtoms(source, center, site);
            if (path.isEmpty())
                cutOutNwchemSite(next, kept, cut);
            else
                replaceWithNwchemSite(next, source, kept, cut);
            return notes;
        });
    addTool({.name = "export_document",
             .title = "Export document",
             .description =
                 "Return the committed document as XYZ, MolForma project JSON, or validated NWChem input.",
             .properties = {{"format", choice({"xyz", "project", "nwchem"})}},
             .required = {"format"},
             .output = object({{"text", text}, {"format", text}, {"revision", text}},
                              {"text", "format", "revision"}),
             .meta = {{"anthropic/maxResultSizeChars", McpLargeResultChars}}},
            [this](const QJsonObject &args) -> QJsonObject {
                const auto d = document();
                const auto format = args["format"].toString();
                const QString out = format == "xyz" ? d.xyz()
                                    : format == "project"
                                        ? QString::fromUtf8(QJsonDocument(d.project()).toJson())
                                        : nwchemInput(d);
                return {{"text", out}, {"format", format}, {"revision", revision()}};
            });
    addTool({.name = "save_file",
             .title = "Save project",
             .description =
                 "Save the committed MolForma project (.molforma.json) locally. Refuse existing paths unless "
                 "overwrite is true; reject pending candidates. Does not mark GUI history clean.",
             .properties = {{"path", text}, {"overwrite", type("boolean")}, {"expectedRevision", text}},
             .required = {"path", "expectedRevision"},
             .readOnly = false,
             .output = object({{"path", text}, {"revision", text}}, {"path", "revision"})},
            [this](const QJsonObject &args) { return saveFile(args); });
}

QJsonObject McpServer::saveFile(const QJsonObject &args) {
    const auto d = document();
    if (candidate())
        fail("Confirm or cancel the candidate before saving.");
    const auto path = args["path"].toString();
    if (path.isEmpty())
        fail("path must not be empty.");
    policy.checkPath(path);
    const QFileInfo info(path);
    bool overwrite = args["overwrite"].toBool();
    if ((info.exists() || info.isSymLink()) && !overwrite) {
        if (args.contains("overwrite") || !elicitation())
            fail("File exists; explicitly set overwrite to replace it.");
        // Ask the user through the client, bound to this path and document revision.
        const QJsonObject bound{
            {"tool", "save_file"}, {"path", info.absoluteFilePath()}, {"revision", revision()}};
        const auto answer = incoming.inputResponses["overwrite"].toObject();
        if (openState() != bound || answer.isEmpty())
            throw InputRequired{
                {{"overwrite",
                  elicit(info.absoluteFilePath() + " already exists. Replace it with the current project?",
                         "overwrite",
                         {{"type", "boolean"}, {"title", "Replace the existing file"}, {"default", false}})}},
                sealState(bound)};
        if (answer["action"] != "accept" || !answer["content"].toObject()["overwrite"].toBool())
            fail("File exists and the user did not accept replacing it.");
        overwrite = true;
    }
    if (overwrite)
        saveProject(d, path);
    else {
        // NewOnly makes the no-overwrite promise atomic, including for symbolic links.
        validateDocument(d);
        QFile file(path);
        const auto bytes = QJsonDocument(d.project()).toJson();
        if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            fail(file.errorString());
        if (file.write(bytes) != bytes.size() || !file.flush()) {
            const auto message = file.errorString();
            file.remove();
            fail(message);
        }
    }
    return {{"path", info.absoluteFilePath()}, {"revision", revision()}};
}
} // namespace mf
