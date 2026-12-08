// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "nwchem/nwchem_queue.h"
#include "nwchem/nwchem_run.h"
#include "ui/editor_context.h"
#include <QDialog>
class QCheckBox;
class QPushButton;
class QTableWidget;
namespace mf {
// Non-modal calculation queue manager dialog ("計算キュー").
class CalculationQueueDialog : public QDialog {
    Q_OBJECT
  public:
    CalculationQueueDialog(NwchemQueue &queue, NwchemRun &run, UiServices &uiContext,
                           QWidget *parent = nullptr);
  signals:
    void chainRequested();
    void stopRequested();

  private:
    NwchemQueue &queue;
    NwchemRun &run;
    UiServices &uiContext;
    QTableWidget *table = nullptr;
    QPushButton *resume = nullptr, *pause = nullptr, *stop = nullptr;
    QCheckBox *stopOnFailure = nullptr;
    QString selectedId() const;
    void refresh();
    void moveSelected(int direction);
};
} // namespace mf
