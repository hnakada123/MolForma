// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "results/result_summary.h"
#include "results/results.h"
#include <QScrollArea>
#include <QVector>
#include <functional>

class QLabel;

namespace mf {
struct ResultOverviewFile {
    QString label;
    QString key;
    bool current = false;
};

struct ResultOverviewTabLink {
    int index = -1;
    bool visible = false;
    QString text;
};

struct ResultOverviewContext {
    QVector<ResultModeKind> modeKinds;
    int pathPointCount = 0;
    QVector<ResultOverviewFile> files;
    std::function<ResultOverviewTabLink(const QString &tabKey)> tabOf;
};

// "概要" tab of the result viewer: summary cards, thermochemistry, notes, warnings, and sibling files.
class ResultOverviewView : public QScrollArea {
    Q_OBJECT
  public:
    explicit ResultOverviewView(QWidget *parent = nullptr);
    void setResult(const ResultData &data, const ResultOverviewContext &ctx);
    // Lightweight in-place update when only the displayed MOLDEN orbital changes.
    void updateSurfaceTile(const ResultData &data);

  signals:
    void tabRequested(int tabIndex);
    void fileEntryRequested(QString entryKey);

  private:
    QLabel *surfaceValue = nullptr;
    QLabel *surfaceCaption = nullptr;
    void setOverviewPage(QWidget *page);
};
} // namespace mf
