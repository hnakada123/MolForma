// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/result_export.h"
#include "foundation/files.h"
#include "foundation/i18n.h"
#include "results/result_presentation.h"
#include "ui/editor_context.h"
#include "ui/molecule_view.h"
#include <QDir>
#include <QFileDialog>
#include <cmath>

namespace mf {
QString askResultAnimationTarget(QWidget *parent, const AnimationOptions &options, const QString &name,
                                 const QString &folder) {
    if (options.format == "png")
        return QFileDialog::getExistingDirectory(parent, tr("連番画像の保存先"), folder);
    const auto suffix = options.format == "mp4" ? QString(".mp4") : QString(".gif");
    auto path = QFileDialog::getSaveFileName(parent, tr("動画を保存"), QDir(folder).filePath(name + suffix),
                                             options.format == "mp4" ? "MP4 (*.mp4)" : "GIF (*.gif)");
    if (!path.isEmpty() && !path.endsWith(suffix, Qt::CaseInsensitive))
        path += suffix;
    return path;
}

QString exportResultImage(QWidget *parent, UiServices &uiContext, MoleculeView *view, const QString &folder) {
    return exportViewImage(parent, uiContext, view->size(), view->devicePixelRatioF(),
                           tr("3D表示を画像で保存"), QDir(folder).filePath("result.png"),
                           [view](int scale, ImageBackground bg) { return view->renderImage(scale, bg); });
}

bool exportResultFrames(QWidget *parent, UiServices &uiContext, MoleculeView *view, const QString &folder,
                        const QVector<int> &frames, const std::function<void(int)> &showFrame,
                        QString *writtenTarget) {
    AnimationOptions options;
    if (!animationOptionsDialog(parent, uiContext, view->size(), options, 4, false,
                                view->devicePixelRatioF()))
        return false;
    const auto target = askResultAnimationTarget(parent, options, "path", folder);
    if (target.isEmpty())
        return false;
    uiContext.checkMcpPath(target);
    const bool written = writeAnimation(parent, target, "path", options, int(frames.size()), [&](int k) {
        showFrame(frames[k]);
        return view->renderImage(options.scale, options.background);
    });
    if (written && writtenTarget)
        *writtenTarget = target;
    return written;
}

bool exportResultMode(QWidget *parent, UiServices &uiContext, MoleculeView *view, const ResultData &data,
                      int modeIndex, double amplitude, bool images, const QString &folder,
                      const std::function<void(double phase)> &showPhase, QString *writtenTarget) {
    constexpr int steps = 24; // One period.
    const auto name = QString("mode%1_%2cm").arg(modeIndex + 1).arg(qRound(data.modes[modeIndex].frequency));
    if (images) {
        AnimationOptions options;
        if (!animationOptionsDialog(parent, uiContext, view->size(), options, 24, false,
                                    view->devicePixelRatioF()))
            return false;
        const auto target = askResultAnimationTarget(parent, options, name, folder);
        if (target.isEmpty())
            return false;
        uiContext.checkMcpPath(target);
        const bool written = writeAnimation(parent, target, name, options, steps, [&](int k) {
            showPhase(2 * M_PI * k / steps);
            return view->renderImage(options.scale, options.background);
        });
        if (written && writtenTarget)
            *writtenTarget = target;
        return written;
    }
    auto file = QFileDialog::getSaveFileName(parent, tr("振動をXYZで保存"), name + ".xyz", "XYZ (*.xyz)");
    if (file.isEmpty())
        return false;
    if (!file.endsWith(".xyz", Qt::CaseInsensitive))
        file += ".xyz";
    uiContext.checkMcpPath(file);
    QString text;
    for (int k = 0; k < steps; ++k) {
        auto frameText = resultModeGeometry(data, modeIndex, 2 * M_PI * k / steps, amplitude).xyz();
        auto lines = frameText.split('\n');
        if (lines.size() > 1)
            lines[1] = QString("%1 phase %2/%3").arg(name).arg(k).arg(steps);
        text += lines.join('\n');
        if (!text.endsWith('\n'))
            text += '\n';
    }
    writeFile(file, text.toUtf8());
    if (writtenTarget)
        *writtenTarget = file;
    return true;
}
} // namespace mf
