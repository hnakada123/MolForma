// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/project_controller.h"
#include "editing/chemistry.h"
#include "foundation/files.h"
#include "foundation/i18n.h"
#include "io/babel_io.h"
#include "io/structure_io.h"
#include "model/geometry.h"
#include "model/settings.h"
#include "nwchem/nwchem_execution.h"
#include "ui/line_icons.h"
#include "ui/pdb_download.h"
#include "ui/pubchem.h"
#include "ui/structure_import.h"
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QUndoStack>
#include <QtWidgets>

namespace mf {
ProjectController::ProjectController(QWidget *owner, EditorContext &editorServices, UiServices &uiServices,
                                     QSettings &prefs, DocumentStorage &docStorage, QUndoStack &history,
                                     Callbacks cb)
    : QObject(owner), window(owner), editorContext(editorServices), uiContext(uiServices), settings(prefs),
      storage(docStorage), undo(history), callbacks(std::move(cb)) {}

void ProjectController::bindRecentMenu(QMenu *menu) {
    recentMenu = menu;
    refreshRecent();
}

QStringList ProjectController::recentFiles() const {
    return storage.recentFiles();
}

void ProjectController::addRecent(const QString &path) {
    storage.remember(path);
    refreshRecent();
}

void ProjectController::refreshRecent() {
    if (!recentMenu)
        return;
    recentMenu->clear();
    const auto list = recentFiles();
    for (int i = 0; i < list.size(); ++i) {
        const QFileInfo info(list[i]);
        auto *a = recentMenu->addAction(
            lineIcon("document"),
            QString("&%1 %2  —  %3").arg((i + 1) % 10).arg(info.fileName(), info.absolutePath()));
        a->setEnabled(info.isFile());
        a->setToolTip(list[i]);
        a->setProperty("mcpPath", true); // Blocked for MCP while --mcp-allow-dir restricts paths.
        connect(a, &QAction::triggered, this, [this, file = list[i]] {
            uiContext.safe([&] {
                if (confirmDiscard())
                    loadPath(file);
            });
        });
    }
    if (!list.isEmpty())
        recentMenu->addSeparator();
    auto *clear = recentMenu->addAction(lineIcon("eraser"), tr("一覧を消去"));
    clear->setEnabled(!list.isEmpty());
    connect(clear, &QAction::triggered, this, [this] {
        settings.remove(Preference::recentFiles);
        refreshRecent();
    });
}

bool ProjectController::confirmDiscard() {
    callbacks.commitPendingSettings();
    if (!editorContext.resolveCandidate())
        return false;
    if (undo.isClean())
        return true;
    const auto answer = QMessageBox::question(
        window, tr("未保存の変更"), tr("現在のプロジェクトを保存しますか？"),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
    if (answer == QMessageBox::Cancel)
        return false;
    return answer != QMessageBox::Save || save();
}

void ProjectController::newDocument() {
    if (!confirmDiscard())
        return;
    // A new, empty project like a freshly opened file: nothing to save until it is edited.
    Document next;
    applyExecutionPreferences(next);
    storage.setPath({});
    callbacks.loadDocument(next);
    removeAutosave();
    callbacks.orientView(false); // A new molecule starts from the front, whatever the last one was turned to.
    callbacks.showMoleculeTab();
    uiContext.showMessage(tr("新しい分子を作成しました。"), 4000);
}

void ProjectController::downloadPdb() {
    bool ok = false;
    const auto text =
        QInputDialog::getText(window, tr("PDBからダウンロード"),
                              tr("PDB ID（例: 7DMU）。RCSB PDBからmmCIFファイルをダウンロードして開きます。"),
                              QLineEdit::Normal, {}, &ok);
    if (!ok)
        return;
    const auto id = pdbId(text);
    if (id.isEmpty())
        fail(tr("PDB IDは4文字（例: 7DMU）か、pdb_00007dmu の形で指定してください。"));
    // Downloads stay in the cache, not among the user's files; over MCP, within its folders.
    const auto folder = QDir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation)).filePath("pdb");
    uiContext.checkMcpPath(QDir(folder).filePath(id + ".cif.gz"));
    if (!confirmDiscard())
        return;
    const auto path = mf::downloadPdb(window, id, folder);
    if (path.isEmpty())
        return;
    loadPath(path);
    uiContext.showMessage(
        tr("%1 をダウンロードして開きました（%2）。").arg(id, QDir::toNativeSeparators(path)), 8000);
}

