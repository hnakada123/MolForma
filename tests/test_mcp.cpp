// SPDX-License-Identifier: GPL-2.0-or-later
#include "editing/coordination.h"
#include "editing/library.h"
#include "editing/peptide.h"
#include "foundation/files.h"
#include "io/document_storage.h"
#include "mcp/execution_trust.h"
#include "mcp/headless.h"
#include "mcp/server.h"
#include "mcp/stdio_transport.h"
#include "mcp/tools.h"
#include "mcp_support.h"
#include "model/geometry.h"
#include "model/settings.h"
#include "nwchem/nwchem.h"
#include "nwchem/nwchem_execution.h"
#include "results/results.h"
#include "ui/history_panel.h"
#include "ui/main_window.h"
#include "ui/mcp_gui.h"
#include <QApplication>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QImage>
#include <QJsonDocument>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QtTest>
using namespace mf;
namespace {
QString resourceText(McpServer &server, const QString &uri) {
    return server.receive(message("resources/read", {{"uri", uri}}))["result"]
        .toObject()["contents"]
        .toArray()[0]
        .toObject()["text"]
        .toString();
}
const char *SyntheticModes =
    "[Molden Format]\n[Atoms] AU\nH 1 1 0 0 0\nH 2 1 0 0 1.4\n"
    "[GTO]\n1 0\ns 1 1.0\n1.0 1.0\n"
    "[MO]\nSym= A1\nEne= -0.5\nSpin= Alpha\nOccup= 2.0\n1 1.0\n"
    "[FREQ]\n-100\n1500\n[FR-COORD]\nH 0 0 0\nH 0 0 1.4\n"
    "[FR-NORM-COORD]\nvibration 1\n0 0 .5\n0 0 -.5\nvibration 2\n0 0 .1\n0 0 -.1\n[INT]\n10\n20\n";
QJsonObject readReply(QProcess &process) {
    QElapsedTimer timer;
    timer.start();
    while (!process.canReadLine() && timer.elapsed() < 15000)
        if (!process.waitForReadyRead(1000) && process.state() == QProcess::NotRunning)
            break;
    return QJsonDocument::fromJson(process.readLine()).object();
}
void startProcess(QProcess &process, const QString &mode) {
    static QTemporaryDir config; // Never read the user's saved MolForma preferences.
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("XDG_CONFIG_HOME", config.path());
    env.insert("XDG_DATA_HOME", config.path()); // Autosave copies of --mcp-gui sessions.
    env.remove("DISPLAY");
    env.remove("WAYLAND_DISPLAY");
    env.insert("QT_QPA_PLATFORM", mode == "--mcp" ? "nonexistent-platform-plugin" : "offscreen");
    env.insert("MOLFORMA_RENDERER", "painter");
    env.insert("MOLFORMA_LANGUAGE", "ja"); // The messages checked here are Japanese.
    process.setProcessEnvironment(env);
    process.start(QCoreApplication::applicationDirPath() + "/molforma", {mode});
}
QJsonObject processCall(QProcess &process, const QString &tool, QJsonObject args = {}, bool mutate = false) {
    process.write(message("tools/call", {{"name", "list_documents"}, {"arguments", QJsonObject{}}}) + '\n');
    const auto docs = data(readReply(process))["documents"].toArray();
    if (docs.isEmpty())
        return {{"error", "missing document"}};
    const auto doc = docs[0].toObject();
    args["documentId"] = doc["documentId"];
    if (mutate)
        args["expectedRevision"] = doc["revision"];
    process.write(message("tools/call", {{"name", tool}, {"arguments", args}}) + '\n');
    return readReply(process);
}
QJsonObject processCommand(QProcess &process, const QString &tool, QJsonObject args) {
    const auto reply = processCall(process, tool, args, true);
    if (failed(reply))
        return {{"state", "failed"}, {"response", reply}};
    const QJsonValue id = data(reply)["commandId"];
    QElapsedTimer timer;
    timer.start();
    QJsonObject state;
    do {
        state = data(processCall(process, "get_ui_command", {{"commandId", id}}));
        if (state["state"] == "done" || state["state"] == "failed")
            return state;
        QTest::qWait(10);
    } while (timer.elapsed() < 10000);
    return state;
}
} // namespace

