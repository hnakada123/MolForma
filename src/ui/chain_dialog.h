// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "nwchem/nwchem_queue.h"
#include "ui/editor_context.h"
#include <QDialog>
#include <functional>
class QComboBox;
namespace mf {
// Non-modal chained-calculation registration dialog ("前の計算から続けて登録").
class CalculationChainDialog : public QDialog {
    Q_OBJECT
  public:
    using EnqueueCallback = std::function<QStringList(const QString &from, const QString &structure,
                                                      const QStringList &steps, bool endFrequencies)>;
    CalculationChainDialog(EditorContext &editorContext, UiServices &uiContext, NwchemQueue &queue,
                           EnqueueCallback enqueueChain, QWidget *parent = nullptr);
  signals:
    void queueRequested();

  private:
    NwchemQueue &queue;
    QComboBox *source = nullptr;
    QComboBox *structure = nullptr;
    void refreshSources();
    void suggestStructure();
};
} // namespace mf
