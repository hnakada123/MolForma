// SPDX-License-Identifier: GPL-2.0-or-later
#include "io/structure_io.h"
#include "mcp/json_schema.h"
#include "mcp/server.h"
#include "mcp/server_detail.h"
#include "nwchem/nwchem.h"
#include "nwchem/nwchem_advanced.h"
#include "nwchem/nwchem_execution.h"
#include <QDir>
#include <algorithm>

// NWChem calculation conditions, advanced/output options, NEB endpoint and execution settings tools.
namespace mf {
using namespace mcp_detail;
namespace {
bool isAbsoluteOrHomePath(const QString &value) {
    return QDir::isAbsolutePath(value) || value == "~" || value.startsWith("~/") || value.startsWith("~\\");
}
} // namespace

void McpServer::registerNwchemTools() {
    const auto text = type("string");

    addTool({.name = "get_nwchem",
             .title = "Read NWChem settings",
             .description =
                 "Read NWChem settings, defaults, allowed choice values and validation errors/warnings.",
             .output = object({{"settings", type("object")},
                               {"defaults", type("object")},
                               {"choices", type("object")},
                               {"errors", strings()},
                               {"warnings", strings()}},
                              {"settings", "defaults", "choices", "errors", "warnings"})},
            [this](const QJsonObject &) -> QJsonObject {
                const auto d = document();
                const auto validation = validateNwchem(d);
                QJsonObject choices; // Allowed values of each choice setting, as offered in the GUI.
                for (const auto &key : nwchemDefaults().keys()) {
                    QJsonArray values;
                    for (const auto &c : nwchemChoices(key))
                        values.append(QJsonObject{{"value", c.value}, {"label", c.label}});
                    if (!values.isEmpty())
                        choices[key] = values;
                }
                return {{"settings", nwchemSettings(d)},
                        {"defaults", nwchemDefaults()},
                        {"choices", choices},
                        {"charge", d.charge()},
                        {"multiplicity", d.multiplicity()},
                        {"errors", QJsonArray::fromStringList(validation.errors)},
                        {"warnings", QJsonArray::fromStringList(validation.warnings)}};
            });
    addTool({.name = "get_advanced",
             .title = "Read advanced settings",
             .description = "Read all advanced/output options, their types, applicability and stored values.",
             .output =
                 object({{"settings", type("object")}, {"options", type("array")}}, {"settings", "options"})},
            [this](const QJsonObject &) -> QJsonObject {
                const auto d = document();
                QJsonArray options;
                for (const auto &o : nwchemAdvancedOptions()) {
                    QJsonArray choices;
                    for (const auto &c : o.choices)
                        choices.append(QJsonObject{{"value", c.value}, {"label", c.label}});
                    const QStringList kinds{"real", "integer",      "choice",   "flag",
                                            "path", "temperatures", "grid_axis"};
                    options.append(QJsonObject{{"key", o.key},
                                               {"group", o.group},
                                               {"label", o.label},
                                               {"help", o.help},
                                               {"type", kinds[int(o.kind)]},
                                               {"minimum", o.minimum},
                                               {"maximum", o.maximum},
                                               {"choices", choices},
                                               {"default", o.defaultText},
                                               {"applicable", nwchemAdvancedApplies(o, d)}});
                }
                return {{"settings", nwchemAdvanced(d)}, {"options", options}};
            });
    addEditTool(
        {.name = "set_advanced",
         .title = "Set advanced settings",
         .description = "Merge typed advanced/output settings. A null value resets that option.",
         .properties = {{"settings", type("object")}},
         .required = {"settings"}},
        [this](Document &next, const QJsonObject &args) {
            const auto settings = args["settings"].toObject();
            const auto before = validateNwchem(next);
            const auto base = baseDirectory();
            for (auto it = settings.begin(); it != settings.end(); ++it) {
                const auto &options = nwchemAdvancedOptions();
                const auto o =
                    std::find_if(options.cbegin(), options.cend(),
                                 [&](const AdvancedOption &option) { return option.key == it.key(); });
                if (o == options.cend())
                    fail("Unknown advanced setting: " + it.key());
                if (!it.value().isNull()) {
                    const auto error = nwchemAdvancedError(*o, it.value());
                    if (!error.isEmpty())
                        fail(error);
                    if (o->kind == AdvancedKind::Path && isAbsoluteOrHomePath(it.value().toString()))
                        policy.checkPath(it.value().toString(), base);
                }
                setNwchemAdvanced(next, it.key(),
                                  it.value().isNull() ? QJsonValue(QJsonValue::Undefined) : it.value());
            }
            failOnAddedErrors(before, validateNwchem(next));
        });
    addTool({.name = "get_execution",
             .title = "Read execution settings",
             .description = "Read launch settings and local validation. Never starts a process.",
             .output = object({{"settings", type("object")},
                               {"defaults", type("object")},
                               {"errors", strings()},
                               {"warnings", strings()}},
                              {"settings", "defaults", "errors", "warnings"})},
            [this](const QJsonObject &) -> QJsonObject {
                const auto d = document();
                const auto report = validateExecution(d, baseDirectory());
                return {{"settings", executionSettings(d)},
                        {"defaults", executionDefaults()},
                        {"errors", QJsonArray::fromStringList(report.errors)},
                        {"warnings", QJsonArray::fromStringList(report.warnings)},
                        {"policy", policy.toJson()}};
            });
    addEditTool(
        {.name = "set_execution",
         .title = "Set execution settings",
         .description =
             policy.allowExecutionSettings
                 ? "Merge launch settings, including the executable, launcher and environment overrides. "
                   "Does not run."
                 : "Merge launch settings. The executable, launcher and environment overrides are set by the "
                   "user in MolForma and cannot be changed over MCP. Does not run.",
         .properties = {{"settings", type("object")}},
         .required = {"settings"},
         .meta = policy.allowExecutionSettings ? QJsonObject{{"anthropic/requiresUserInteraction", true}}
                                               : QJsonObject{}},
        [this](Document &next, const QJsonObject &args) {
            const auto settings = args["settings"].toObject();
            const auto current = executionSettings(next);
            const auto base = baseDirectory();
            const auto before = validateExecution(next, base, false);
            for (auto it = settings.begin(); it != settings.end(); ++it) {
                if (!executionDefaults().contains(it.key()))
                    fail("Unknown execution setting: " + it.key());
                if (!policy.allowExecutionSettings && isProtectedExecutionKey(it.key()) &&
                    it.value() != current[it.key()])
                    fail(it.key() +
                         " is chosen by the user in MolForma's execution panel and cannot be changed "
                         "over MCP. Start the server with --mcp-allow-execution-settings to permit it.");
                if ((it.key() == "job_root" || it.key() == "reference_directory") &&
                    !it.value().toString().isEmpty())
                    policy.checkPath(it.value().toString(), base);
                setExecutionSetting(next, it.key(), it.value());
            }
            failOnAddedErrors(before, validateExecution(next, base, false));
        });
    addEditTool(
        {.name = "set_nwchem",
         .title = "Set NWChem settings",
         .description = "Merge NWChem settings and optional charge/multiplicity. Unknown keys or invalid "
                        "calculation conditions are rejected.",
         .properties = {{"settings", type("object")},
                        {"charge", type("integer")},
                        {"multiplicity", type("integer")}},
         .required = {"settings"}},
        [this](Document &next, const QJsonObject &args) {
            const auto settings = nwchemSettings(next), defaults = nwchemDefaults();
            const auto before = validateNwchem(next);
            const auto requested = args["settings"].toObject();
            for (auto it = requested.begin(); it != requested.end(); ++it) {
                if (!defaults.contains(it.key()) || defaults[it.key()].type() != it.value().type())
                    fail("Unknown NWChem setting or incorrect type: " + it.key());
                // A restart names a job folder to copy from: prepared from the history, never set here.
                if (it.key() == "restart" && !it.value().toObject().isEmpty() &&
                    it.value() != settings[it.key()])
                    fail("restart is prepared from a saved job, not set directly; {} releases it.");
                if (!policy.allowExecutionSettings && isProtectedNwchemKey(it.key()) &&
                    it.value() != settings[it.key()])
                    fail(it.key() +
                         " is additional NWChem input that MolForma does not check; only the user can "
                         "change it in the calculation tab. Start the server with "
                         "--mcp-allow-execution-settings to permit it.");
                setNwchemSetting(next, it.key(), it.value());
            }
            for (const auto &key : {"charge", "multiplicity"})
                if (args.contains(key))
                    setNwchemSetting(next, key, args[key]);
            failOnAddedErrors(before, validateNwchem(next));
        });
    addEditTool(
        {.name = "set_neb_end",
         .title = "Set the end of an NEB path",
         .description =
             "Set the end structure of an NEB calculation (and the task to neb) from XYZ text (xyz) or a "
             "local structure file or NWChem log (path; its last structure, multi-frame XYZ: the last "
             "frame). The structure needs the document's atoms in the same order; superpose (default true) "
             "fits it onto the current structure. The end is kept by atom ID in settings.neb_end.",
         .properties = {{"xyz", text}, {"path", text}, {"superpose", type("boolean")}},
         .required = {}},
        [this](Document &next, const QJsonObject &args) {
            const auto before = validateNwchem(next);
            Document end;
            if (args.contains("xyz") == args.contains("path"))
                fail("Give either xyz or path.");
            if (args.contains("xyz"))
                end = Document::fromXyz(args["xyz"].toString());
            else {
                const auto path = args["path"].toString();
                policy.checkPath(path);
                end = nebEndFromFile(path);
            }
            setNwchemSetting(next, "neb_end", nwchemNebEndSetting(next, end, args["superpose"].toBool(true)));
            setNwchemSetting(next, "task", "neb");
            failOnAddedErrors(before, validateNwchem(next));
        });
}
} // namespace mf