void ProjectController::downloadPubchem() {
    bool ok = false;
    const auto text =
        QInputDialog::getText(window, tr("PubChemから取得"),
                              tr("化合物の名前またはCID（例: "
                                 "aspirin、2244）。PubChemから3D構造（ないときは2D構造から3D座標を生成）を"
                                 "取得して開きます。"),
                              QLineEdit::Normal, {}, &ok);
    if (!ok)
        return;
    const auto query = pubchemQuery(text);
    if (!query)
        fail(tr("化合物の名前またはCIDを入力してください。"));
    // Downloads stay in the cache, not among the user's files; over MCP, within its folders.
    const auto folder =
        QDir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation)).filePath("pubchem");
    uiContext.checkMcpPath(folder);
    if (!confirmDiscard())
        return;
    const auto record = mf::downloadPubchem(window, *query, folder);
    if (record.path.isEmpty())
        return;
    const auto shown = query->kind == "cid" ? "CID " + query->value : query->value;
    if (record.threeD) {
        loadPath(record.path);
        uiContext.showMessage(tr("%1 の3D構造をPubChemから取得して開きました。").arg(shown), 8000);
        return;
    }
    // No conformer: a new molecule from the SMILES of the 2D structure, as a candidate to confirm. Metals
    // (PubChem draws most complexes as separate ions) are left to the coordination builder or a crystal
    // structure.
    if (hasMetal(importStructure(record.path)))
        fail(tr("PubChemに %1 "
                "の3D構造がなく、金属を含むためSMILESから3D座標を作れません（PubChemの錯体の多くは"
                "イオンに分けて登録されています）。配位ビルダーで組み立てるか、結晶構造（CIF）を開いてくださ"
                "い。")
                 .arg(shown));
    const auto smiles = structureSmiles(record.path);
    Document next;
    applyExecutionPreferences(next);
    storage.setPath({});
    callbacks.loadDocument(next);
    removeAutosave();
    editorContext.runWorker("smiles", smiles);
    uiContext.showMessage(
        tr("PubChemに %1 の3D構造がないため、2D構造（%2）から3D座標を生成しています。").arg(shown, smiles),
        15000);
}

void ProjectController::open() {
    const QString p = QFileDialog::getOpenFileName(
        window, tr("分子を開く"), settings.value(Preference::directory).toString(),
        tr("分子 (*.molforma.json *.json *.xyz *.mol *.sdf *.mol2 *.cml "
           "*.pdb *.ent *.cif *.mmcif *.gz *.nw *.gjf *.com);;"
           "NWChem入力 (*.nw);;Gaussian入力 (*.gjf *.com);;すべて (*)"));
    if (p.isEmpty() || !confirmDiscard())
        return;
    loadPath(p);
}

void ProjectController::loadPath(const QString &p, bool ask) {
    uiContext.checkMcpPath(p); // Also for recent files and other menu paths reached over MCP.
    const auto base = editorContext.revision();
    const auto options = chooseStructureImport(window, p, ask);
    if (!options)
        return;
    StructureImport imported;
    try {
        imported = importChosenStructure(p, *options);
    } catch (const std::exception &e) {
        // Reading errors name the file (the messages themselves give the line where they can).
        fail(tr("%1 を読み込めません。\n%2").arg(QFileInfo(p).fileName(), QString::fromUtf8(e.what())));
    }
    auto next = imported.document;
    // What an NWChem input holds that MolForma did not take over, or the atoms of unknown elements that a PDB
    // or mmCIF entry has.
    if (ask)
        showImportNotes(window, p, imported.notes, true);
    if (base != editorContext.revision())
        fail(tr("読込中に分子が変更されました。読込をやり直してください。"));
    if (!p.endsWith(".json", Qt::CaseInsensitive))
        applyExecutionPreferences(next); // Structure files carry no execution settings.
    callbacks.loadDocument(next);
    storage.setPath(p.endsWith(".json", Qt::CaseInsensitive) ? p : "");
    settings.setValue(Preference::directory, QFileInfo(p).absolutePath());
    addRecent(p);
    callbacks.refreshTitle();
    // A three-dimensional structure is seen at an angle like in the result viewer, so atoms behind
    // each other along an axis stay visible; flat molecules keep the front view for editing.
    callbacks.orientView(isThreeDimensional(editorContext.document()));
}

bool ProjectController::save(bool as) {
    callbacks.commitPendingSettings();
    if (!editorContext.resolveCandidate())
        return false;
    QString p = storage.path();
    const auto &doc = editorContext.document();
    if (as || p.isEmpty())
        p = QFileDialog::getSaveFileName(
            window, tr("プロジェクトを保存"),
            p.isEmpty() ? (doc.isEmpty() ? QString("molecule") : doc.formula()) + ".molforma.json" : p,
            tr("MolFormaプロジェクト (*.molforma.json)"));
    if (p.isEmpty())
        return false;
    if (!p.endsWith(".json", Qt::CaseInsensitive))
        p += ".molforma.json";
    uiContext.checkMcpPath(p); // Ctrl+S reuses the project path without a file dialog.
    storage.save(doc, p);
    undo.setClean();
    addRecent(p);
    removeAutosave(); // Saved work needs no recovery copy.
    callbacks.refreshAll();
    return true;
}

