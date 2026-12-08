// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "io/document_storage.h"
#include "ui/editor_context.h"
#include <QObject>
#include <QStringList>
#include <functional>
class QMenu;
class QSettings;
class QUndoStack;
class QWidget;
namespace mf {
// Owns project file I/O, PDB/PubChem downloads, drag-and-drop routing, recent files,
// autosave/recovery and embedded manual sample installation for MainWindow.
class ProjectController : public QObject {
    Q_OBJECT
  public:
    struct Callbacks {
        std::function<void(const Document &)> loadDocument;
        std::function<void()> commitPendingSettings;
        std::function<void()> refreshTitle;
        std::function<void()> refreshAll;
        std::function<void(bool is3D)> orientView;
        std::function<void()> showMoleculeTab;
        std::function<void(const QString &)> openResultFile;
        std::function<void(const QString &)> openResultDirectory;
        std::function<void(const QString &)> loadPartFile;
    };
    ProjectController(QWidget *window, EditorContext &editorContext, UiServices &uiContext,
                      QSettings &settings, DocumentStorage &storage, QUndoStack &undo, Callbacks callbacks);
    void bindRecentMenu(QMenu *menu);
    QStringList recentFiles() const;
    void addRecent(const QString &path);
    void refreshRecent();
    bool confirmDiscard();
    void newDocument();
    void open();
    void loadPath(const QString &path, bool ask = true);
    bool save(bool as = false);
    void exportFile();
    void downloadPdb();
    void downloadPubchem();
    void openDropped(const QString &file);
    bool useSample(const QString &resource, const QString &target = {});
    void startAutosave();
    void autosave();
    void removeAutosave();
    void offerRecovery();

  private:
    QWidget *window = nullptr;
    EditorContext &editorContext;
    UiServices &uiContext;
    QSettings &settings;
    DocumentStorage &storage;
    QUndoStack &undo;
    Callbacks callbacks;
    QMenu *recentMenu = nullptr;
};
} // namespace mf
