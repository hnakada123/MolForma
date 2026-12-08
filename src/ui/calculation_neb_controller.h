// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "results/result_loader.h"
#include <QJsonObject>
#include <QWidget>

class QLabel;
class QPushButton;

namespace mf {
class Document;
class EditorContext;
class UiServices;

// Owns the NEB endpoint row UI and cancellable log-loading lifecycle for CalculationPanel.
class CalculationNebController : public QWidget {
    Q_OBJECT
  public:
    CalculationNebController(EditorContext &editorContext, UiServices &uiContext, const bool &busyFlag,
                             QWidget *parent = nullptr);
    void refresh(const Document &d, const QJsonObject &settings);
    void setFromFile(const QString &path);
    void setFromResult();
    void setFromResultStructure(const Document &structure);
    void setFromCurrent();
    void swapEnds();
    bool loading() const {
        return loader.active();
    }
    void cancelLoad();

  signals:
    void loaded();
    void loadFailed(QString message);
    void resultStructureRequested();

  private:
    EditorContext &editorContext;
    UiServices &uiContext;
    const bool &busy;
    ResultLoader loader;
    quint64 loadRevision = 0;
    QLabel *endLabel = nullptr;
    QLabel *loadStatus = nullptr;
    QPushButton *cancelButton = nullptr;

    void applyEnd(const Document &end, bool fit, const QString &name);
    void handleLoadFailed(const QString &message);
};
} // namespace mf
