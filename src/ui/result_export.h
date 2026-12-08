// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "results/results.h"
#include "ui/figure_export.h"
#include <QString>
#include <QVector>
#include <functional>

class QWidget;

namespace mf {
class MoleculeView;
class UiServices;

// Asks where an animation of a result goes (file for GIF/MP4, folder for numbered PNGs).
QString askResultAnimationTarget(QWidget *parent, const AnimationOptions &options, const QString &name,
                                 const QString &folder);
// Interactive image export of the result 3D view; returns the saved path or empty when cancelled.
QString exportResultImage(QWidget *parent, UiServices &uiContext, MoleculeView *view, const QString &folder);
// Interactive trajectory export (GIF/MP4/PNG sequence); calls `showFrame(frameIndex)` before each render.
bool exportResultFrames(QWidget *parent, UiServices &uiContext, MoleculeView *view, const QString &folder,
                        const QVector<int> &frames, const std::function<void(int)> &showFrame,
                        QString *writtenTarget = nullptr);
// Interactive vibrational mode export (24 steps of one period: images or multi-frame XYZ).
bool exportResultMode(QWidget *parent, UiServices &uiContext, MoleculeView *view, const ResultData &data,
                      int modeIndex, double amplitude, bool images, const QString &folder,
                      const std::function<void(double phase)> &showPhase, QString *writtenTarget = nullptr);
} // namespace mf