class McpTest : public QObject {
    Q_OBJECT
    QTemporaryDir settingsHome;
  private slots:
    void initTestCase() {
        QVERIFY(settingsHome.isValid());
        qputenv("XDG_CONFIG_HOME", settingsHome.path().toUtf8());
        qputenv("XDG_DATA_HOME", settingsHome.path().toUtf8());
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsHome.path());
        QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                           settingsHome.path()); // MolForma uses NativeFormat.
    }
    void nativeGuiControlsAndStaleCommands() {
        MainWindow w;
        Document water;
        placeTemplate(water, findTemplate("skeleton:water"), Vec::Zero());
        w.loadDocument(water);
        w.setSelection({w.document().atomAt(0).id, w.document().atomAt(1).id}); // Enables the dimension.
        w.show();
        McpGui gui(w);
        McpServer s(gui.editor());
        auto response =
            data(call(s, "get_ui", scoped(s, {{"query", "dimensionValue"}, {"includeHidden", true}})));
        QCOMPARE(response["items"].toArray().size(), 1);
        const QJsonValue target = response["items"].toArray()[0].toObject()["target"];
        auto command = data(change(s, "ui_set_value", {{"target", target}, {"value", 2.15}}));
        const auto get = [&] {
            return data(call(s, "get_ui_command", scoped(s, {{"commandId", command["commandId"]}})));
        };
        QTRY_COMPARE(get()["state"].toString(), "done");
        QCOMPARE(w.findChild<QDoubleSpinBox *>("dimensionValue")->value(), 2.15);
        command = data(change(s, "ui_set_value", {{"target", target}, {"value", 1e8}}));
        QTRY_COMPARE(get()["state"].toString(), "failed");
        QCOMPARE(w.findChild<QDoubleSpinBox *>("dimensionValue")->value(), 2.15);
        command = data(change(s, "ui_set_value", {{"target", target}, {"value", 3.0}}));
        w.edit("Concurrent GUI edit", [](Document &d) { d.setCharge(-1); });
        QTRY_COMPARE(get()["state"].toString(), "failed");
        QVERIFY(get()["error"].toString().contains("Document changed"));
        auto *temporary = new QPushButton("temporary", &w);
        temporary->setObjectName("temporaryControl");
        command = data(change(s, "ui_activate", {{"target", "temporaryControl"}}));
        delete temporary;
        QTRY_COMPARE(get()["state"].toString(), "failed");
        command = data(change(s, "ui_select", {{"target", "workspaceTabs"}, {"index", 4}}));
        QTRY_COMPARE(get()["state"].toString(), "done");
        QCOMPARE(w.findChild<QTabWidget *>("workspaceTabs")->currentIndex(), 4);
        const auto original = w.document().project();
        command = data(change(s, "ui_set_value", {{"target", "editorYaw"}, {"value", 55}})); // View only.
        QTRY_COMPARE(get()["state"].toString(), "done");
        QCOMPARE(w.document().project(), original);
        QVERIFY(failed(change(s, "ui_select", {{"target", "workspaceTabs"}, {"index", -1}})));
        command = data(change(s, "ui_select", {{"target", "coordinateUnits"}, {"index", 0}}));
        QTRY_COMPARE(get()["state"].toString(), "done");
        command = data(change(s, "ui_edit_cell",
                              {{"target", "coordinateTable"}, {"row", 1}, {"column", 1}, {"value", "2.15"}}));
        QTRY_VERIFY2(get()["state"] == "done", qPrintable(QString::fromUtf8(QJsonDocument(get()).toJson())));
        QCOMPARE(w.document().atomAt(1).position.x(), 2.15);
        QVERIFY(!failed(change(s, "history", {{"action", "undo"}})));
        QCOMPARE(w.document().project(), original);
        const auto atom1Ext = w.document().externalId(w.document().atomAt(1).id);
        command = data(change(s, "set_selection", {{"ids", QJsonArray{atom1Ext}}}));
        QTRY_COMPARE(get()["state"].toString(), "done");
        QCOMPARE(data(call(s, "get_app_state", scoped(s)))["selection"].toArray(), QJsonArray{atom1Ext});
        // Some native controls apply their settings on editingFinished, not valueChanged.
        QSpinBox spin(&w);
        spin.setObjectName("testCommitSpin");
        QSignalSpy edits(&spin, &QSpinBox::editingFinished);
        command = data(change(s, "ui_set_value", {{"target", "testCommitSpin"}, {"value", 7}}));
        QTRY_COMPARE(get()["state"].toString(), "done");
        QCOMPARE(edits.count(), 1);
        command =
            data(change(s, "ui_set_value", {{"target", "testCommitSpin"}, {"value", 8}, {"commit", false}}));
        QTRY_COMPARE(get()["state"].toString(), "done");
        QCOMPARE(edits.count(), 1);
        // Text is set as if typed, so fields that apply only modified text (job folder) see it.
        QLineEdit line(&w);
        line.setObjectName("testModifiedLine");
        bool modified = false;
        QObject::connect(&line, &QLineEdit::editingFinished, &line, [&] { modified = line.isModified(); });
        command = data(change(s, "ui_set_value", {{"target", "testModifiedLine"}, {"value", "jobs"}}));
        QTRY_COMPARE(get()["state"].toString(), "done");
        QVERIFY(modified);
        // A dropped part must exist; it never falls back to the part chosen in the palette.
        w.findChild<QTabWidget *>("workspaceTabs")->setCurrentIndex(0);
        const int atoms = w.document().atomCount();
        QString warning; // The GUI reports the unknown part like any rejected edit.
        QTimer closer;
        QObject::connect(&closer, &QTimer::timeout, &w, [&] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                warning = box->text();
                box->close();
            }
        });
        closer.start(20);
        command =
            data(change(s, "ui_input",
                        {{"target", "moleculeView"}, {"action", "drop_template"}, {"templateId", "water"}}));
        QTRY_VERIFY(warning.contains("部品が見つかりません"));
        QTRY_COMPARE(get()["state"].toString(), "done");
        closer.stop();
        QCOMPARE(w.document().atomCount(), atoms);
        command = data(change(s, "ui_input",
                              {{"target", "moleculeView"},
                               {"action", "drop_template"},
                               {"templateId", "skeleton:methane"},
                               {"x", 20},
                               {"y", 20}}));
        QTRY_VERIFY2(get()["state"] == "done", qPrintable(QString::fromUtf8(QJsonDocument(get()).toJson())));
        QCOMPARE(w.document().atomCount(), atoms + 5);
    }
    void viewPositionsAndChainedLigands() {
        // get_ui_item lists the atoms and site markers of the 3D view where ui_input clicks them, and
        // MCP clicks on the next site continue a ligand placement as a person's clicks do.
        MainWindow w;
        Document d;
        addCenter(d, "S", "octahedral", Vec::Zero(), 1.56, 6);
        w.loadDocument(d);
        w.resize(1380, 900);
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        McpGui gui(w);
        McpServer s(gui.editor());
        const auto view = [&] {
            return data(call(s, "get_ui_item", scoped(s, {{"target", "moleculeView"}})));
        };
        QTRY_COMPARE(view()["markers"].toArray().size(), 6);
        auto listed = view();
        QCOMPARE(listed["rows"].toInt(), 1);
        QCOMPARE(listed["items"].toArray()[0].toObject()["label"].toString(), QString("S1"));
        QVERIFY(listed["items"].toArray()[0].toObject()["visible"].toBool());
        const auto site = [&](int n) {
            for (const auto &m : view()["markers"].toArray())
                if (m.toObject()["site"].toInt() == n)
                    return m.toObject();
            return QJsonObject();
        };
        QCOMPARE(site(1)["center"].toString(), w.document().externalId(w.document().atomAt(0).id));
        QJsonObject command;
        const auto get = [&] {
            return data(call(s, "get_ui_command", scoped(s, {{"commandId", command["commandId"]}})));
        };
        command = data(change(s, "ui_input",
                              {{"target", "moleculeView"},
                               {"action", "drop_template"},
                               {"templateId", "ligand:fluoride"},
                               {"x", site(1)["x"]},
                               {"y", site(1)["y"]}}));
        QTRY_COMPARE(get()["state"].toString(), "done");
        QVERIFY(data(call(s, "get_app_state", scoped(s)))["candidate"].toBool());
        QCOMPARE(w.document().atomCount(), 1);
        const auto second = site(2);
        command = data(change(
            s, "ui_input",
            {{"target", "moleculeView"}, {"action", "click"}, {"x", second["x"]}, {"y", second["y"]}}));
        QTRY_COMPARE(get()["state"].toString(), "done");
        QCOMPARE(w.document().formula(), QString("FS")); // The first fluoride was confirmed.
        QVERIFY(data(call(s, "get_app_state", scoped(s)))["candidate"].toBool());
    }
    void paginatedUiDoesNotOverflowTransport() {
        MainWindow w;
        McpGui gui(w);
        McpServer s(gui.editor());
        QTableWidget table(100, 8, &w);
        table.setObjectName("largeTable");
        for (int row = 0; row < table.rowCount(); ++row)
            for (int col = 0; col < table.columnCount(); ++col)
                table.setItem(row, col, new QTableWidgetItem(QString(1024, 'x')));
        // Pages stay below Claude Code's 50,000-character inline limit; an oversized row comes alone.
        for (int col = 0; col < table.columnCount(); ++col)
            table.setItem(0, col, new QTableWidgetItem(QString(8192, 'y')));
        int offset = 0, pages = 0, rows = 0;
        while (offset < 100) {
            const auto reply = call(
                s, "get_ui_item", scoped(s, {{"target", "largeTable"}, {"offset", offset}, {"limit", 200}}));
            const auto page = data(reply);
            const auto items = page["items"].toArray();
            QVERIFY(!items.isEmpty());
            if (offset == 0)
                QCOMPARE(items.size(), 1);
            else
                QVERIFY(
                    reply["result"].toObject()["content"].toArray()[0].toObject()["text"].toString().size() <
                    50000);
            rows += items.size();
            offset = page["nextOffset"].toInt();
            ++pages;
        }
        QCOMPARE(rows, 100);
        QVERIFY(pages > 2);
    }
    void modalCommandRemainsResponsive() {
        MainWindow w;
        w.show();
        McpGui gui(w);
        McpServer s(gui.editor());
        QPushButton open("Open a modal", &w);
        open.setObjectName("testModal");
        bool handled = false, observedRunning = false;
        QJsonValue commandId;
        connect(&open, &QPushButton::clicked, &w, [&] {
            QMessageBox dialog(QMessageBox::Question, "MCP modal test", "Confirm operation",
                               QMessageBox::Ok | QMessageBox::Cancel, &w);
            QTimer::singleShot(20, &dialog, [&] {
                const auto status = data(call(s, "get_ui_command", scoped(s, {{"commandId", commandId}})));
                observedRunning = status["state"] == "running";
                const auto ui = data(call(s, "get_ui", scoped(s)));
                QVERIFY(!ui["activeModal"].toString().isEmpty());
                QVERIFY(failed(
                    change(s, "add_atom",
                           {{"element", "H"}, {"position", QJsonArray{5, 0, 0}}, {"preview", false}})));
                dialog.button(QMessageBox::Cancel)->setObjectName("testModalCancel");
                QVERIFY(!failed(change(s, "ui_activate", {{"target", "testModalCancel"}})));
            });
            QTimer::singleShot(2000, &dialog, &QDialog::reject);
            handled = dialog.exec() == QMessageBox::Cancel;
        });
        commandId = data(change(s, "ui_activate", {{"target", "testModal"}}))["commandId"];
        QTRY_COMPARE(
            data(call(s, "get_ui_command", scoped(s, {{"commandId", commandId}})))["state"].toString(),
            "done");
        QVERIFY(observedRunning);
        QVERIFY(handled);
    }
    void contextMenuCanBeActivatedOverMcp() {
        MainWindow w;
        Document water;
        placeTemplate(water, findTemplate("skeleton:water"), Vec::Zero());
        w.loadDocument(water);
        w.show();
        w.setSelection({water.atomAt(0).id});
        w.canvas()->setObjectName("testCanvas");
        McpGui gui(w);
        McpServer s(gui.editor());
        bool found = false;
        QTimer::singleShot(30, &w, [&] {
            const auto ui = data(call(s, "get_ui", scoped(s, {{"query", "選択原子を固定"}})));
            QVERIFY(!ui["activePopup"].toString().isEmpty());
            for (const auto &entry : ui["items"].toArray())
                if (entry.toObject()["class"] == "QAction") {
                    found = true;
                    QVERIFY(!failed(change(s, "ui_activate", {{"target", entry.toObject()["target"]}})));
                }
        });
        QTimer::singleShot(2000, &w, [] {
            if (auto *popup = QApplication::activePopupWidget())
                popup->close();
        });
        const QJsonValue id = data(change(s, "ui_input",
                                          {{"target", "testCanvas"},
                                           {"action", "click"},
                                           {"button", "right"},
                                           {"x", 10},
                                           {"y", 10}}))["commandId"];
        QTRY_COMPARE(data(call(s, "get_ui_command", scoped(s, {{"commandId", id}})))["state"].toString(),
                     "done");
        QVERIFY(found);
        QVERIFY(w.document().atom(water.atomAt(0).id).fixed);
        QVERIFY(!QApplication::activePopupWidget());
    }
    void startupDialogRemainsReachable() {
        QTemporaryDir files;
        QProcess process;
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("QT_QPA_PLATFORM", "offscreen");
        env.insert("MOLFORMA_RENDERER", "painter");
        env.insert("XDG_CONFIG_HOME", files.filePath("settings"));
        env.insert("XDG_DATA_HOME", files.filePath("data"));
        process.setProcessEnvironment(env);
        process.start(QCoreApplication::applicationDirPath() + "/molforma",
                      {"--mcp-gui", files.filePath("missing.xyz")});
        QVERIFY(process.waitForStarted());
        QJsonObject ui;
        QTRY_VERIFY(([&] {
            ui = data(processCall(process, "get_ui", {{"query", "QMessageBox"}}));
            return !ui["activeModal"].toString().isEmpty();
        })());
        QCOMPARE(
            processCommand(process, "ui_input",
                           {{"target", ui["activeModal"]}, {"action", "key"}, {"key", "Return"}})["state"]
                .toString(),
            "done");
        QVERIFY(data(processCall(process, "get_ui"))["activeModal"].toString().isEmpty());
        process.closeWriteChannel();
        QVERIFY(process.waitForFinished(5000));
        QCOMPARE(process.exitCode(), 0);
    }
    // A screenshot from the command line has no person to answer the dialog of what to read: it reads all.
    void screenshotReadsWithoutAsking() {
        QTemporaryDir files;
        const auto pdb = files.filePath("chains.pdb");
        writeFile(pdb, "ATOM      1  CA  GLY A   1       0.000   0.000   0.000  1.00  0.00           C\n"
                       "ATOM      2  CA  GLY B   1       0.000   5.000   0.000  1.00  0.00           C\n"
                       "HETATM    3  O   HOH A 201       9.000   9.000   9.000  1.00  0.00           O\n");
        QProcess process;
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("QT_QPA_PLATFORM", "offscreen");
        env.insert("MOLFORMA_RENDERER", "painter");
        env.insert("XDG_CONFIG_HOME", files.filePath("settings"));
        env.insert("XDG_DATA_HOME", files.filePath("data"));
        process.setProcessEnvironment(env);
        const auto png = files.filePath("chains.png");
        process.start(QCoreApplication::applicationDirPath() + "/molforma", {pdb, "--screenshot", png});
        QVERIFY(process.waitForFinished(30000));
        QCOMPARE(process.exitCode(), 0);
        QVERIFY(!QImage(png).isNull());
    }
    void guiProcessCalculationAndVibration() {
        QTemporaryDir files;
        QVERIFY(files.isValid());
        const auto modes = files.filePath("synthetic-modes.molden");
        writeFile(modes, SyntheticModes);
        QProcess process;
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("QT_QPA_PLATFORM", "offscreen");
        env.insert("MOLFORMA_RENDERER", "painter");
        env.insert("XDG_CONFIG_HOME", files.filePath("settings"));
        env.insert("XDG_DATA_HOME", files.filePath("data"));
        process.setProcessEnvironment(env);
        process.start(QCoreApplication::applicationDirPath() + "/molforma",
                      {"--mcp-gui", "--mcp-allow-execution-settings"});
        QVERIFY(process.waitForStarted());
        QVERIFY(!failed(processCall(
            process, "import_document",
            {{"format", "xyz"}, {"text", "2\nH2\nH 0 0 0\nH 0 0 .74\n"}, {"preview", false}}, true)));
        const QJsonValue project = data(processCall(process, "get_document"))["project"];
        // Real dialogs over stdio, without mouse/keyboard or OS automation.
        const QJsonValue opening =
            data(processCall(process, "ui_activate", {{"target", "resultsOpen"}}, true))["commandId"];
        QJsonObject dialog;
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
                                     const auto ui =
                                         data(processCall(process, "get_ui", {{"query", "QFileDialog"}}));
                                     for (const auto &v : ui["items"].toArray())
                                         if (v.toObject()["class"] == "QFileDialog") {
                                             dialog = v.toObject();
                                             return true;
                                         }
                                     return false;
                                 })(),
                                 5000);
        QCOMPARE(data(processCall(process, "get_ui_command", {{"commandId", opening}}))["state"].toString(),
                 "running");
        QCOMPARE(processCommand(process, "ui_file_dialog",
                                {{"target", dialog["target"]}, {"path", modes}, {"accept", true}})["state"]
                     .toString(),
                 "done");
        QTRY_VERIFY2(
            data(processCall(process, "get_results"))["counts"].toObject()["modes"].toInt() == 2,
            qPrintable(QString::fromUtf8(QJsonDocument(processCall(process, "get_results")).toJson())));
        const auto parsed =
            data(processCall(process, "get_results", {{"section", "modes"}}))["items"].toArray();
        QCOMPARE(parsed[0].toObject()["frequency"].toDouble(), -100.0);
        QVERIFY(parsed[0].toObject()["imaginary"].toBool() && parsed[0].toObject()["significant"].toBool());
        QCOMPARE(parsed[1].toObject()["frequency"].toDouble(), 1500.0);
        QVERIFY(!parsed[1].toObject()["imaginary"].toBool());
        QCOMPARE(data(processCall(process, "get_results"))["counts"]
                     .toObject()["significantImaginaryModes"]
                     .toInt(),
                 1);
        QCOMPARE(processCommand(process, "results_action",
                                {{"action", "play_mode"}, {"index", 0}, {"amplitude", .4}})["state"]
                     .toString(),
                 "done");
        QVERIFY(data(processCall(process, "get_app_state"))["results"].toObject()["playing"].toBool());
        QCOMPARE(data(processCall(process, "get_app_state"))["results"].toObject()["animation"].toString(),
                 "mode");
        const auto screenshot = files.filePath("mode.png");
        auto shot = processCall(process, "capture_screenshot", {{"path", screenshot}, {"maxWidth", 800}});
        QVERIFY2(!failed(shot), qPrintable(QString::fromUtf8(QJsonDocument(shot).toJson())));
        QCOMPARE(shot["result"].toObject()["content"].toArray()[1].toObject()["type"].toString(), "image");
        QVERIFY(QFileInfo(screenshot).size() > 100);
        QVERIFY(failed(processCall(process, "capture_screenshot", {{"path", screenshot}})));
        QCOMPARE(processCommand(process, "results_action", {{"action", "play_mode"}, {"index", 1}})["state"]
                     .toString(),
                 "done");
        QCOMPARE(data(processCall(process, "get_app_state"))["results"].toObject()["mode"].toInt(), 1);
        QCOMPARE(processCommand(process, "results_action", {{"action", "stop"}})["state"].toString(), "done");
        QVERIFY(!data(processCall(process, "get_app_state"))["results"].toObject()["playing"].toBool());
        QCOMPARE(data(processCall(process, "get_app_state"))["results"].toObject()["animation"].toString(),
                 "none");
        QCOMPARE(processCommand(process, "results_action", {{"action", "play_mode"}, {"index", 99}})["state"]
                     .toString(),
                 "failed");
        QCOMPARE(data(processCall(process, "get_document"))["project"], project);
        const auto xyz = files.filePath("result.xyz");
        QCOMPARE(processCommand(process, "results_action", {{"action", "save_xyz"}, {"path", xyz}})["state"]
                     .toString(),
                 "done");
        QCOMPARE(Document::fromXyz(QString::fromUtf8(readFile(xyz))).atomCount(), 2);
        QCOMPARE(
            processCommand(process, "results_action", {{"action", "select_orbital"}, {"index", 0}})["state"]
                .toString(),
            "done");
        QTRY_COMPARE(data(processCall(process, "get_results"))["selectedOrbital"].toInt(-1), 0);
        QVERIFY(data(processCall(process, "get_results"))["orbitalError"].toString().isEmpty());
        QCOMPARE(
            data(processCall(process, "get_ui_item", {{"target", "resultsOrbitals"}}))["currentRow"].toInt(),
            0);
        // Execution and history use the same immutable bundle and cancellable process as the GUI.
        const auto root = files.filePath("jobs");
        QVERIFY(!failed(processCall(
            process, "set_execution",
            {{"settings",
              QJsonObject{{"mode", "direct"},
                          {"executable", QCoreApplication::applicationDirPath() + "/fake_nwchem" EXE},
                          {"job_root", root}}},
             {"preview", false}},
            true)));
        QCOMPARE(processCommand(process, "calculation", {{"action", "start"}})["state"].toString(), "done");
        QTRY_COMPARE(
            data(processCall(process, "get_app_state"))["calculation"].toObject()["state"].toString(),
            "finished");
        const auto directory =
            data(processCall(process, "get_app_state"))["calculation"].toObject()["directory"].toString();
        QVERIFY(QFileInfo::exists(directory + "/input.nw"));
        QCOMPARE(processCommand(process, "history_action", {{"action", "scan"}, {"path", root}})["state"]
                     .toString(),
                 "done");
        QTRY_VERIFY(!data(processCall(process, "get_app_state"))["history"].toObject()["scanning"].toBool());
        QCOMPARE(
            processCommand(process, "history_action", {{"action", "select"}, {"path", directory}})["state"]
                .toString(),
            "done");
        QCOMPARE(processCommand(process, "history_action",
                                {{"action", "save_csv"}, {"path", files.filePath("history.csv")}})["state"]
                     .toString(),
                 "done");
        QVERIFY(!failed(processCall(
            process, "set_execution",
            {{"settings", QJsonObject{{"environment", QJsonArray{QJsonObject{{"enabled", true},
                                                                             {"name", "MOLFORMA_FAKE_MODE"},
                                                                             {"value", "slow"}}}}}},
             {"preview", false}},
            true)));
        QCOMPARE(processCommand(process, "calculation", {{"action", "start"}})["state"].toString(), "done");
        QTRY_VERIFY(data(processCall(process, "get_app_state"))["calculation"].toObject()["active"].toBool());
        QCOMPARE(processCommand(process, "calculation", {{"action", "stop"}})["state"].toString(), "done");
        QTRY_COMPARE(
            data(processCall(process, "get_app_state"))["calculation"].toObject()["state"].toString(),
            "cancelled");
        QCOMPARE(
            processCommand(process, "chemistry", {{"action", "smiles"}, {"smiles", "O"}})["state"].toString(),
            "done");
        QTRY_VERIFY(data(processCall(process, "get_app_state"))["candidate"].toBool());
        QVERIFY(!failed(processCall(process, "history", {{"action", "confirm"}}, true)));
        // SMILES replaces only the structure; execution settings and the charge stay consistent.
        const auto kept = data(processCall(process, "get_execution"))["settings"].toObject();
        QCOMPARE(kept["job_root"].toString(), root);
        QCOMPARE(kept["environment"].toArray().size(), 1);
        // A SMILES fragment is added beside the molecule instead of replacing it.
        QCOMPARE(processCommand(process, "chemistry", {{"action", "fragment"}, {"smiles", "O"}})["state"]
                     .toString(),
                 "done");
        QTRY_VERIFY(data(processCall(process, "get_app_state"))["candidate"].toBool());
        QVERIFY(!failed(processCall(process, "history", {{"action", "confirm"}}, true)));
        QCOMPARE(data(processCall(process, "get_document", {{"include", QJsonArray{}}}))["atomCount"].toInt(),
                 6);
        process.closeWriteChannel();
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 0);
    }
    // A site cut out of a structure file in one edit, so that its size is what counts, or of the document.
    // A document of more than 10,000 atoms opened in the GUI: MCP edits that add no atoms go through, those
    // that add atoms do not; its residues can be read as a summary, and a site cut out of it.
    void largeGuiDocument() {
        Document large;
        buildPeptide(large, {"GLY", "HIS", "GLY"}, "charged", "charged");
        for (const auto &res : large.residues()) {
            auto updated = res;
            updated.metadata["pdb_chain"] = "A";
            large.updateResidue(updated);
        }
        const auto addResidue = [&](const QString &code, int number, const QString &chain,
                                    const QVector<std::tuple<QString, QString, Vec>> &atoms) {
            Residue r;
            r.code = code;
            r.number = number;
            r.chain = large.createChain();
            r.metadata["pdb_chain"] = chain;
            for (const auto &[name, symbol, position] : atoms) {
                Atom a;
                a.element = symbol;
                a.position = position;
                r.atoms[name] = large.addAtom(a);
            }
            const ResidueId rid = large.addResidue(r);
            large.setChainResidues(r.chain, {rid});
            return r.atoms.first();
        };
        const auto zinc = addResidue("ZN", 101, "A", {{"ZN", "Zn", Vec(0, 0, 8)}});
        for (int i = 0; i < 3400; ++i) {
            const Vec at(20 + 3 * (i % 16), 3 * (i / 16 % 16), 3 * (i / 256));
            addResidue(
                "HOH", 1000 + i, "W",
                {{"O", "O", at}, {"H1", "H", at + Vec(.76, 0, .59)}, {"H2", "H", at + Vec(-.76, 0, .59)}});
            const auto &r = large.residues().back();
            large.setBond(r.atoms.value("O"), r.atoms.value("H1"), BondKind::Single, BondSource::Explicit);
            large.setBond(r.atoms.value("O"), r.atoms.value("H2"), BondKind::Single, BondSource::Explicit);
        }
        QVERIFY(large.atomCount() > 10000);
        QVERIFY2(large.validate().isEmpty(), qPrintable(large.validate().join('\n')));
        MainWindow w;
        w.loadDocument(large);
        McpGui gui(w);
        McpServer s(gui.editor());
        auto response =
            change(s, "set_nwchem", {{"settings", QJsonObject{{"basis", "6-31g*"}}}, {"preview", false}});
        QVERIFY2(!failed(response), qPrintable(QString::fromUtf8(QJsonDocument(response).toJson())));
        QCOMPARE(nwchemSettings(w.document())["basis"].toString(), QString("6-31g*"));
        response = change(s, "add_atom",
                          {{"element", "He"}, {"position", QJsonArray{0, 0, -20}}, {"preview", false}});
        QVERIFY(failed(response));
        QVERIFY(QJsonDocument(response).toJson().contains("cannot make documents"));
        QCOMPARE(w.document().atomCount(), large.atomCount());
        QTemporaryDir dir;
        QVERIFY(!failed(change(s, "save_file", {{"path", dir.filePath("large.molforma.json")}})));
        // The summary instead of megabytes of project.
        const auto summary = data(call(s, "get_document", scoped(s, {{"include", QJsonArray{"residues"}}})));
        QVERIFY(!summary.contains("project"));
        QCOMPARE(summary["atomCount"].toInt(), large.atomCount());
        const auto residues = summary["residues"].toObject();
        const auto chains = residues["chains"].toArray();
        QCOMPARE(chains.size(), 2);
        QCOMPARE(chains[0].toObject(),
                 QJsonObject({{"chain", "A"}, {"polymer", 3}, {"waters", 0}, {"first", 1}, {"last", 3}}));
        QCOMPARE(chains[1].toObject()["waters"].toInt(), 3400);
        QCOMPARE(residues["others"].toArray(),
                 QJsonArray({QJsonObject{{"chain", "A"}, {"number", 101}, {"code", "ZN"}, {"atoms", 1}}}));
        QVERIFY(QJsonDocument(summary).toJson(QJsonDocument::Compact).size() < 2000);
        // A site cut out of it adds hydrogens, but the result is small.
        response = change(
            s, "cut_out_site",
            {{"residues", QJsonArray{QJsonObject{{"code", "ZN"}}}}, {"radius", 3}, {"preview", false}});
        QVERIFY2(!failed(response), qPrintable(QString::fromUtf8(QJsonDocument(response).toJson())));
        QVERIFY(w.document().atomCount() < 10000);
        QVERIFY(w.document().contains(zinc));
        // MCP itself makes no such document.
        McpServer headless;
        QString xyz = "10001\n\n";
        for (int i = 0; i < 10001; ++i)
            xyz += QString("He %1 %2 %3\n").arg(3 * (i % 22)).arg(3 * (i / 22 % 22)).arg(3 * (i / 484));
        QVERIFY(failed(
            change(headless, "import_document", {{"format", "xyz"}, {"text", xyz}, {"preview", false}})));
        QCOMPARE(committed(headless).atomCount(), 0);
    }
    void guiIntegration() {
        MainWindow window;
        window.loadDocument(Document());
        McpEditor hooks{[&] { return window.document(); },
                        [&]() -> std::optional<Document> {
                            return window.hasCandidate() ? std::optional(window.displayDocument())
                                                         : std::nullopt;
                        },
                        [&] { return window.revision(); },
                        [&](const QString &name, const std::function<void(Document &)> &edit, bool preview) {
                            window.edit(name, edit, preview);
                        },
                        [&](const QString &action) { window.remoteHistory(action); }};
        McpServer server(hooks);
        QVERIFY(!failed(change(server, "place_template",
                               {{"templateId", "skeleton:water"}, {"position", QJsonArray{0, 0, 0}}})));
        QVERIFY(window.hasCandidate());
        QCOMPARE(window.document().atomCount(), 0);
        QVERIFY(!failed(change(server, "history", {{"action", "confirm"}})));
        QCOMPARE(window.document().atomCount(), 3);
        QVERIFY(window.history()->canUndo());
        const QJsonValue stale = server.snapshot().value("revision");
        window.edit("User edit", [](Document &d) {
            const auto &a = d.atomAt(0);
            d.setAtomPosition(a.id, a.position + Vec(2, 0, 0));
        });
        QVERIFY(failed(
            call(server, "history",
                 {{"documentId", server.documentId()}, {"expectedRevision", stale}, {"action", "undo"}})));
        QVERIFY(!failed(change(server, "history", {{"action", "undo"}})));
        QCOMPARE(window.document().atomCount(), 3);
        // Envelope-only replacements must also participate in candidates and GUI undo.
        auto project = window.document().project();
        project["future_field"] = "new metadata";
        QVERIFY(!failed(change(server, "import_document",
                               {{"format", "project"},
                                {"text", QString::fromUtf8(QJsonDocument(project).toJson())},
                                {"preview", false}})));
        QCOMPARE(window.document().envelope()["future_field"].toString(), QString("new metadata"));
        QVERIFY(!failed(change(server, "history", {{"action", "undo"}})));
        QVERIFY(!window.document().envelope().contains("future_field"));
    }
    void toolMetadataAndPrompts() {
        MainWindow w;
        McpGui gui(w);
        McpServer headless, guiServer(gui.editor());
        for (auto *server : {&headless, &guiServer})
            for (const auto &tool :
                 server->receive(message("tools/list"))["result"].toObject()["tools"].toArray()) {
                const auto t = tool.toObject();
                QVERIFY2(!t["title"].toString().isEmpty(), qPrintable(t["name"].toString()));
                QVERIFY(t["outputSchema"].isObject());
            }
        const auto names = [](McpServer &server) {
            QStringList list;
            for (const auto &p :
                 server.receive(message("prompts/list"))["result"].toObject()["prompts"].toArray())
                list << p.toObject()["name"].toString();
            return list;
        };
        QCOMPARE(names(headless), QStringList({"review_candidate", "geometry_optimization"}));
        // The headless runtime adds calculation and result tools, so frequency analysis is offered.
        McpHeadless runtime({});
        McpServer headlessRuntime(runtime.editor());
        runtime.attach(headlessRuntime);
        QCOMPARE(names(headlessRuntime),
                 QStringList({"review_candidate", "geometry_optimization", "frequency_analysis"}));
        // Claude Code hints: large documents stay inline; running a program needs a person.
        for (auto *server : {&headless, &guiServer, &headlessRuntime})
            for (const auto *name : {"get_document", "export_document"})
                QCOMPARE(toolNamed(*server, name)["_meta"].toObject()["anthropic/maxResultSizeChars"].toInt(),
                         100000);
        // Only when MCP may choose the program does each run need a person's approval.
        McpPolicy permissive;
        permissive.allowExecutionSettings = true;
        McpGui permissiveGui(w, permissive);
        McpServer permissiveServer(permissiveGui.editor(), permissive);
        for (auto *server : {&guiServer, &headlessRuntime}) {
            QCOMPARE(
                toolNamed(*server, "get_results")["_meta"].toObject()["anthropic/maxResultSizeChars"].toInt(),
                100000);
            QVERIFY(!toolNamed(*server, "calculation")["_meta"].toObject().contains(
                "anthropic/requiresUserInteraction"));
        }
        QVERIFY(toolNamed(permissiveServer, "calculation")["_meta"]
                    .toObject()["anthropic/requiresUserInteraction"]
                    .toBool());
        QCOMPARE(headless.receive(message("server/discover"))["result"]
                     .toObject()["_meta"]
                     .toObject()["io.modelcontextprotocol/serverInfo"]
                     .toObject()["version"]
                     .toString(),
                 QString(MOLFORMA_VERSION));
        QVERIFY(names(guiServer).contains("build_from_smiles") &&
                names(guiServer).contains("frequency_analysis"));
        const auto prompt = headless.receive(message(
            "prompts/get",
            {{"name", "geometry_optimization"},
             {"arguments", QJsonObject{{"method", "dft"}, {"basis", "6-31g*"}, {"frequencies", "yes"}}}}));
        const auto text = prompt["result"]
                              .toObject()["messages"]
                              .toArray()[0]
                              .toObject()["content"]
                              .toObject()["text"]
                              .toString();
        QVERIFY(text.contains("\"task\": \"optimize_frequencies\"") &&
                text.contains("\"basis\": \"6-31g*\""));
        QVERIFY(text.contains("export_document"));
        const auto guiText =
            guiServer
                .receive(message("prompts/get", {{"name", "build_from_smiles"},
                                                 {"arguments", QJsonObject{{"smiles", "C\"O"}}}}))["result"]
                .toObject()["messages"]
                .toArray()[0]
                .toObject()["content"]
                .toObject()["text"]
                .toString();
        QVERIFY(guiText.contains("\"C\\\"O\""));
        for (const auto &bad :
             {QJsonObject{{"name", "missing"}}, QJsonObject{{"name", "build_from_smiles"}},
              QJsonObject{{"name", "geometry_optimization"}, {"arguments", QJsonObject{{"method", 1}}}}})
            QCOMPARE(guiServer.receive(message("prompts/get", bad))["error"].toObject()["code"].toInt(),
                     -32602);
        // Legacy clients see the same prompts without cache hints.
        McpServer legacy;
        legacy.receive(message("initialize",
                               {{"protocolVersion", McpLegacyVersion},
                                {"capabilities", QJsonObject{}},
                                {"clientInfo", QJsonObject{{"name", "test"}, {"version", "1"}}}},
                               1, false));
        legacy.receive(message("notifications/initialized", {}, QJsonValue::Undefined, false));
        const auto legacyPrompts = legacy.receive(message("prompts/list", {}, 2, false))["result"].toObject();
        QCOMPARE(legacyPrompts["prompts"].toArray().size(), 2);
        QVERIFY(!legacyPrompts.contains("ttlMs"));
    }
    void tasksAnswerGuiDialogs() {
        MainWindow w;
        w.show();
        McpGui gui(w);
        McpServer s(gui.editor());
        QVERIFY(s.receive(message("server/discover"))["result"]
                    .toObject()["capabilities"]
                    .toObject()["extensions"]
                    .toObject()
                    .contains(McpTasksExtension));
        QPushButton open("Open a modal", &w);
        open.setObjectName("testTaskModal");
        int answered = -1;
        QString seenKey, plainMessage, taskId;
        connect(&open, &QPushButton::clicked, &w, [&] {
            QMessageBox dialog(QMessageBox::Question, "MCP task test", "Replace the selected structure?",
                               QMessageBox::Yes | QMessageBox::No, &w);
            QTimer::singleShot(20, &dialog, [&] {
                // A client without elicitation is told how to answer through GUI tools instead.
                const auto plain = s.receive(capable("tasks/get", {{"taskId", taskId}},
                                                     clientCapabilities(false, true)))["result"]
                                       .toObject();
                QCOMPARE(plain["status"].toString(), QString("working"));
                plainMessage = plain["statusMessage"].toString();
                const auto polled = s.receive(capable("tasks/get", {{"taskId", taskId}},
                                                      clientCapabilities(true, true)))["result"]
                                        .toObject();
                QCOMPARE(polled["status"].toString(), QString("input_required"));
                const auto requests = polled["inputRequests"].toObject();
                QCOMPARE(requests.size(), 1);
                seenKey = requests.keys().first();
                const auto params = requests[seenKey].toObject()["params"].toObject();
                QVERIFY(params["message"].toString().contains("Replace the selected structure?"));
                const auto choices = params["requestedSchema"]
                                         .toObject()["properties"]
                                         .toObject()["choice"]
                                         .toObject()["enum"]
                                         .toArray();
                QVERIFY(choices.contains("No"));
                const auto ack = s.receive(capable(
                    "tasks/update",
                    {{"taskId", taskId},
                     {"inputResponses",
                      QJsonObject{{"unknown", QJsonObject{{"action", "accept"}}},
                                  {seenKey, QJsonObject{{"action", "accept"},
                                                        {"content", QJsonObject{{"choice", "No"}}}}}}}},
                    clientCapabilities(true, true)));
                QCOMPARE(ack["result"].toObject()["resultType"].toString(), QString("complete"));
            });
            QTimer::singleShot(5000, &dialog, &QDialog::reject);
            answered = dialog.exec();
        });
        const auto created = s.receive(capable(
            "tools/call",
            {{"name", "ui_activate"}, {"arguments", scoped(s, {{"target", "testTaskModal"}}, true)}},
            clientCapabilities(true, true)))["result"]
                                 .toObject();
        QCOMPARE(created["resultType"].toString(), QString("task"));
        QCOMPARE(created["status"].toString(), QString("working"));
        QVERIFY(created["ttlMs"].isNull() && created["pollIntervalMs"].toInt() > 0);
        taskId = created["taskId"].toString();
        QTRY_COMPARE(answered, int(QMessageBox::No));
        QVERIFY(plainMessage.contains("confirmation dialog"));
        QJsonObject finished;
        QTRY_COMPARE((finished = s.receive(capable("tasks/get", {{"taskId", taskId}},
                                                   clientCapabilities(true, true)))["result"]
                                     .toObject())["status"]
                         .toString(),
                     QString("completed"));
        const auto result = finished["result"].toObject();
        QVERIFY(!result["isError"].toBool());
        QCOMPARE(result["structuredContent"].toObject()["state"].toString(), QString("done"));
        QCOMPARE(finished["resultType"].toString(), QString("complete"));
        QVERIFY(!finished["lastUpdatedAt"].toString().isEmpty());
        // tasks/cancel acknowledges; clients without the extension or unknown IDs are rejected.
        QCOMPARE(s.receive(capable("tasks/cancel", {{"taskId", taskId}},
                                   clientCapabilities(false, true)))["result"]
                     .toObject()["resultType"]
                     .toString(),
                 QString("complete"));
        QCOMPARE(
            s.receive(capable("tasks/get", {{"taskId", taskId}}, {}))["error"].toObject()["code"].toInt(),
            -32021);
        QCOMPARE(
            s.receive(capable("tasks/get", {{"taskId", "nope"}}, clientCapabilities(false, true)))["error"]
                .toObject()["code"]
                .toInt(),
            -32602);
        // Without the extension the same tool keeps returning a pollable commandId.
        const auto plain = data(change(s, "set_selection", {{"ids", QJsonArray{}}}));
        QCOMPARE(plain["state"].toString(), QString("queued"));
    }
    void keptRunsOutliveTheSession() {
        QTemporaryDir files;
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("QT_QPA_PLATFORM", "offscreen");
        env.insert("MOLFORMA_RENDERER", "painter");
        env.insert("XDG_CONFIG_HOME", files.filePath("settings"));
        env.insert("XDG_DATA_HOME", files.filePath("data"));
        const auto launch = [&](QProcess &process, const QString &mode, bool keep) {
            QStringList arguments{mode, "--mcp-allow-execution-settings"};
            if (keep)
                arguments << "--mcp-keep-runs";
            process.setProcessEnvironment(env);
            process.start(QCoreApplication::applicationDirPath() + "/molforma", arguments);
            QVERIFY(process.waitForStarted());
        };
        const auto prepare = [&](QProcess &process) {
            QVERIFY(!failed(processCall(
                process, "import_document",
                {{"format", "xyz"}, {"text", "2\nH2\nH 0 0 0\nH 0 0 .74\n"}, {"preview", false}}, true)));
            QVERIFY(!failed(processCall(
                process, "set_execution",
                {{"settings",
                  QJsonObject{{"mode", "direct"},
                              {"executable", QCoreApplication::applicationDirPath() + "/fake_nwchem" EXE},
                              {"job_root", files.filePath("jobs")},
                              {"environment",
                               QJsonArray{QJsonObject{
                                   {"enabled", true}, {"name", "MOLFORMA_FAKE_MODE"}, {"value", "slow"}}}}}},
                 {"preview", false}},
                true)));
        };
        const auto calculation = [&](QProcess &process) {
            return data(processCall(process, "get_app_state"))["calculation"].toObject();
        };
        const auto status = [](const QString &job) {
            return QJsonDocument::fromJson(readFile(job + "/run.json")).object()["status"].toString();
        };
        for (const QString mode : {"--mcp", "--mcp-gui"}) {
            // Without the option a session's calculation ends with it, as before.
            QString job;
            {
                QProcess process;
                launch(process, mode, false);
                prepare(process);
                QVERIFY(
                    !data(processCall(process, "get_execution"))["policy"].toObject()["keepRuns"].toBool());
                QVERIFY(!failed(processCall(process, "calculation", {{"action", "start"}}, true)));
                QTRY_COMPARE_WITH_TIMEOUT(calculation(process)["state"].toString(), QString("running"),
                                          15000);
                job = calculation(process)["directory"].toString();
                process.closeWriteChannel();
                QVERIFY(process.waitForFinished(20000));
            }
            QCOMPARE(status(job), QString("cancelled"));
            // With it the calculation goes on, and the next session finds and stops it.
            {
                QProcess process;
                launch(process, mode, true);
                prepare(process);
                QVERIFY(
                    data(processCall(process, "get_execution"))["policy"].toObject()["keepRuns"].toBool());
                QVERIFY(!failed(processCall(process, "calculation", {{"action", "start"}}, true)));
                QTRY_COMPARE_WITH_TIMEOUT(calculation(process)["state"].toString(), QString("running"),
                                          15000);
                job = calculation(process)["directory"].toString();
                process.closeWriteChannel();
                QVERIFY(process.waitForFinished(20000));
            }
            QTest::qWait(500);
            QCOMPARE(status(job), QString("running"));
            QProcess next;
            launch(next, mode, true);
            QTRY_VERIFY_WITH_TIMEOUT(calculation(next)["active"].toBool(), 15000);
            QCOMPARE(calculation(next)["directory"].toString(), job);
            if (mode == "--mcp")
                QVERIFY(!failed(processCall(next, "calculation", {{"action", "stop"}}, true)));
            else
                QCOMPARE(processCommand(next, "calculation", {{"action", "stop"}})["state"].toString(),
                         "done");
            QTRY_COMPARE_WITH_TIMEOUT(calculation(next)["state"].toString(), QString("cancelled"), 15000);
            QCOMPARE(status(job), QString("cancelled"));
            next.closeWriteChannel();
            QVERIFY(next.waitForFinished(20000));
        }
    }
    void subprocessTaskTracksCalculation() {
        QTemporaryDir files;
        QProcess process;
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("QT_QPA_PLATFORM", "offscreen");
        env.insert("MOLFORMA_RENDERER", "painter");
        env.insert("XDG_CONFIG_HOME", files.filePath("settings"));
        env.insert("XDG_DATA_HOME", files.filePath("data"));
        process.setProcessEnvironment(env);
        process.start(QCoreApplication::applicationDirPath() + "/molforma",
                      {"--mcp-gui", "--mcp-allow-execution-settings"});
        QVERIFY(process.waitForStarted());
        QVERIFY(!failed(processCall(
            process, "import_document",
            {{"format", "xyz"}, {"text", "2\nH2\nH 0 0 0\nH 0 0 .74\n"}, {"preview", false}}, true)));
        const auto configure = [&](const QString &mode) {
            QVERIFY(!failed(processCall(
                process, "set_execution",
                {{"settings",
                  QJsonObject{{"mode", "direct"},
                              {"executable", QCoreApplication::applicationDirPath() + "/fake_nwchem" EXE},
                              {"job_root", files.filePath("jobs")},
                              {"environment", QJsonArray{QJsonObject{{"enabled", !mode.isEmpty()},
                                                                     {"name", "MOLFORMA_FAKE_MODE"},
                                                                     {"value", mode}}}}}},
                 {"preview", false}},
                true)));
        };
        const auto caps = clientCapabilities(true, true);
        const auto start = [&] {
            process.write(message("tools/call", {{"name", "list_documents"}, {"arguments", QJsonObject{}}}) +
                          '\n');
            const auto doc = data(readReply(process))["documents"].toArray()[0].toObject();
            process.write(capable("tools/call",
                                  {{"name", "calculation"},
                                   {"arguments", QJsonObject{{"documentId", doc["documentId"]},
                                                             {"expectedRevision", doc["revision"]},
                                                             {"action", "start"}}}},
                                  caps) +
                          '\n');
            return readReply(process)["result"].toObject();
        };
        const auto poll = [&](const QString &taskId) {
            process.write(capable("tasks/get", {{"taskId", taskId}}, caps) + '\n');
            return readReply(process)["result"].toObject();
        };
        const auto finish = [&](const QString &taskId) {
            QJsonObject task;
            QElapsedTimer timer;
            timer.start();
            while ((task = poll(taskId))["status"] != "completed" && timer.elapsed() < 15000)
                QTest::qWait(50);
            return task;
        };
        // The task completes when NWChem stops, not when the start button returns.
        configure({});
        const auto created = start();
        QCOMPARE(created["resultType"].toString(), QString("task"));
        auto task = finish(created["taskId"].toString());
        QCOMPARE(task["status"].toString(), QString("completed"));
        auto calculation = task["result"]
                               .toObject()["structuredContent"]
                               .toObject()["app"]
                               .toObject()["calculation"]
                               .toObject();
        QCOMPARE(calculation["state"].toString(), QString("finished"));
        QVERIFY(!calculation["active"].toBool());
        // A long run stays working until the GUI calculation is stopped.
        configure("slow");
        const auto slow = start()["taskId"].toString();
        QElapsedTimer timer;
        timer.start();
        while (!(task = poll(slow))["statusMessage"].toString().contains("background") &&
               timer.elapsed() < 10000)
            QTest::qWait(50);
        QCOMPARE(task["status"].toString(), QString("working"));
        // tasks/cancel stops the calculation the task started; the task then reports cancelled.
        process.write(capable("tasks/cancel", {{"taskId", slow}}, caps) + '\n');
        QCOMPARE(readReply(process)["result"].toObject()["resultType"].toString(), QString("complete"));
        timer.restart();
        while ((task = poll(slow))["status"] != "cancelled" && timer.elapsed() < 15000)
            QTest::qWait(50);
        QCOMPARE(task["status"].toString(), QString("cancelled"));
        QCOMPARE(data(processCall(process, "get_app_state"))["calculation"].toObject()["state"].toString(),
                 QString("cancelled"));
        process.closeWriteChannel();
        QVERIFY(process.waitForFinished(10000));
    }
    void guiExecutionGuard() {
        QTemporaryDir jobs;
        MainWindow w;
        Document water; // Execution settings are checked with a valid calculation.
        placeTemplate(water, findTemplate("skeleton:water"), Vec::Zero());
        w.loadDocument(water);
        w.show();
        McpGui gui(w);
        McpServer s(gui.editor());
        // The program, launcher and environment controls cannot be operated over MCP.
        QVERIFY(
            failed(change(s, "ui_set_value", {{"target", "execution_executable"}, {"value", "/bin/sh"}})));
        QVERIFY(failed(change(s, "ui_activate", {{"target", "executionAddEnvironment"}})));
        // Preferences set the defaults of new documents, including the executable: user only.
        QVERIFY(failed(change(s, "ui_activate", {{"target", "preferencesAction"}})));
        const auto listed = data(call(
            s, "get_ui", scoped(s, {{"query", "execution_executable"}, {"includeHidden", true}})))["items"]
                                .toArray();
        QVERIFY(!listed.isEmpty());
        QVERIFY(listed[0].toObject()["blocked"].toString().contains("cannot be changed over MCP"));
        QVERIFY(!failed(change(
            s, "set_execution",
            {{"settings", QJsonObject{{"mode", "direct"}, {"job_root", jobs.path()}}}, {"preview", false}})));
        // A project loaded over MCP may name another program; MCP cannot run it.
        auto project = w.document();
        const auto fake = QCoreApplication::applicationDirPath() + "/fake_nwchem" EXE;
        setExecutionSetting(project, "executable", fake);
        QVERIFY(!failed(change(s, "import_document",
                               {{"format", "project"},
                                {"text", QString::fromUtf8(QJsonDocument(project.project()).toJson())},
                                {"preview", false}})));
        const QJsonValue refused = data(change(s, "calculation", {{"action", "start"}}))["commandId"];
        QJsonObject command;
        QTRY_COMPARE((command = data(call(s, "get_ui_command", scoped(s, {{"commandId", refused}}))))["state"]
                         .toString(),
                     QString("failed"));
        QVERIFY(command["error"].toString().contains("MCPからはこの設定で実行できません"));
        QVERIFY(!data(call(s, "get_app_state", scoped(s)))["calculation"].toObject()["active"].toBool());
        // Nor when the user opens such a project (one MCP saved, for example): values read from files
        // count only once a person confirmed them.
        w.loadDocument(Document::fromProject(project.project()));
        const QJsonValue opened = data(change(s, "calculation", {{"action", "start"}}))["commandId"];
        QTRY_COMPARE((command = data(call(s, "get_ui_command", scoped(s, {{"commandId", opened}}))))["state"]
                         .toString(),
                     QString("failed"));
        QVERIFY(command["error"].toString().contains("MCPからはこの設定で実行できません"));
        // A person starting it confirms in a dialog that MCP can neither answer nor elicit.
        auto *start = w.findChild<QToolButton *>("runButton");
        QVERIFY(start && start->isEnabled());
        bool protectedDialog = false;
        const auto answer = [&](QMessageBox::StandardButton button) {
            QTimer::singleShot(50, &w, [&, button] {
                auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
                QVERIFY(box);
                protectedDialog = box->property("mcpProtected").toBool();
                box->button(QMessageBox::Yes)->setObjectName("guardYes");
                QVERIFY(failed(change(s, "ui_activate", {{"target", "guardYes"}})));
                box->button(button)->click();
            });
        };
        answer(QMessageBox::No);
        start->click();
        QVERIFY(protectedDialog);
        QVERIFY(!data(call(s, "get_app_state", scoped(s)))["calculation"].toObject()["active"].toBool());
        answer(QMessageBox::Yes);
        start->click();
        QTRY_COMPARE(data(call(s, "get_app_state", scoped(s)))["calculation"].toObject()["state"].toString(),
                     QString("finished"));
        // Once a person accepted these settings, MCP may start runs with them.
        const QJsonValue accepted = data(change(s, "calculation", {{"action", "start"}}))["commandId"];
        QTRY_COMPARE(
            data(call(s, "get_ui_command", scoped(s, {{"commandId", accepted}})))["state"].toString(),
            QString("done"));
        QTRY_COMPARE(data(call(s, "get_app_state", scoped(s)))["calculation"].toObject()["state"].toString(),
                     QString("finished"));
    }
    void mcpEditsNeverBecomeTrusted() {
        QTemporaryDir jobs;
        MainWindow w;
        Document water; // Execution settings are checked with a valid calculation.
        placeTemplate(water, findTemplate("skeleton:water"), Vec::Zero());
        w.loadDocument(water);
        w.show();
        McpGui gui(w);
        McpServer s(gui.editor());
        QVERIFY(!failed(change(
            s, "set_execution",
            {{"settings", QJsonObject{{"mode", "direct"}, {"job_root", jobs.path()}}}, {"preview", false}})));
        const auto refused = [&] {
            const QJsonValue id = data(change(s, "calculation", {{"action", "start"}}))["commandId"];
            QJsonObject command;
            if (!QTest::qWaitFor([&] {
                    command = data(call(s, "get_ui_command", scoped(s, {{"commandId", id}})));
                    return command["state"] == "failed" || command["state"] == "done";
                }))
                return false;
            return command["error"].toString().contains("MCPからはこの設定で実行できません");
        };
        auto project = w.document();
        setExecutionSetting(project, "executable",
                            QCoreApplication::applicationDirPath() + "/fake_nwchem" EXE);
        // A person confirming an MCP candidate does not make the executable it carries trusted.
        QVERIFY(!failed(change(s, "import_document",
                               {{"format", "project"},
                                {"text", QString::fromUtf8(QJsonDocument(project.project()).toJson())},
                                {"preview", true}})));
        QVERIFY(w.hasCandidate());
        w.confirmCandidate();
        QCOMPARE(executionSettings(w.document())["executable"],
                 project.data()["nwchem_execution"].toObject()["executable"]);
        QVERIFY(refused());
        // Nor does undoing and redoing that edit.
        w.history()->undo();
        w.history()->redo();
        QVERIFY(refused());
        QVERIFY(!data(call(s, "get_app_state", scoped(s)))["calculation"].toObject()["active"].toBool());
    }
    void directoryRestriction() {
        QTemporaryDir allowed, outside;
        McpPolicy policy;
        policy.allowDirectory(allowed.path());
        const auto rejects = [&](const QString &path, const QString &base = {}) {
            try {
                policy.checkPath(path, base);
                return false;
            } catch (const std::exception &) {
                return true;
            }
        };
        QVERIFY(!rejects(allowed.filePath("new/sub/file.json")));
        QVERIFY(!rejects("relative.json", allowed.path()));
        QVERIFY(rejects(allowed.filePath("../escape.json")));
        QVERIFY(rejects(allowed.path() + "-sibling/file"));
        QVERIFY(rejects(outside.filePath("file.json")));
        // "~" is expanded as execution expands it, even when the base directory is allowed.
        QVERIFY(rejects("~/escape", allowed.path()));
        QVERIFY(rejects("~", allowed.path()));
#ifndef Q_OS_WIN // QFile::link makes .lnk shortcuts there, which the file system does not follow.
        QVERIFY(QFile::link(outside.path(), allowed.filePath("link")));
        QVERIFY(rejects(allowed.filePath("link/file.json")));
        QVERIFY(QFile::link(allowed.filePath("missing-target"), allowed.filePath("dangling")));
        QVERIFY(rejects(allowed.filePath("dangling")));
        // ".." after a link climbs from the link's target, so it is refused rather than removed as text.
        QVERIFY(QDir(outside.path()).mkdir("sub"));
        QVERIFY(QFile::link(outside.filePath("sub"), allowed.filePath("deep")));
        QVERIFY(rejects(allowed.filePath("deep/../escape.json")));
        QVERIFY(rejects("sub/../file.json", allowed.path()));
#endif
        McpServer server({}, policy);
        QVERIFY(!failed(change(
            server, "place_template",
            {{"templateId", "skeleton:water"}, {"position", QJsonArray{0, 0, 0}}, {"preview", false}})));
        const auto inside = allowed.filePath("water.molforma.json"),
                   copy = outside.filePath("water.molforma.json");
        QVERIFY(!failed(change(server, "save_file", {{"path", inside}})));
        QVERIFY(failed(change(server, "save_file", {{"path", copy}})));
#ifndef Q_OS_WIN
        QVERIFY(
            failed(change(server, "save_file", {{"path", allowed.filePath("link/water.molforma.json")}})));
#endif
        QVERIFY(!QFile::exists(copy));
        QVERIFY(QFile::copy(inside, copy));
        QVERIFY(failed(change(server, "open_file", {{"path", copy}, {"preview", false}})));
        QVERIFY(!failed(change(server, "open_file", {{"path", inside}, {"preview", false}})));
        QVERIFY(failed(
            change(server, "set_execution", {{"settings", QJsonObject{{"job_root", outside.path()}}}})));
        QVERIFY(failed(
            change(server, "set_execution",
                   {{"settings", QJsonObject{{"job_root", "~/molforma-escape"}}}, {"preview", false}})));
        QVERIFY(!failed(
            change(server, "set_execution",
                   {{"settings", QJsonObject{{"job_root", allowed.filePath("jobs")}}}, {"preview", false}})));
        QVERIFY(failed(
            change(server, "set_advanced", {{"settings", QJsonObject{{"scratch_dir", outside.path()}}}})));
#ifndef Q_OS_WIN
        // The file chosen in a result folder is checked too: a link there may lead out of it.
        {
            McpHeadless runtime(policy);
            McpServer results(runtime.editor(), policy);
            runtime.attach(results);
            const auto job = allowed.filePath("linked-job");
            QVERIFY(QDir().mkpath(job));
            writeFile(outside.filePath("output.out"),
                      "NWChem\nTotal SCF energy = -1.1\nTotal times  cpu: 1\n");
            QVERIFY(QFile::link(outside.filePath("output.out"), job + "/output.out"));
            const auto opened =
                change(results, "results_action", {{"action", "open_directory"}, {"path", job}});
            QVERIFY(failed(opened));
            QVERIFY(text(opened).contains("--mcp-allow-dir"));
        }
#endif
        QCOMPARE(data(call(server, "get_execution", scoped(server)))["policy"]
                     .toObject()["allowedDirectories"]
                     .toArray(),
                 QJsonArray{QFileInfo(allowed.path()).canonicalFilePath()});
        // GUI paths are checked before a command is queued; file dialogs only via ui_file_dialog.
        MainWindow w;
        w.show();
        McpGui gui(w, policy);
        McpServer s(gui.editor(), policy);
        QVERIFY(failed(change(s, "results_action", {{"action", "open_file"}, {"path", copy}})));
        QVERIFY(failed(change(s, "history_action", {{"action", "scan"}, {"path", outside.path()}})));
        QVERIFY(failed(call(s, "capture_screenshot", scoped(s, {{"path", outside.filePath("view.png")}}))));
        QVERIFY(!QFile::exists(outside.filePath("view.png")));
        QVERIFY(failed(change(s, "ui_activate", {{"target", "historyBrowse"}})));
        QFileDialog dialog(&w, "MCP test", allowed.path());
        dialog.setOption(QFileDialog::DontUseNativeDialog);
        dialog.setObjectName("testDialog");
        dialog.show();
        QVERIFY(failed(change(s, "ui_set_value", {{"target", "fileNameEdit"}, {"value", copy}})));
        QVERIFY(failed(
            change(s, "ui_file_dialog", {{"target", "testDialog"}, {"path", copy}, {"accept", true}})));
        QVERIFY(dialog.isVisible());
        const QJsonValue accepted = data(change(s, "ui_file_dialog",
                                                {{"target", "testDialog"},
                                                 {"path", allowed.filePath("chosen.txt")},
                                                 {"accept", true}}))["commandId"];
        QTRY_COMPARE(
            data(call(s, "get_ui_command", scoped(s, {{"commandId", accepted}})))["state"].toString(),
            QString("done"));
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        // GUI actions that reach a path without a file dialog are checked too.
        const auto refusedOverMcp = [&](const QString &target) {
            // The outcome is shown in a modal message box; answer it from inside its event loop.
            bool seen = false, refused = false;
            QTimer poll;
            poll.setInterval(10);
            connect(&poll, &QTimer::timeout, &w, [&] {
                if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                    seen = true;
                    refused = box->text().contains("--mcp-allow-dir");
                    box->done(QMessageBox::Ok);
                }
            });
            poll.start();
            if (failed(change(s, "ui_activate", {{"target", target}})))
                return true;
            return QTest::qWaitFor([&] { return seen; }) && refused;
        };
        // Ctrl+S writes to the opened project path.
        const auto kept = outside.filePath("kept.molforma.json");
        QVERIFY(QFile::copy(inside, kept));
        w.loadPath(kept);
        QFile keptFile(kept);
        QVERIFY(keptFile.open(QIODevice::ReadOnly));
        const auto keptBytes = keptFile.readAll();
        keptFile.close();
        QVERIFY(!failed(change(
            s, "place_template",
            {{"templateId", "skeleton:water"}, {"position", QJsonArray{5, 0, 0}}, {"preview", false}})));
        for (auto *a : w.findChildren<QAction *>())
            if (a->text() == "プロジェクトを保存")
                a->setObjectName("testSaveProject");
        QVERIFY(refusedOverMcp("testSaveProject"));
        QVERIFY(keptFile.open(QIODevice::ReadOnly));
        QCOMPARE(keptFile.readAll(), keptBytes);
        keptFile.close();
        // History buttons act on the selected job folder, which the person listed outside the limit.
        auto job = w.document();
        setExecutionSetting(job, "job_root", outside.filePath("jobs"));
        const auto bundle = saveExecutionBundle(job, outside.path()).directory;
        auto *history = w.findChild<HistoryPanel *>();
        QVERIFY(history);
        history->selectDirectory(bundle);
        QTRY_COMPARE(history->selectedDirectory(), bundle);
        for (const auto &target : {"historyTrash", "historyReuse", "historyFolder"})
            QVERIFY2(refusedOverMcp(target), target);
        QVERIFY(QFileInfo(bundle).isDir());
        // The memo of a job is written into its folder as it is typed: the field is marked while it
        // shows a job outside the limit (as the job is shown, not during a request), and MCP may not
        // type there.
        auto *memo = w.findChild<QPlainTextEdit *>("historyMemo");
        QVERIFY(memo);
        QVERIFY(memo->property("mcpPath").toBool());
        const auto typed = change(s, "ui_set_value", {{"target", "historyMemo"}, {"value", "note"}});
        QVERIFY(failed(typed));
        QVERIFY2(text(typed).contains("--mcp-allow-dir"), qPrintable(text(typed)));
        QVERIFY(!QFileInfo::exists(bundle + "/memo.txt"));
        setExecutionSetting(job, "job_root", allowed.filePath("jobs"));
        const auto within = saveExecutionBundle(job, allowed.path()).directory;
        history->selectDirectory(within);
        QTRY_COMPARE(history->selectedDirectory(), within);
        QVERIFY(!memo->property("mcpPath").toBool());
    }
    void tasksCancelQueuedGuiCommand() {
        MainWindow w;
        McpGui gui(w);
        McpServer s(gui.editor());
        QPushButton button("Count", &w);
        button.setObjectName("cancelTarget");
        int clicks = 0;
        connect(&button, &QPushButton::clicked, &w, [&] { ++clicks; });
        const auto caps = clientCapabilities(false, true);
        const auto created = s.receive(capable(
            "tools/call",
            {{"name", "ui_activate"}, {"arguments", scoped(s, {{"target", "cancelTarget"}}, true)}},
            caps))["result"]
                                 .toObject();
        QCOMPARE(created["resultType"].toString(), QString("task"));
        // The command is withdrawn before the event loop runs it.
        QCOMPARE(s.receive(capable("tasks/cancel", {{"taskId", created["taskId"]}}, caps))["result"]
                     .toObject()["resultType"]
                     .toString(),
                 QString("complete"));
        QTest::qWait(50);
        QCOMPARE(clicks, 0);
        QCOMPARE(s.receive(capable("tasks/get", {{"taskId", created["taskId"]}}, caps))["result"]
                     .toObject()["status"]
                     .toString(),
                 QString("cancelled"));
        // Cancelling finished work changes nothing.
        const auto done = s.receive(capable(
            "tools/call",
            {{"name", "ui_activate"}, {"arguments", scoped(s, {{"target", "cancelTarget"}}, true)}},
            caps))["result"]
                              .toObject();
        QTRY_COMPARE(clicks, 1);
        s.receive(capable("tasks/cancel", {{"taskId", done["taskId"]}}, caps));
        QCOMPARE(s.receive(capable("tasks/get", {{"taskId", done["taskId"]}}, caps))["result"]
                     .toObject()["status"]
                     .toString(),
                 QString("completed"));
    }
    void resourcesForMentions() {
        McpServer server;
        const auto document = "molforma://documents/" + server.documentId();
        QStringList uris;
        for (const auto &r :
             server.receive(message("resources/list"))["result"].toObject()["resources"].toArray())
            uris << r.toObject()["uri"].toString();
        QCOMPARE(uris, QStringList({document, document + "/xyz", document + "/nwchem"}));
        // An empty document has no valid NWChem input.
        QCOMPARE(server.receive(message("resources/read", {{"uri", document + "/nwchem"}}))["error"]
                     .toObject()["code"]
                     .toInt(),
                 -32603);
        QVERIFY(!failed(change(
            server, "place_template",
            {{"templateId", "skeleton:water"}, {"position", QJsonArray{0, 0, 0}}, {"preview", false}})));
        QCOMPARE(
            resourceText(server, document + "/xyz"),
            data(call(server, "export_document", scoped(server, {{"format", "xyz"}})))["text"].toString());
        QVERIFY(resourceText(server, document + "/nwchem").contains("geometry"));
        QCOMPARE(server.receive(message("resources/read", {{"uri", "molforma://app/state"}}))["error"]
                     .toObject()["code"]
                     .toInt(),
                 -32602);
        // Both runtimes expose the calculation output and result views.
        MainWindow w;
        McpGui gui(w);
        McpServer s(gui.editor());
        McpHeadless runtime({});
        McpServer headless(runtime.editor());
        runtime.attach(headless);
        for (auto *runtimeServer : {&s, &headless}) {
            QStringList listed;
            for (const auto &r : runtimeServer->receive(message("resources/list"))["result"]
                                     .toObject()["resources"]
                                     .toArray())
                listed << r.toObject()["uri"].toString();
            for (const auto *uri :
                 {"molforma://app/state", "molforma://calculation/output", "molforma://calculation/stderr",
                  "molforma://results/summary", "molforma://results/log"})
                QVERIFY2(listed.contains(uri), uri);
            QVERIFY(resourceText(*runtimeServer, "molforma://calculation/stderr").contains("No calculation"));
            QVERIFY(QJsonDocument::fromJson(resourceText(*runtimeServer, "molforma://app/state").toUtf8())
                        .object()
                        .contains("calculation"));
            QVERIFY(resourceText(*runtimeServer, "molforma://calculation/output").contains("No calculation"));
            QVERIFY(
                QJsonDocument::fromJson(resourceText(*runtimeServer, "molforma://results/summary").toUtf8())
                    .object()
                    .contains("counts"));
            QCOMPARE(resourceText(*runtimeServer, "molforma://results/log"), QString("No result is loaded."));
        }
    }
    void resultDirectorySelection_data() {
        QTest::addColumn<QString>("mode");
        QTest::newRow("headless") << QString("--mcp");
        QTest::newRow("gui") << QString("--mcp-gui");
    }
    void resultDirectorySelection() {
        QFETCH(QString, mode);
        QTemporaryDir directory;
        const auto xyz = directory.filePath("structure.xyz");
        writeFile(xyz, "2\nhydrogen\nH 0 0 0\nH 0 0 .74\n");
        QProcess process;
        startProcess(process, mode);
        QVERIFY(process.waitForStarted());
        const auto open = [&] {
            const QJsonObject args{{"action", "open_directory"}, {"path", directory.path()}};
            return mode == "--mcp-gui" ? processCommand(process, "results_action", args)["state"] == "done"
                                       : !failed(processCall(process, "results_action", args, true));
        };
        const auto state = [&] { return data(processCall(process, "get_app_state"))["results"].toObject(); };
        QVERIFY(open());
        QTRY_COMPARE_WITH_TIMEOUT(state()["source"].toString(), xyz, 10000);
        QVERIFY(!state()["loading"].toBool());
        // output.out wins once present, and a failed reload keeps the previous result.
        const auto log = directory.filePath("output.out");
        writeFile(log, "NWChem\nTotal SCF energy = -1.1\nTotal times  cpu: 1\n");
        QVERIFY(open());
        QTRY_COMPARE_WITH_TIMEOUT(state()["source"].toString(), log, 10000);
        writeFile(log, "not a result\n");
        QVERIFY(open());
        QTRY_VERIFY_WITH_TIMEOUT(!state()["loading"].toBool(), 10000);
        QCOMPARE(state()["source"].toString(), log);
        process.closeWriteChannel();
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 0);
    }
    void headlessCalculationAndResults() {
        QTemporaryDir files;
        const auto modes = files.filePath("modes.molden");
        writeFile(modes, SyntheticModes);
        const auto launch = [&](QProcess &process, const QStringList &extra) {
            auto env = QProcessEnvironment::systemEnvironment();
            env.remove("DISPLAY");
            env.remove("WAYLAND_DISPLAY");
            env.insert("QT_QPA_PLATFORM", "nonexistent-platform-plugin");
            env.insert("XDG_CONFIG_HOME", files.filePath("settings"));
            env.insert("XDG_DATA_HOME", files.filePath("data"));
            env.insert("MOLFORMA_LANGUAGE", "ja"); // The messages checked here are Japanese.
            process.setProcessEnvironment(env);
            process.start(QCoreApplication::applicationDirPath() + "/molforma", QStringList{"--mcp"} + extra);
            return process.waitForStarted();
        };
        const auto fake = QCoreApplication::applicationDirPath() + "/fake_nwchem" EXE;
        const auto caps = clientCapabilities(false, true);
        QProcess process;
        QVERIFY(launch(process, {"--mcp-allow-execution-settings"}));
        QVERIFY(!failed(processCall(
            process, "import_document",
            {{"format", "xyz"}, {"text", "2\nH2\nH 0 0 0\nH 0 0 .74\n"}, {"preview", false}}, true)));
        QVERIFY(!failed(processCall(
            process, "set_execution",
            {{"settings",
              QJsonObject{{"mode", "direct"}, {"executable", fake}, {"job_root", files.filePath("jobs")}}},
             {"preview", false}},
            true)));
        const auto task = [&](const QString &tool, const QJsonObject &args) {
            process.write(message("tools/call", {{"name", "list_documents"}, {"arguments", QJsonObject{}}}) +
                          '\n');
            const auto doc = data(readReply(process))["documents"].toArray()[0].toObject();
            auto full = args;
            full["documentId"] = doc["documentId"];
            full["expectedRevision"] = doc["revision"];
            process.write(capable("tools/call", {{"name", tool}, {"arguments", full}}, caps) + '\n');
            const auto created = readReply(process)["result"].toObject();
            QJsonObject state;
            QElapsedTimer timer;
            timer.start();
            do {
                QTest::qWait(50);
                process.write(capable("tasks/get", {{"taskId", created["taskId"]}}, caps) + '\n');
                state = readReply(process)["result"].toObject();
            } while (state["status"] != "completed" && timer.elapsed() < 15000);
            return QJsonObject{{"created", created}, {"final", state}};
        };
        auto run = task("calculation", {{"action", "start"}});
        QCOMPARE(run["created"].toObject()["resultType"].toString(), QString("task"));
        const auto calculation = run["final"]
                                     .toObject()["result"]
                                     .toObject()["structuredContent"]
                                     .toObject()["app"]
                                     .toObject()["calculation"]
                                     .toObject();
        QCOMPARE(calculation["state"].toString(), QString("finished"));
        QVERIFY(QFileInfo::exists(calculation["directory"].toString() + "/input.nw"));
        process.write(message("resources/read", {{"uri", "molforma://calculation/output"}}) + '\n');
        QVERIFY(readReply(process)["result"]
                    .toObject()["contents"]
                    .toArray()[0]
                    .toObject()["text"]
                    .toString()
                    .contains("fake NWChem finished"));
        auto loaded = task("results_action", {{"action", "open_file"}, {"path", modes}});
        QCOMPARE(loaded["final"].toObject()["status"].toString(), QString("completed"));
        const auto parsed =
            data(processCall(process, "get_results", {{"section", "modes"}}))["items"].toArray();
        QCOMPARE(parsed.size(), 2);
        QCOMPARE(parsed[0].toObject()["frequency"].toDouble(), -100.0);
        QCOMPARE(data(processCall(process, "get_app_state"))["results"].toObject()["source"].toString(),
                 QFileInfo(modes).absoluteFilePath());
        // Headless loading reports the result like the viewer: its status and the brief summary.
        QVERIFY(
            data(processCall(process, "get_app_state"))["results"].toObject()["message"].toString().contains(
                "虚振動 1個（−10 cm⁻¹未満 1個）"));
        // A difference of CUBE files of one grid is written and loaded like a file.
        const QString cubeHead =
            "t\nc\n    1 0 0 0\n    2 1 0 0\n    2 0 1 0\n    2 0 0 1\n    1 1.0 0 0 0\n";
        writeFile(files.filePath("ab.cube"), (cubeHead + "1 2 3 4 5 6 7 8\n").toUtf8());
        writeFile(files.filePath("a.cube"), (cubeHead + "1 1 1 1 1 1 1 1\n").toUtf8());
        const QJsonArray terms{QJsonObject{{"path", files.filePath("ab.cube")}, {"factor", 1}},
                               QJsonObject{{"path", files.filePath("a.cube")}, {"factor", -1}}};
        const auto difference = files.filePath("difference.cube");
        loaded =
            task("results_action", {{"action", "combine_cubes"}, {"path", difference}, {"terms", terms}});
        QCOMPARE(loaded["final"].toObject()["status"].toString(), QString("completed"));
        QCOMPARE(data(processCall(process, "get_app_state"))["results"].toObject()["source"].toString(),
                 QFileInfo(difference).absoluteFilePath());
        QVERIFY(readFile(difference).contains(" 0.000000E+00  1.000000E+00\n  2.000000E+00"));
        // An existing file is replaced only when asked.
        QVERIFY(failed(processCall(process, "results_action",
                                   {{"action", "combine_cubes"}, {"path", difference}, {"terms", terms}})));
        QVERIFY(failed(processCall(process, "results_action",
                                   {{"action", "combine_cubes"},
                                    {"path", files.filePath("one.cube")},
                                    {"terms", QJsonArray{terms[0]}}})));
        process.closeWriteChannel();
        QVERIFY(process.waitForFinished(10000));
        // By default a headless server runs only nwchem/mpirun from PATH without overrides.
        QProcess strict;
        QVERIFY(launch(strict, {}));
        QVERIFY(
            failed(processCall(strict, "set_execution",
                               {{"settings", QJsonObject{{"executable", fake}}}, {"preview", false}}, true)));
        Document project;
        placeTemplate(project, findTemplate("skeleton:water"), Vec::Zero());
        setExecutionSetting(project, "executable", fake);
        setExecutionSetting(project, "mode", "direct");
        setExecutionSetting(project, "job_root", files.filePath("jobs"));
        QVERIFY(!failed(processCall(strict, "import_document",
                                    {{"format", "project"},
                                     {"text", QString::fromUtf8(QJsonDocument(project.project()).toJson())},
                                     {"preview", false}},
                                    true)));
        const auto refused = processCall(strict, "calculation", {{"action", "start"}}, true);
        QVERIFY(failed(refused));
        QVERIFY(text(refused).contains("--mcp-allow-execution-settings"));
        strict.closeWriteChannel();
        QVERIFY(strict.waitForFinished(10000));
        // The executable and launcher the user saved in Preferences are trusted and preset.
        {
            // MolForma.conf, or MolForma.ini on Windows (model/settings.h).
            QSettings saved(files.filePath(SettingsFormat == QSettings::IniFormat
                                               ? "settings/MolForma/MolForma.ini"
                                               : "settings/MolForma/MolForma.conf"),
                            QSettings::IniFormat);
            saved.setValue("execution/defaults",
                           QJsonDocument(QJsonObject{{"executable", fake},
                                                     {"mode", "direct"},
                                                     {"job_root", files.filePath("preferred-jobs")}})
                               .toJson(QJsonDocument::Compact));
        }
        QProcess preferred;
        QVERIFY(launch(preferred, {}));
        QCOMPARE(
            data(processCall(preferred, "get_execution"))["settings"].toObject()["executable"].toString(),
            fake);
        QVERIFY(!failed(processCall(
            preferred, "import_document",
            {{"format", "xyz"}, {"text", "2\nH2\nH 0 0 0\nH 0 0 .74\n"}, {"preview", false}}, true)));
        QVERIFY(!failed(processCall(preferred, "calculation", {{"action", "start"}}, true)));
        QTRY_COMPARE(
            data(processCall(preferred, "get_app_state"))["calculation"].toObject()["state"].toString(),
            QString("finished"));
        preferred.closeWriteChannel();
        QVERIFY(preferred.waitForFinished(10000));
    }
    void subprocess_data() {
        QTest::addColumn<QString>("mode");
        QTest::newRow("headless without Qt platform") << QString("--mcp");
        QTest::newRow("GUI") << QString("--mcp-gui");
    }
    void subprocess() {
        QFETCH(QString, mode);
        QProcess process;
        startProcess(process, mode);
        QVERIFY(process.waitForStarted());
        const auto request = message("server/discover", {}, "日本語-id");
        process.write(request.left(request.size() / 2));
        QVERIFY(process.waitForBytesWritten());
        QVERIFY(!process.waitForReadyRead(100));
        process.write(request.mid(request.size() / 2) + "\r\n");
        const auto reply = readReply(process);
        QVERIFY2(reply.contains("result"), process.readAllStandardError().constData());
        QCOMPARE(reply["id"].toString(), QString("日本語-id"));
        // Multiple lines, notifications and invalid JSON remain correctly framed.
        process.write(message("notifications/cancelled", {{"requestId", 1}}, QJsonValue::Undefined) + "\n" +
                      "{invalid}\n" + message("ping", {}, 42) + "\n");
        QCOMPARE(readReply(process)["error"].toObject()["code"].toInt(), -32700);
        QCOMPARE(readReply(process)["id"].toInt(), 42);
        process.write(message("tools/call", {{"name", "list_documents"}}, 43) + '\n');
        const auto documents = data(readReply(process))["documents"].toArray();
        QCOMPARE(documents.size(), 1);
        QJsonObject args{{"documentId", documents[0].toObject()["documentId"]},
                         {"expectedRevision", documents[0].toObject()["revision"]},
                         {"element", "He"},
                         {"position", QJsonArray{10, 10, 10}}};
        process.write(message("tools/call", {{"name", "add_atom"}, {"arguments", args}}, 44) + '\n');
        const auto added = readReply(process);
        QVERIFY2(!failed(added), QJsonDocument(added).toJson().constData());
        QVERIFY(data(added)["candidate"].isObject());
        process.write(message("tools/call",
                              {{"name", "history"},
                               {"arguments", QJsonObject{{"documentId", args["documentId"]},
                                                         {"expectedRevision", data(added)["revision"]},
                                                         {"action", "confirm"}}}},
                              45) +
                      '\n');
        const auto confirmed = readReply(process);
        QVERIFY(!failed(confirmed));
        QVERIFY(data(confirmed)["candidate"].isNull());
        QVERIFY(data(confirmed)["atomCount"].toInt() > 0);
        process.closeWriteChannel();
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitStatus(), QProcess::NormalExit);
        QCOMPARE(process.exitCode(), 0);
        QVERIFY(process.readAllStandardOutput().isEmpty());
    }
    void subprocessLimitsAndEof() {
        QProcess oversized;
        startProcess(oversized, "--mcp");
        QVERIFY(oversized.waitForStarted());
        oversized.write(QByteArray(McpStdioTransport::MaxMessageBytes + 1, 'x'));
        while (oversized.bytesToWrite() && oversized.state() == QProcess::Running)
            oversized.waitForBytesWritten(1000);
        QVERIFY(oversized.waitForFinished(10000));
        QCOMPARE(oversized.exitCode(), 1);
        QVERIFY(oversized.readAllStandardError().contains("8 MiB"));
        QProcess truncated;
        startProcess(truncated, "--mcp");
        QVERIFY(truncated.waitForStarted());
        QByteArray lines;
        for (int i = 0; i < 32; ++i)
            lines += message("ping", {}, i) + '\n';
        truncated.write(lines + "{truncated");
        truncated.closeWriteChannel();
        QVERIFY(truncated.waitForFinished(10000));
        QCOMPARE(truncated.exitCode(), 1);
        const auto output = truncated.readAllStandardOutput();
        QCOMPARE(output.count('\n'), 32);
        QVERIFY(truncated.readAllStandardError().contains("Truncated"));
    }
    void missingDesktopEnvironment() {
#ifdef Q_OS_LINUX
        auto env = QProcessEnvironment::systemEnvironment();
        for (const auto *name :
             {"DISPLAY", "WAYLAND_DISPLAY", "XDG_RUNTIME_DIR", "XAUTHORITY", "QT_QPA_PLATFORM"})
            env.remove(name);
        QProcess gui;
        gui.setProcessEnvironment(env);
        gui.start(QCoreApplication::applicationDirPath() + "/molforma", {"--mcp-gui"});
        QVERIFY(gui.waitForStarted());
        QVERIFY(gui.waitForFinished(10000));
        QCOMPARE(gui.exitStatus(), QProcess::NormalExit);
        QCOMPARE(gui.exitCode(), 1);
        QVERIFY(gui.readAllStandardOutput().isEmpty());
        const auto diagnostic = gui.readAllStandardError();
        QVERIFY(diagnostic.contains("requires a desktop display"));
        QVERIFY(diagnostic.contains("env_vars"));
        QVERIFY(diagnostic.contains("--mcp for headless"));

        QProcess headless;
        headless.setProcessEnvironment(env);
        headless.start(QCoreApplication::applicationDirPath() + "/molforma", {"--mcp"});
        QVERIFY(headless.waitForStarted());
        headless.write(message("server/discover") + '\n');
        QVERIFY(readReply(headless).contains("result"));
        headless.closeWriteChannel();
        QVERIFY(headless.waitForFinished(10000));
        QCOMPARE(headless.exitCode(), 0);
#endif
    }
    void phase3McpGuiHardening() {
        QTemporaryDir jobs;
        QVERIFY(jobs.isValid());
        MainWindow w;
        Document water;
        placeTemplate(water, findTemplate("skeleton:water"), Vec::Zero());
        w.loadDocument(water);
        w.show();
        {
            McpGui gui(w);
            McpServer s(gui.editor());

            // 1. Destroyed opaque handle returns "destroyed" error via tombstone registry.
            auto *tempBtn = new QPushButton("Temp", &w);
            tempBtn->setObjectName("tempDestroyBtn");
            tempBtn->show();
            const auto foundTemp =
                data(call(s, "get_ui", scoped(s, {{"query", "tempDestroyBtn"}})))["items"].toArray();
            QCOMPARE(foundTemp.size(), 1);
            const QString tempHandle = foundTemp[0].toObject()["target"].toString();
            delete tempBtn;
            QCoreApplication::processEvents();
            const auto afterDelete = call(s, "get_ui_item", scoped(s, {{"target", tempHandle}}));
            QVERIFY(failed(afterDelete));
            QVERIFY2(text(afterDelete).contains("destroyed"), qPrintable(text(afterDelete)));

            // 2. get_ui_item slices long text within McpPageBytes and sets accurate
            // nextOffset/textNextOffset.
            auto *bigEdit = new QPlainTextEdit(&w);
            bigEdit->setObjectName("bigTextControl");
            bigEdit->setPlainText(QString(60000, QLatin1Char('Z')));
            bigEdit->show();
            const auto textPage =
                data(call(s, "get_ui_item",
                          scoped(s, {{"target", "bigTextControl"}, {"offset", 0}, {"limit", 60000}})));
            QVERIFY(textPage["text"].toString().toUtf8().size() <= McpPageBytes);
            QCOMPARE(textPage["textLength"].toInt(), 60000);
            QCOMPARE(textPage["nextOffset"].toInt(), textPage["textNextOffset"].toInt());
            QVERIFY(textPage["nextOffset"].toInt() > 0 && textPage["nextOffset"].toInt() < 60000);
            delete bigEdit;

            // 3. mcpProtected dialogs are completely hidden from get_ui, get_ui_item and capture_screenshot,
            //    refused with protected reason on ui_activate, and unwound cleanly by closeActiveModals().
            QMessageBox box(QMessageBox::Warning, "Protected", "User only",
                            QMessageBox::Yes | QMessageBox::No, &w);
            box.setProperty("mcpProtected", true);
            box.button(QMessageBox::Yes)->setObjectName("secretProtectedBtn");
            bool checkedModal = false;
            QTimer::singleShot(30, &w, [&] {
                const auto ui = data(
                    call(s, "get_ui", scoped(s, {{"query", "secretProtectedBtn"}, {"includeHidden", true}})));
                QCOMPARE(ui["items"].toArray().size(), 0);
                QVERIFY(ui["activeModal"].toString().isEmpty());
                const auto itemResp = call(s, "get_ui_item", scoped(s, {{"target", "secretProtectedBtn"}}));
                QVERIFY(failed(itemResp));
                QVERIFY2(text(itemResp).contains("Unknown UI target"), qPrintable(text(itemResp)));
                const auto shotResp =
                    call(s, "capture_screenshot", scoped(s, {{"target", "secretProtectedBtn"}}));
                QVERIFY(failed(shotResp));
                const auto actResp = change(s, "ui_activate", {{"target", "secretProtectedBtn"}});
                QVERIFY(failed(actResp));
                QVERIFY2(text(actResp).contains("cannot operate"), qPrintable(text(actResp)));
                checkedModal = true;
                gui.closeActiveModals();
            });
            box.exec();
            QVERIFY(checkedModal);
        }

        // 4. Task generation correlation: a completed calculation task neither reverts to working nor
        //    cancels a newer running calculation.
        {
            McpPolicy allowExec;
            allowExec.allowExecutionSettings = true;
            McpGui gui2(w, allowExec);
            McpServer s2(gui2.editor(), allowExec);
            const QString fake = QCoreApplication::applicationDirPath() + "/fake_nwchem" EXE;
            QVERIFY(!failed(
                change(s2, "set_execution",
                       {{"settings",
                         QJsonObject{{"mode", "direct"}, {"executable", fake}, {"job_root", jobs.path()}}},
                        {"preview", false}})));
            const auto caps = clientCapabilities(false, true);
            const auto t1 = s2.receive(capable(
                "tools/call",
                {{"name", "calculation"}, {"arguments", scoped(s2, {{"action", "start"}}, true)}},
                caps))["result"]
                                .toObject();
            const QString t1Id = t1["taskId"].toString();
            QTRY_COMPARE_WITH_TIMEOUT(s2.receive(capable("tasks/get", {{"taskId", t1Id}}, caps))["result"]
                                          .toObject()["status"]
                                          .toString(),
                                      QString("completed"), 10000);
            // Start a second slow calculation while t1 is already completed.
            QVERIFY(!failed(
                change(s2, "set_execution",
                       {{"settings",
                         QJsonObject{{"environment", QJsonArray{QJsonObject{{"enabled", true},
                                                                            {"name", "MOLFORMA_FAKE_MODE"},
                                                                            {"value", "slow"}}}}}},
                        {"preview", false}})));
            const auto t2 = s2.receive(capable(
                "tools/call",
                {{"name", "calculation"}, {"arguments", scoped(s2, {{"action", "start"}}, true)}},
                caps))["result"]
                                .toObject();
            const QString t2Id = t2["taskId"].toString();
            QTRY_VERIFY(w.runSession().run().active());
            // t1 must remain completed and cancelling t1 must NOT cancel t2!
            QCOMPARE(s2.receive(capable("tasks/get", {{"taskId", t1Id}}, caps))["result"]
                         .toObject()["status"]
                         .toString(),
                     QString("completed"));
            s2.receive(capable("tasks/cancel", {{"taskId", t1Id}}, caps));
            QTest::qWait(50);
            QVERIFY(w.runSession().run().active());
            QCOMPARE(s2.receive(capable("tasks/get", {{"taskId", t2Id}}, caps))["result"]
                         .toObject()["status"]
                         .toString(),
                     QString("working"));
            // Cancelling t2 stops the slow calculation cleanly.
            s2.receive(capable("tasks/cancel", {{"taskId", t2Id}}, caps));
            QTRY_COMPARE_WITH_TIMEOUT(s2.receive(capable("tasks/get", {{"taskId", t2Id}}, caps))["result"]
                                          .toObject()["status"]
                                          .toString(),
                                      QString("cancelled"), 10000);
        }
    }
};
int main(int argc, char **argv) {
    if (const int code = resultWorkerMain(argc, argv); code >= 0)
        return code;
    QApplication app(argc, argv);
    McpTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "test_mcp.moc"
