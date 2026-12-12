// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "model/document.h"
#include "results/results.h"
#include "ui/molecule_scene.h"
#include "ui/view_camera.h"
#include <QImage>
#include <QVTKOpenGLNativeWidget.h>
#include <memory>

namespace mf {
// Retained VTK/OpenGL scene owned by the GUI thread. Shares molecular indexing and camera
// projection state with MoleculeView via MoleculeScene and ViewCamera.
class VtkMoleculeRenderer : public QVTKOpenGLNativeWidget {
  public:
    explicit VtkMoleculeRenderer(QWidget *parent);
    ~VtkMoleculeRenderer() override;
    void setScene(const MoleculeScene &scene);
    // Same visible atoms and topology at updated positions (move-drag preview, vibration or trajectory).
    void setPositions(const MoleculeScene &scene);
    void setSurface(const MoleculeScene &scene);
    void setSurfaceStyle(bool positive, bool negative, int opacity);
    void setCamera(const ViewCamera &camera, const MoleculeScene &scene);
    bool draw();
    // The scene `scale` times the size of the view (rendered in tiles), on its background or a uniform
    // one: transparent pixels come from two renderings, on black and on white.
    QImage image(int scale, int background); // 0: as shown, 1: white, 2: transparent.
    // Diagnostics also allow regression tests to detect accidental mesh reconstruction.
    quint64 surfaceBuildCount() const;
    quint64 cartoonBuildCount() const;
    bool depthPeelingUsed() const;
    QPointF screenPosition(const Vec &position) const;

  private:
    struct State;
    std::unique_ptr<State> state;
};
} // namespace mf