void ProjectController::exportFile() {
    if (!editorContext.resolveCandidate())
        return;
    const QString p =
        QFileDialog::getSaveFileName(window, tr("構造を書き出す"), "molecule.xyz",
                                     tr("XYZ (*.xyz);;SDF (*.sdf);;MOL (*.mol);;Mol2 (*.mol2);;CML "
                                        "(*.cml);;PDB (*.pdb);;Gaussian入力 (*.gjf)"));
    if (p.isEmpty())
        return;
    uiContext.checkMcpPath(p);
    exportStructure(editorContext.document(), p);
}

bool ProjectController::useSample(const QString &resource, const QString &target) {
    const auto name = QFileInfo(resource).fileName();
    if (name.endsWith(".molforma-part.json")) {
        callbacks.loadPartFile(resource);
        uiContext.showMessage(tr("%1 をマイ部品に読み込みました。").arg(name), 5000);
        return true;
    }
    if (!confirmDiscard())
        return false;
    // A copy where the user keeps it, so that it is saved and calculated like any project.
    QString p = target;
    if (p.isEmpty()) {
        auto *parent = QApplication::activeModalWidget();
        p = QFileDialog::getSaveFileName(
            parent ? parent : window, tr("練習データを保存して開く"),
            QDir(settings.value(Preference::directory, QDir::homePath()).toString()).filePath(name),
            name.endsWith(".sdf") ? tr("構造ファイル (*.sdf)")
                                  : tr("MolFormaプロジェクト (*.molforma.json)"));
        if (p.isEmpty())
            return false;
    }
    uiContext.checkMcpPath(p);
    writeFile(p, readFile(resource));
    loadPath(p);
    return true;
}

void ProjectController::openDropped(const QString &file) {
    uiContext.checkMcpPath(file);
    const auto suffix = QFileInfo(file).suffix().toLower();
    // Calculation outputs and orbital/density files go to the result viewer.
    if (QStringList{"out", "log", "cube", "cub", "molden", "mld", "molde"}.contains(suffix)) {
        callbacks.openResultFile(file);
        return;
    }
    if (QFileInfo(file).isDir()) {
        callbacks.openResultDirectory(file);
        return;
    }
    if (confirmDiscard())
        loadPath(file);
}

void ProjectController::startAutosave() {
    storage.startAutosave();
}

void ProjectController::autosave() {
    try {
        storage.autosave(editorContext.document(), !undo.isClean());
    } catch (const std::exception &e) {
        uiContext.showMessage(tr("自動保存できません: %1").arg(QString::fromUtf8(e.what())), 8000);
    }
}

void ProjectController::removeAutosave() {
    storage.removeAutosave();
}

void ProjectController::offerRecovery() {
    for (const auto &copy : storage.recoverable()) {
        const auto &recovered = copy.document;
        const auto &origin = copy.origin;
        const auto &time = copy.time;
        QMessageBox box(QMessageBox::Question, tr("作業の復旧"),
                        tr("前回のMolFormaは正常に終了しませんでした。自動保存した作業があります。\n\n"
                           "保存日時: %1\n元のファイル: %2\n分子: %3（%4原子）\n\n復旧しますか？")
                            .arg(QDateTime::fromString(time, Qt::ISODate).toString("yyyy-MM-dd HH:mm:ss"),
                                 origin.isEmpty() ? tr("（未保存の新規プロジェクト）") : origin,
                                 recovered.formula())
                            .arg(recovered.atomCount()),
                        QMessageBox::NoButton, window);
        box.setTextFormat(Qt::PlainText);
        box.setObjectName("recoveryDialog");
        auto *restore = box.addButton(tr("復旧する"), QMessageBox::AcceptRole);
        auto *discard = box.addButton(tr("破棄する"), QMessageBox::DestructiveRole);
        box.addButton(tr("後で決める"), QMessageBox::RejectRole); // Keeps the copy for the next start.
        box.exec();
        if (box.clickedButton() == restore) {
            callbacks.loadDocument(recovered);
            storage.setPath({}); // Save explicitly; the recovered copy may differ from the original file.
            undo.resetClean();
            callbacks.refreshTitle();
            copy.discard();
            uiContext.showMessage(tr("自動保存から復旧しました。名前を付けて保存してください。"), 15000);
            return;
        }
        if (box.clickedButton() == discard)
            copy.discard();
    }
}
} // namespace mf
