// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/mcp_gui.h"
#include "foundation/error.h"
#include "mcp/json_schema.h"
#include "mcp/tools.h"
#include "nwchem/nwchem_execution.h"
#include "ui/execution_panel.h"
#include "ui/history_panel.h"
#include "ui/main_window.h"
#include "ui/mcp_ui_driver.h"
#include "ui/mcp_ui_guard.h"
#include "ui/results_panel.h"
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QMap>
#include <QStatusBar>

namespace mf {
using namespace mcp_detail;

McpGui::McpGui(MainWindow &w, McpPolicy rules)
    : QObject(nullptr), window(w), policy(std::move(rules)), registry(nullptr),
      queue(
          w, registry, policy,
          McpCommandCallbacks{
              .revision = [this] { return window.revision(); },
              .state = [this] { return state(); },
              .runInRemoteScope =
                  [this](const std::function<void()> &fn) {
                      auto scope = window.remoteScope();
                      fn();
                  },
              .execute = [this](const QString &name, const QJsonObject &args) { return execute(name, args); },
              .isBusy =
                  [this](McpWorkKind kind) {
                      switch (kind) {
                      case McpWorkKind::Chemistry:
                          return window.chemistryRunning();
                      case McpWorkKind::Calculation:
                          return window.runSession().run().active();
                      case McpWorkKind::Results:
                          return window.resultsPanel()->loading();
                      case McpWorkKind::History:
                          return window.historyPanel()->scanning();
                      case McpWorkKind::None:
                          return false;
                      }
                      return false;
                  },
              .cancelWork =
                  [this](McpWorkKind kind) {
                      switch (kind) {
                      case McpWorkKind::Chemistry:
                          if (!window.chemistryRunning())
                              return false;
                          window.cancelWorker();
                          return true;
                      case McpWorkKind::Calculation:
                          if (!window.executionPanel()->running())
                              return false;
                          window.executionPanel()->stopCalculation();
                          return true;
                      case McpWorkKind::Results:
                          if (!window.resultsPanel()->loading())
                              return false;
                          window.resultsPanel()->cancelLoad();
                          return true;
                      case McpWorkKind::History:
                          if (!window.historyPanel()->scanning())
                              return false;
                          window.historyPanel()->cancelScan();
                          return true;
                      case McpWorkKind::None:
                          return false;
                      }
                      return false;
                  },
          },
          nullptr),
      lastCalculationActive(w.runSession().run().active()) {
    window.setAccessPolicy(&policy);
    connect(&window, &MainWindow::chemistryError, &queue, &McpCommandQueue::notifyChemistryFailed);
    connect(&window.runSession().run(), &NwchemRun::changed, &queue, [this] {
        const bool active = window.runSession().run().active();
        if (active && !lastCalculationActive)
            queue.notifyExternalWorkStarted(McpWorkKind::Calculation);
        lastCalculationActive = active;
    });
}

McpGui::~McpGui() {
    window.setAccessPolicy(nullptr);
}

void McpGui::closeActiveModals() {
    queue.closeActiveModals();
}

McpEditor McpGui::editor() {
    McpEditor e;
    e.document = [this] { return window.document(); };
    e.candidate = [this]() -> std::optional<Document> { return window.candidate(); };
    e.revision = [this] { return window.revision(); };
    e.edit = [this](const QString &name, const auto &operation, bool preview) {
        if (QApplication::activeModalWidget())
            fail("Handle the active modal dialog before editing the document.");
        auto scope = window.remoteScope();
        window.edit(name, operation, preview);
        // Like the GUI's edits: the view follows only when part of the molecule left the picture
        // (an opened project, added fragments).
        window.canvas()->keepInView();
    };
    e.history = [this](const QString &action) {
        if (QApplication::activeModalWidget())
            fail("Handle the active modal dialog before changing editing history.");
        auto scope = window.remoteScope();
        window.remoteHistory(action);
        window.canvas()->keepInView();
    };
    e.additionalTools = [this] { return tools(); };
    e.callAdditionalTool = [this](const QString &name, const QJsonObject &args) { return call(name, args); };
    e.baseDirectory = [this] { return window.executionPanel()->baseDirectory(); };
    e.taskWork = [](const QString &, const QJsonObject &result) {
        return result["state"] == "queued" ? result["commandId"].toString() : QString();
    };
    e.taskState = [this](const QString &commandId) { return queue.task(commandId); };
    e.cancelTask = [this](const QString &commandId) { return queue.cancel(commandId); };
    e.additionalResources = [] { return runtimeResources(); };
    e.readResource = [this](const QString &uri) {
        return runtimeResource(uri, state(), window.resultsPanel()->result(),
                               window.runSession().run().plan());
    };
    e.pendingPrompt = [this] { return queue.prompt(); };
    e.answerPrompt = [this](const QString &key, const QString &choice) { queue.answer(key, choice); };
    return e;
}

QJsonArray McpGui::tools() const {
    QJsonArray result;
    const auto cmdSchema = mcpCommandSchema();
    auto add = [&](const QString &name, const QString &title, const QString &description,
                   QJsonObject properties = {}, QJsonArray required = {}, bool mutation = false,
                   bool readOnly = true, QJsonObject output = {}) {
        if (output.isEmpty() && (mutation || name == "get_ui_command"))
            output = cmdSchema;
        result.append(McpToolSpec{.name = name,
                                  .title = title,
                                  .description = description,
                                  .properties = std::move(properties),
                                  .required = std::move(required),
                                  .mutation = mutation,
                                  .readOnly = readOnly,
                                  .output = std::move(output)}
                          .definition());
    };
    const auto target = type("string"), boolean = type("boolean"), number = type("number");
    const auto value = QJsonObject{{"type", QJsonArray{"string", "number", "boolean"}}};
    const auto rows = array(integer(0, 1000000), 10000);
    add("get_app_state", "Read application state",
        "Read GUI selection, candidate, chemistry worker, calculation, viewer and history status.", {}, {},
        false, true,
        QJsonObject{{"type", "object"},
                    {"required", QJsonArray{"selection", "candidate", "chemistryRunning", "calculation",
                                            "results", "history"}}});
    add("get_ui", "List GUI controls",
        "Discover native widgets/actions including dialogs. Targets are returned opaque IDs or unique "
        "objectName. Paginate with offset/limit; includeHidden exposes controls on other tabs.",
        {{"includeHidden", boolean},
         {"offset", integer(0, 100000)},
         {"limit", integer(1, 2000)},
         {"query", type("string")}},
        {}, false, true, getUiOutputSchema());
    add("get_ui_item", "Read GUI control",
        "Read a control's text, choices or table/tree rows. offset/limit page text characters or model rows. "
        "parentRows addresses a tree parent. For the 3D views (moleculeView, resultsView) rows are atoms "
        "with their widget x/y for ui_input clicks, plus coordination-site and terminus markers. Does not "
        "change selection.",
        {{"target", target},
         {"offset", integer(0, 10000000)},
         {"limit", integer(1, 65536)},
         {"parentRows", rows}},
        {"target"}, false, true, getUiItemOutputSchema());
    add("get_ui_command", "Poll GUI command",
        "Poll a GUI command: queued/running/done/failed. A running command may be waiting for a modal "
        "dialog; inspect get_ui and answer explicitly. Background workers are polled with get_app_state.",
        {{"commandId", type("string")}}, {"commandId"});
    add("ui_activate", "Activate GUI control",
        "Activate a native button, menu action or shortcut. Returns immediately with commandId, including "
        "when a dialog opens. Disabled controls are rejected.",
        {{"target", target}}, {"target"}, true);
    add("ui_set_value", "Set GUI value",
        "Set a native text, numeric, slider or checkable control. Text edits commit by default; commit=false "
        "leaves an edit pending. Uses the same GUI signals and validation.",
        {{"target", target}, {"value", value}, {"commit", boolean}}, {"target", "value"}, true);
    add("ui_select", "Select in GUI",
        "Select tabs, combo entries, list/table/tree rows (zero-based). rows supports multiple selection; "
        "parentRows addresses tree children. expand optionally expands a tree row.",
        {{"target", target},
         {"index", integer(0, 1000000)},
         {"rows", rows},
         {"column", integer(0, 10000)},
         {"parentRows", rows},
         {"expand", boolean}},
        {"target"}, true);
    add("ui_edit_cell", "Edit GUI cell",
        "Edit an editable model/table cell or its check state. Coordinates and environment tables use their "
        "normal validation and Undo.",
        {{"target", target},
         {"row", integer(0, 1000000)},
         {"column", integer(0, 10000)},
         {"value", value},
         {"parentRows", rows}},
        {"target", "row", "column", "value"}, true);
    add("ui_input", "Send GUI input",
        "Send native Qt click/double_click/context/drag/wheel/key/drop_template input inside one widget. "
        "Coordinates are local pixels. key uses PortableText such as Return or Ctrl+A; text enters text. No "
        "OS automation is used.",
        {{"target", target},
         {"action", choice({"click", "double_click", "context", "drag", "wheel", "key", "drop_template"})},
         {"x", number},
         {"y", number},
         {"endX", number},
         {"endY", number},
         {"delta", integer(-12000, 12000)},
         {"button", choice({"left", "right", "middle"})},
         {"modifiers", array(choice({"shift", "ctrl", "alt", "meta"}), 4)},
         {"key", type("string")},
         {"text", type("string")},
         {"templateId", type("string")}},
        {"target", "action"}, true);
    add("ui_file_dialog", "Answer file dialog",
        "Choose a path/filter and accept or cancel a MolForma QFileDialog. Existing-file replacement still "
        "uses the GUI confirmation dialog; inspect get_ui. GUI MCP uses non-native dialogs.",
        {{"target", target}, {"path", type("string")}, {"filter", type("string")}, {"accept", boolean}},
        {"target", "accept"}, true);
    add("capture_screenshot", "Capture screenshot",
        "Return a PNG image of a native MolForma widget/window (including VTK). Optionally save to path; "
        "overwrite is opt-in. Does not capture other applications.",
        {{"target", target},
         {"path", type("string")},
         {"overwrite", boolean},
         {"maxWidth", integer(64, 4096)}},
        {}, false, false, captureScreenshotOutputSchema());
    add("set_selection", "Select atoms",
        "Select editor atoms by stable IDs, without changing geometry. Empty ids clears selection.",
        {{"ids", array(type("string"))}}, {"ids"}, true);
    add("chemistry", "SMILES and refinement",
        "Start cancellable SMILES/refine/regenerate/conformer-search work, or cancel it. smiles replaces the "
        "structure; fragment adds the SMILES molecule 3 Å beside the current one. moving limits refinement "
        "to specified stable atom IDs. conformers searches rotamers with the force field and proposes the "
        "lowest-energy one. xtb optimizes with GFN-xTB (metals and coordination compounds too) through the "
        "xtb program the user set in Preferences (MCP cannot choose it), with the document's charge and "
        "multiplicity; xtbMethod gfn2 (default)/gfn1/gfnff, xtbLevel crude/loose/normal (default)/tight, "
        "xtbSolvent an ALPB solvent (default gas phase), moving the atoms that move (others fixed). Inspect "
        "candidate after completion; confirm with history.",
        {{"action", choice({"smiles", "fragment", "refine", "regenerate", "conformers", "xtb", "cancel"})},
         {"smiles", type("string")},
         {"moving", array(type("string"))},
         {"xtbMethod", choice({"gfn2", "gfn1", "gfnff"})},
         {"xtbLevel", choice({"crude", "loose", "normal", "tight"})},
         {"xtbSolvent", type("string")}},
        {"action"}, true);
    result.append(
        calculationTool(
            "Start/stop NWChem or save an immutable input bundle using the GUI execution settings. No shell "
            "command is accepted; the executable, launcher and environment are those the user set in "
            "MolForma. enqueue with chainFrom starts from the structure of an earlier queue entry. "
            "Poll get_app_state; exit zero alone does not establish convergence.",
            cmdSchema, policy.allowExecutionSettings)
            .definition());
    result.append(resultsTool().definition());
    result.append(resultsActionTool(true, cmdSchema).definition());
    add("history_action", "Manage calculation history",
        "Scan/select/reuse/open/repair/trash saved calculations, cancel a scan, or export history CSV. "
        "Repair marks a record left running on this computer, whose process has ended, as interrupted. "
        "continue prepares a new document that restarts the selected unfinished job from its NWChem "
        "database (structure and orbitals as they were left); restart_hessian a transition-state search "
        "with the Hessian of the selected frequency job; reuse_hessian frequencies and thermochemistry "
        "again from that Hessian (other temperatures or isotopes); reuse_orbitals a calculation that "
        "starts from the selected job's molecular orbitals. import registers a calculation run outside "
        "MolForma (path: NWChem's output or its folder); register completes the selected job that was "
        "saved without running, from the output.out copied back into its folder. Reuse, the four "
        "preparations and trash retain the normal GUI confirmation dialogs. Poll get_app_state and get_ui.",
        {{"action",
          choice({"scan", "cancel", "select", "reuse", "open_results", "repair", "trash", "save_csv",
                  "continue", "restart_hessian", "reuse_hessian", "reuse_orbitals", "import", "register"})},
         {"path", type("string")},
         {"overwrite", boolean}},
        {"action"}, true);
    return result;
}

QJsonObject McpGui::state() const {
    const auto &run = window.runSession().run();
    const auto *r = window.resultsPanel();
    const auto viewer = r->viewerState();
    return {{"selection", idsToJson(window.displayDocument().externalIds(window.selection()))},
            {"candidate", window.hasCandidate()},
            {"modified", window.modified()},
            {"projectPath", window.projectPath()},
            {"tab", window.currentPanelIndex()},
            {"chemistryRunning", window.chemistryRunning()},
            {"status", window.statusBar()->currentMessage()},
            {"calculation",
             calculationJson(run, window.executionPanel()->savedDirectory(), &window.runSession().queue())},
            {"results",
             QJsonObject{{"loading", r->loading()},
                         {"source", r->result().source},
                         {"pendingPath", viewer.pendingPath},
                         {"message", r->message()},
                         {"playing", viewer.animation != ResultAnimation::None},
                         {"animation", viewer.animation != ResultAnimation::None
                                           ? (viewer.animation == ResultAnimation::Frames ? "frames" : "mode")
                                           : "none"},
                         {"frame", viewer.frame},
                         {"mode", viewer.mode},
                         {"amplitude", viewer.amplitude}}},
            {"history", QJsonObject{{"scanning", window.historyPanel()->scanning()},
                                    {"root", window.historyPanel()->rootDirectory()},
                                    {"count", window.historyPanel()->entryCount()},
                                    {"selected", window.historyPanel()->selectedDirectory()},
                                    {"message", window.historyPanel()->message()}}}};
}

QJsonObject McpGui::results(const QJsonObject &args) const {
    return resultsJson(window.resultsPanel()->result(), args, state()["results"].toObject());
}

QJsonObject McpGui::call(const QString &name, const QJsonObject &args) {
    checkGuiToolPaths(name, args, policy);
    // Hidden tabs must show the current document before their widgets are read. The state and results
    // calls read none, and the actions refresh them in execute.
    if (name == "get_ui" || name == "get_ui_item" || name == "capture_screenshot")
        window.refreshStalePanels();
    if (name == "get_app_state")
        return state();
    if (name == "get_results")
        return results(args);
    if (name == "get_ui_command")
        return queue.command(args["commandId"].toString());
    if (name == "get_ui")
        return getUiResponse(registry, window, args, policy);
    if (name == "get_ui_item")
        return getUiItemResponse(registry, window, args, policy);
    if (name == "capture_screenshot")
        return captureScreenshotResponse(registry, window, args);
    return queue.enqueue(name, args);
}

QJsonObject McpGui::execute(const QString &name, const QJsonObject &args) {
    window.refreshStalePanels();
    auto *modal = QApplication::activeModalWidget();
    QObject *object =
        args.contains("target") ? registry.resolve(window, args["target"].toString(), true) : nullptr;
    auto *widget = qobject_cast<QWidget *>(object);
    if (modal && (!object || !belongsTo(object, modal)))
        fail("A modal dialog is open. Handle it with get_ui/ui_* before changing the main window.");
    if (const auto reason = object ? blockedReason(object, name, policy) : QString(); !reason.isEmpty())
        fail(reason);
    if (widget && !widget->isEnabled())
        fail("This control is disabled.");
    if (executeUiAction(window, object, name, args, policy))
        return state();
    if (name == "set_selection") {
        window.setSelection(window.displayDocument().resolveAtoms(idsFromJson(args["ids"])));
    } else if (name == "chemistry") {
        const auto action = args["action"].toString();
        if (action == "cancel")
            window.cancelWorker();
        else {
            const auto moving = window.document().resolveAtoms(idsFromJson(args["moving"]));
            if ((action == "smiles" || action == "fragment") && args["smiles"].toString().trimmed().isEmpty())
                fail("Specify SMILES.");
            if (action == "xtb") {
                XtbOptions options;
                options.method = args["xtbMethod"].toString("gfn2");
                options.level = args["xtbLevel"].toString("normal");
                options.solvent = args["xtbSolvent"].toString();
                options.moving = moving;
                window.runXtb(options);
            } else
                window.runWorker(action, args["smiles"].toString(), moving);
        }
    } else if (name == "calculation") {
        const auto action = args["action"].toString();
        if (calculationQueueAction(window.runSession().queue(), args)) {
            // Queue changes are synchronous; its runs are followed through get_app_state.
        } else if (action == "enqueue" && args.contains("chainFrom")) {
            const auto chain = parseChainArgs(args);
            window.executionPanel()->enqueueChain(chain.from, chain.structure, chain.steps,
                                                  chain.endFrequencies);
        } else if (action == "enqueue")
            window.executionPanel()->enqueueCalculation();
        else if (action == "start")
            window.executionPanel()->startCalculation();
        else if (action == "stop")
            window.executionPanel()->stopCalculation();
        else
            window.executionPanel()->saveBundle();
    } else if (name == "results_action") {
        auto *p = window.resultsPanel();
        const auto action = args["action"].toString();
        if (action == "open_file" || action == "open_directory") {
            const auto path = args["path"].toString();
            if (path.isEmpty())
                fail("Specify path.");
            window.showPanel(p);
            const auto resolved = absolutePath(path, QDir::currentPath());
            if (action == "open_file")
                p->openFile(resolved);
            else
                p->openDirectory(resolved);
        } else if (action == "combine_cubes") {
            const auto output = args["path"].toString();
            if (output.isEmpty())
                fail("Specify path: the CUBE file to write.");
            const auto resolved = absolutePath(output, QDir::currentPath());
            const auto terms = cubeTerms(args["terms"]);
            const QFileInfo info(resolved);
            if ((info.exists() || info.isSymLink()) && !args["overwrite"].toBool())
                fail("The file exists: " + output + ". Pass overwrite to replace it.");
            window.showPanel(p);
            p->combineCubes(terms, resolved); // Checks each file against --mcp-allow-dir.
        } else if (action == "cancel")
            p->cancelLoad();
        else if (action == "stop")
            p->stopAnimation();
        else {
            if (p->loading())
                fail("Wait for the current result load or cancel it.");
            if (action == "reload")
                p->reloadResult();
            else if (action == "select_frame")
                p->selectFrame(args["index"].toInt(-1));
            else if (action == "select_mode" || action == "play_mode") {
                std::optional<double> amplitude;
                if (args.contains("amplitude"))
                    amplitude = args["amplitude"].toDouble();
                p->selectMode(args["index"].toInt(p->viewerState().mode), amplitude, action == "play_mode");
            } else if (action == "select_orbital")
                p->selectOrbital(args["index"].toInt(-1));
            else if (action == "play_frames")
                p->playTrajectory();
            else if (action == "apply_structure")
                p->applyStructure();
            else if (action == "save_xyz")
                writeGuiOutput(args["path"].toString(), p->displayedGeometry().xyz().toUtf8(),
                               args["overwrite"].toBool());
        }
    } else if (name == "history_action") {
        auto *p = window.historyPanel();
        const auto action = args["action"].toString();
        if (action == "scan") {
            const auto path = args["path"].toString();
            if (path.isEmpty())
                fail("Specify history root path.");
            p->setRoot(absolutePath(path, QDir::currentPath()));
        } else if (action == "cancel")
            p->cancelScan();
        else if (action == "select") {
            const auto path = absolutePath(args["path"].toString(), QDir::currentPath());
            if (p->scanning())
                fail("Wait for the history scan.");
            if (!p->containsDirectory(path))
                fail("Directory is not in the current history.");
            p->selectDirectory(path);
        } else if (action == "save_csv") {
            writeGuiOutput(args["path"].toString(), historyCsv(p->visibleEntries()).toUtf8(),
                           args["overwrite"].toBool());
        } else if (action == "import") {
            const auto path = args["path"].toString();
            if (path.isEmpty())
                fail("Specify the path of NWChem's output or of its folder.");
            p->importRun(absolutePath(path, QDir::currentPath()));
        } else {
            if (p->selectedDirectory().isEmpty())
                fail("Select a history entry first.");
            policy.checkPath(p->selectedDirectory());
            if (action == "reuse")
                p->reuseSelected();
            else if (action == "open_results")
                p->openResult();
            else if (action == "repair")
                p->repairSelected();
            else if (action == "trash")
                p->trashSelected();
            else if (action == "register")
                p->importRun();
            else {
                static const QMap<QString, QString> modes{{"continue", "continue"},
                                                          {"restart_hessian", "hessian"},
                                                          {"reuse_hessian", "reuse"},
                                                          {"reuse_orbitals", "orbitals"}};
                if (!modes.contains(action))
                    fail("Unknown history action.");
                p->restartSelected(modes[action]);
            }
        }
    } else
        fail("Unknown GUI operation.");
    return state();
}
} // namespace mf
