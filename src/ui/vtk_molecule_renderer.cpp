// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/vtk_molecule_renderer.h"
#include "ui/molecule_style.h"
#include <Eigen/Geometry>
#include <QOpenGLContext>
#include <QSurfaceFormat>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vtkActor.h>
#include <vtkCamera.h>
#include <vtkCellArray.h>
#include <vtkCellData.h>
#include <vtkFloatArray.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkGlyph3DMapper.h>
#include <vtkImageData.h>
#include <vtkNew.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <vtkRenderer.h>
#include <vtkSphereSource.h>
#include <vtkUnsignedCharArray.h>
#include <vtkWindowToImageFilter.h>

namespace mf {
namespace {
struct Mesh {
    vtkNew<vtkPolyData> data;
    vtkNew<vtkPolyDataMapper> mapper;
    vtkNew<vtkActor> actor;
    Mesh() {
        mapper->SetInputData(data);
        actor->SetMapper(mapper);
    }
};
void appendColor(vtkUnsignedCharArray *colors, const QColor &color) {
    const unsigned char rgb[] = {static_cast<unsigned char>(color.red()),
                                 static_cast<unsigned char>(color.green()),
                                 static_cast<unsigned char>(color.blue())};
    colors->InsertNextTypedTuple(rgb);
}
} // namespace

struct VtkMoleculeRenderer::State {
    vtkNew<vtkGenericOpenGLRenderWindow> window;
    vtkNew<vtkRenderer> renderer;
    vtkNew<vtkSphereSource> sphere;
    vtkNew<vtkPolyData> atoms;
    vtkNew<vtkGlyph3DMapper> atomMapper;
    vtkNew<vtkActor> atomActor;
    vtkNew<vtkFloatArray> radii;
    std::array<Mesh, 2> surfaces;
    Mesh plain, bonds, arrows; // Bonds that look the same from every side, and camera-facing ones.
    Mesh trace;                // The line of the backbone style.
    Mesh cartoon;              // Smooth 3D ribbons, arrows, tubes and nucleic acid rungs of cartoon style.
    bool bondsDirty = true, plainDirty = true, plainPositionsOnly = false;
    double atomScale = -1;
    Mat bondRotation = Mat::Zero();
    double bondScale = -1;
    Vec low = Vec::Zero(), high = Vec::Zero();
    Vec surfaceLow = Vec::Zero(), surfaceHigh = Vec::Zero();
    bool hasSurface = false;
    quint64 surfaceBuilds = 0;
    quint64 cartoonUploads = 0;

    void applyBackground(bool dark) {
        const QColor top = viewBackground(true, dark), bottom = viewBackground(false, dark);
        renderer->SetBackground(bottom.redF(), bottom.greenF(), bottom.blueF());
        renderer->SetBackground2(top.redF(), top.greenF(), top.blueF());
        renderer->SetGradientBackground(!dark);
    }

    void updateBounds(const MoleculeScene &scene) {
        bool have = hasSurface;
        low = hasSurface ? surfaceLow : Vec::Zero();
        high = hasSurface ? surfaceHigh : Vec::Zero();
        const int count = scene.document().atomCount();
        for (int i = 0; i < count; ++i) {
            const Vec pos = scene.atomPosition(i);
            if (!have) {
                low = high = pos;
                have = true;
            } else {
                low = low.cwiseMin(pos);
                high = high.cwiseMax(pos);
            }
        }
        for (const auto &v : scene.cartoonMesh().vertices) {
            if (!have) {
                low = high = v.position;
                have = true;
            } else {
                low = low.cwiseMin(v.position);
                high = high.cwiseMax(v.position);
            }
        }
    }
};

VtkMoleculeRenderer::VtkMoleculeRenderer(QWidget *parent)
    : QVTKOpenGLNativeWidget(parent), state(std::make_unique<State>()) {
    setObjectName("vtkMoleculeRenderer");
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
    auto format = defaultFormat();
    format.setSamples(0);
    format.setAlphaBufferSize(8);
    setFormat(format);
    auto &s = *state;
    s.window->SetMultiSamples(0);
    s.window->SetAlphaBitPlanes(1);
    s.window->AddRenderer(s.renderer);
    setRenderWindow(s.window);
    s.applyBackground(false);
    s.renderer->SetUseDepthPeeling(true);
    s.renderer->SetMaximumNumberOfPeels(16);
    s.renderer->SetOcclusionRatio(0.);
    s.renderer->SetUseFXAA(true);
    s.renderer->GetActiveCamera()->ParallelProjectionOn();
    s.sphere->SetRadius(1);
    s.sphere->SetThetaResolution(24);
    s.sphere->SetPhiResolution(16);
    s.radii->SetName("radius");
    s.atoms->GetPointData()->AddArray(s.radii);
    s.atomMapper->SetInputData(s.atoms);
    s.atomMapper->SetSourceConnection(s.sphere->GetOutputPort());
    s.atomMapper->SetScaleArray("radius");
    s.atomMapper->SetScaleModeToScaleByMagnitude();
    s.atomMapper->OrientOff();
    s.atomMapper->SetColorModeToDirectScalars();
    s.atomActor->SetMapper(s.atomMapper);
    s.atomActor->GetProperty()->SetAmbient(.3);
    s.atomActor->GetProperty()->SetDiffuse(.7);
    s.atomActor->GetProperty()->SetSpecular(.25);
    s.atomActor->GetProperty()->SetSpecularPower(24);
    s.renderer->AddActor(s.atomActor);
    for (int i = 0; i < 2; ++i) {
        auto *property = s.surfaces[i].actor->GetProperty();
        const QColor color = surfaceColor(i == 0);
        property->SetColor(color.redF(), color.greenF(), color.blueF());
        property->SetAmbient(.4);
        property->SetDiffuse(.6);
        property->SetOpacity(150. / 255);
        s.renderer->AddActor(s.surfaces[i].actor);
    }
    for (auto *mesh : {&s.plain, &s.bonds, &s.arrows, &s.trace}) {
        mesh->mapper->SetScalarModeToUseCellData();
        mesh->mapper->SetColorModeToDirectScalars();
        mesh->actor->GetProperty()->LightingOff();
        s.renderer->AddActor(mesh->actor);
    }
    s.plain.actor->GetProperty()->RenderLinesAsTubesOn();
    s.bonds.actor->GetProperty()->RenderLinesAsTubesOn();
    s.trace.actor->GetProperty()->RenderLinesAsTubesOn();
    s.cartoon.mapper->SetScalarModeToUsePointData();
    s.cartoon.mapper->SetColorModeToDirectScalars();
    auto *cartoonProp = s.cartoon.actor->GetProperty();
    cartoonProp->LightingOn();
    cartoonProp->SetInterpolationToPhong();
    cartoonProp->SetAmbient(.22);
    cartoonProp->SetDiffuse(.82);
    cartoonProp->SetSpecular(.35);
    cartoonProp->SetSpecularPower(32);
    s.renderer->AddActor(s.cartoon.actor);
}

VtkMoleculeRenderer::~VtkMoleculeRenderer() {
    // Release VTK resources while the Qt context and render-window adapter still exist.
    setRenderWindow(static_cast<vtkGenericOpenGLRenderWindow *>(nullptr));
}

void VtkMoleculeRenderer::setScene(const MoleculeScene &scene) {
    auto &s = *state;
    s.applyBackground(scene.darkBackground());
    const QString &style = scene.style();
    const auto &cartoon = scene.cartoonMesh();
    s.plain.actor->SetVisibility(style != "spacefill");
    s.bonds.actor->SetVisibility(style != "spacefill");
    s.arrows.actor->SetVisibility(style == "ball_and_stick" || style == "backbone");
    s.trace.actor->SetVisibility(style == "backbone");
    s.cartoon.actor->SetVisibility(style == "cartoon" && !cartoon.triangles.isEmpty());

    const auto &visible = scene.visibleSphereAtoms();
    const auto &colors = scene.colors();
    vtkNew<vtkPoints> points;
    points->SetDataTypeToDouble();
    points->SetNumberOfPoints(visible.size());
    vtkNew<vtkUnsignedCharArray> rgb;
    rgb->SetNumberOfComponents(3);
    rgb->SetNumberOfTuples(visible.size());
    for (int k = 0; k < visible.size(); ++k) {
        const int atomIndex = visible[k];
        const Vec pos = scene.atomPosition(atomIndex);
        points->SetPoint(k, pos.data());
        const QColor &color = colors[atomIndex];
        const unsigned char tuple[] = {static_cast<unsigned char>(color.red()),
                                       static_cast<unsigned char>(color.green()),
                                       static_cast<unsigned char>(color.blue())};
        rgb->SetTypedTuple(k, tuple);
    }
    s.atoms->SetPoints(points);
    s.atoms->GetPointData()->SetScalars(rgb);

    if (style == "cartoon" && !cartoon.triangles.isEmpty()) {
        const auto &cVerts = cartoon.vertices;
        const auto &cColors = scene.cartoonVertexColors();
        vtkNew<vtkPoints> cPoints;
        cPoints->SetDataTypeToDouble();
        cPoints->SetNumberOfPoints(cVerts.size());
        vtkNew<vtkFloatArray> cNormals;
        cNormals->SetNumberOfComponents(3);
        cNormals->SetNumberOfTuples(cVerts.size());
        vtkNew<vtkUnsignedCharArray> cRgb;
        cRgb->SetNumberOfComponents(3);
        cRgb->SetNumberOfTuples(cVerts.size());
        for (int i = 0; i < cVerts.size(); ++i) {
            const auto &v = cVerts[i];
            cPoints->SetPoint(i, v.position.data());
            cNormals->SetTuple3(i, v.normal.x(), v.normal.y(), v.normal.z());
            const QColor &col = cColors.value(i, QColor("#2ec73d"));
            const unsigned char tuple[] = {static_cast<unsigned char>(col.red()),
                                           static_cast<unsigned char>(col.green()),
                                           static_cast<unsigned char>(col.blue())};
            cRgb->SetTypedTuple(i, tuple);
        }
        vtkNew<vtkCellArray> cCells;
        cCells->AllocateEstimate(cartoon.triangles.size(), 3);
        for (const auto &tri : cartoon.triangles) {
            const vtkIdType ids[3] = {tri.a, tri.b, tri.c};
            cCells->InsertNextCell(3, ids);
        }
        s.cartoon.data->SetPoints(cPoints);
        s.cartoon.data->SetPolys(cCells);
        s.cartoon.data->GetPointData()->SetNormals(cNormals);
        s.cartoon.data->GetPointData()->SetScalars(cRgb);
        ++s.cartoonUploads;
    } else if (s.cartoon.data->GetNumberOfPoints() > 0) {
        s.cartoon.data->Initialize();
    }

    s.atomScale = -1;
    s.bondsDirty = s.plainDirty = true;
    s.plainPositionsOnly = false;
    s.updateBounds(scene);
}

void VtkMoleculeRenderer::setPositions(const MoleculeScene &scene) {
    if (scene.style() == "cartoon") {
        setScene(scene);
        return;
    }
    auto &s = *state;
    const auto &visible = scene.visibleSphereAtoms();
    auto *points = s.atoms->GetPoints();
    if (!points || points->GetNumberOfPoints() != visible.size()) {
        setScene(scene);
        return;
    }
    for (int k = 0; k < visible.size(); ++k) {
        const Vec pos = scene.atomPosition(visible[k]);
        points->SetPoint(k, pos.data());
    }
    points->Modified();
    s.bondsDirty = true;
    s.plainDirty = true;
    s.plainPositionsOnly = true;
    s.updateBounds(scene);
}

void VtkMoleculeRenderer::setSurface(const MoleculeScene &scene) {
    auto &s = *state;
    const auto &triangles = scene.surfaceTriangles();
    const auto &colors = scene.surfaceTriangleColors();
    std::array<vtkNew<vtkPoints>, 2> points;
    std::array<vtkNew<vtkCellArray>, 2> cells;
    std::array<vtkNew<vtkFloatArray>, 2> normals;
    std::array<vtkNew<vtkUnsignedCharArray>, 2> rgb;
    for (auto &color : rgb)
        color->SetNumberOfComponents(3);
    for (int i = 0; i < 2; ++i) {
        points[i]->SetDataTypeToDouble();
        normals[i]->SetNumberOfComponents(3);
    }
    s.hasSurface = false;
    // Triangles from the mesher share exact corner positions: give each position one point.
    struct Hash {
        size_t operator()(const std::array<double, 3> &p) const {
            const std::hash<double> h;
            return h(p[0]) ^ (h(p[1]) * 0x9e3779b97f4a7c15ULL) ^ (h(p[2]) * 0xc2b2ae3d27d4eb4fULL);
        }
    };
    std::array<std::unordered_map<std::array<double, 3>, vtkIdType, Hash>, 2> shared;
    for (int triangleIndex = 0; triangleIndex < triangles.size(); ++triangleIndex) {
        const auto &triangle = triangles[triangleIndex];
        Vec normal = (triangle.b - triangle.a).cross(triangle.c - triangle.a);
        const double length = normal.norm();
        if (!triangle.a.allFinite() || !triangle.b.allFinite() || !triangle.c.allFinite() ||
            !std::isfinite(length) || length <= 1e-20)
            continue;
        normal /= length;
        const int phase = triangle.positive ? 0 : 1;
        // Normals of the field at the corners shade the surface smoothly across the triangles; a
        // corner without one takes this triangle's normal and a point of its own.
        const std::array<std::pair<Vec, Vec>, 3> corners{
            std::pair{triangle.a, triangle.na}, {triangle.b, triangle.nb}, {triangle.c, triangle.nc}};
        vtkIdType indices[3];
        for (int i = 0; i < 3; ++i) {
            const auto &[point, smooth] = corners[i];
            const std::array<double, 3> key{point.x(), point.y(), point.z()};
            if (!smooth.isZero())
                if (const auto it = shared[phase].find(key); it != shared[phase].end()) {
                    indices[i] = it->second;
                    continue;
                }
            indices[i] = points[phase]->InsertNextPoint(point.data());
            const Vec n = smooth.isZero() ? normal : smooth;
            normals[phase]->InsertNextTuple3(n.x(), n.y(), n.z());
            if (!smooth.isZero())
                shared[phase].emplace(key, indices[i]);
            if (!s.hasSurface) {
                s.surfaceLow = s.surfaceHigh = point;
                s.hasSurface = true;
            }
            s.surfaceLow = s.surfaceLow.cwiseMin(point);
            s.surfaceHigh = s.surfaceHigh.cwiseMax(point);
        }
        cells[phase]->InsertNextCell(3, indices);
        const auto color =
            colors.size() == triangles.size() ? colors[triangleIndex] : surfaceColor(triangle.positive);
        const unsigned char tuple[]{static_cast<unsigned char>(color.red()),
                                    static_cast<unsigned char>(color.green()),
                                    static_cast<unsigned char>(color.blue())};
        rgb[phase]->InsertNextTypedTuple(tuple);
    }
    for (int i = 0; i < 2; ++i) {
        s.surfaces[i].mapper->SetScalarModeToUseCellData();
        s.surfaces[i].mapper->SetColorModeToDirectScalars();
        s.surfaces[i].data->GetCellData()->SetScalars(rgb[i]);
        s.surfaces[i].data->SetPoints(points[i]);
        s.surfaces[i].data->SetPolys(cells[i]);
        s.surfaces[i].data->GetPointData()->SetNormals(normals[i]);
    }
    ++s.surfaceBuilds;
    s.updateBounds(scene);
}

void VtkMoleculeRenderer::setSurfaceStyle(bool positive, bool negative, int opacity) {
    for (int i = 0; i < 2; ++i) {
        state->surfaces[i].actor->SetVisibility((i == 0 ? positive : negative) && opacity > 0);
        state->surfaces[i].actor->GetProperty()->SetOpacity(std::clamp(opacity, 0, 255) / 255.);
    }
}

void VtkMoleculeRenderer::setCamera(const ViewCamera &viewCamera, const MoleculeScene &scene) {
    auto &s = *state;
    const Mat &rotation = viewCamera.orientation;
    const Vec &center = viewCamera.center;
    const double scale = viewCamera.scale;
    const QPointF &pan = viewCamera.pan;

    const Vec target = center + rotation.transpose() * Vec(-pan.x() / scale, pan.y() / scale, 0);
    const double radius = (s.low - target).cwiseAbs().cwiseMax((s.high - target).cwiseAbs()).norm() + 50;
    const Vec eye = target + rotation.transpose() * Vec(0, 0, 2 * radius);
    const Vec up = rotation.transpose() * Vec::UnitY();
    auto *camera = s.renderer->GetActiveCamera();
    camera->SetFocalPoint(target.data());
    camera->SetPosition(eye.data());
    camera->SetViewUp(up.data());
    camera->SetParallelScale(std::max(1, height()) / (2 * scale));
    camera->SetClippingRange(.01, 4 * radius);

    const QString &style = scene.style();
    const auto &visible = scene.visibleSphereAtoms();
    const auto &sizes = scene.visibleSphereSizes();
    const auto &vdw = scene.vdw();
    const auto &colors = scene.colors();
    const auto &drawnBonds = scene.renderBonds();
    const auto &traceSegments = scene.traceSegments();

    // Large structures draw coarser spheres while they are small on the screen (edges of about 6 px):
    // most of a frame is their triangles. Up to 2000 atoms, and zoomed in, they keep 24 × 16.
    int segments = 24;
    if (visible.size() > 2000) {
        // By the largest sphere of the style (a van der Waals radius of about 2 Å).
        const double pixels =
            atomRadius(style, style == "wireframe" ? AtomSize::Unbonded : AtomSize::Heavy, scale, 2.);
        segments = std::clamp(int(std::ceil(2 * M_PI * pixels / 6)), 12, 24);
    }
    if (s.sphere->GetThetaResolution() != segments) {
        s.sphere->SetThetaResolution(segments);
        s.sphere->SetPhiResolution(segments * 2 / 3);
    }
    // The spheres in Å, from their sizes on the screen (molecule_style.h): those of spacefill do not
    // change with the scale, the others do.
    if (scale != s.atomScale && !(style == "spacefill" && s.atomScale > 0)) {
        s.radii->SetNumberOfValues(visible.size());
        for (int i = 0; i < visible.size(); ++i)
            s.radii->SetValue(i, atomRadius(style, sizes[i], scale, vdw.value(visible[i], 1.7)) / scale);
        s.radii->Modified();
        s.atomScale = scale;
    }
    const bool halves = halfBonds(style);
    s.bonds.actor->GetProperty()->SetLineWidth(bondWidth(style, scale) * devicePixelRatioF());
    s.plain.actor->GetProperty()->SetLineWidth(s.bonds.actor->GetProperty()->GetLineWidth());
    s.trace.actor->GetProperty()->SetLineWidth(traceWidth(scale) * devicePixelRatioF());

    struct Lines {
        vtkNew<vtkPoints> points;
        vtkNew<vtkCellArray> cells;
        vtkNew<vtkUnsignedCharArray> colors;
        Lines() {
            points->SetDataTypeToDouble();
            colors->SetNumberOfComponents(3);
        }
        void add(const Vec &a, const Vec &b, const QColor &color) {
            const vtkIdType indices[] = {points->InsertNextPoint(a.data()),
                                         points->InsertNextPoint(b.data())};
            cells->InsertNextCell(2, indices);
            appendColor(colors, color);
        }
        void show(Mesh &mesh) {
            mesh.data->SetPoints(points);
            mesh.data->SetLines(cells);
            mesh.data->GetCellData()->SetScalars(colors);
        }
    };
    const auto isPlain = [&](const MoleculeScene::DrawnBond &bond) {
        return halves || plainBond(*bond.style);
    };

    if (s.plainDirty) {
        vtkIdType expectedPlainPts = 0;
        for (const auto &bond : drawnBonds)
            if (isPlain(bond))
                expectedPlainPts += halves ? 4 : 2;
        vtkIdType expectedTracePts = 0;
        for (const auto &[a, b] : traceSegments)
            if (scene.traceSegmentVisible(a, b))
                expectedTracePts += 4;

        auto *plainPts = s.plain.data->GetPoints();
        auto *tracePts = s.trace.data->GetPoints();
        const bool canUpdateInPlace = s.plainPositionsOnly && plainPts &&
                                      plainPts->GetNumberOfPoints() == expectedPlainPts && tracePts &&
                                      tracePts->GetNumberOfPoints() == expectedTracePts;
        if (canUpdateInPlace) {
            vtkIdType idx = 0;
            for (const auto &bond : drawnBonds) {
                if (!isPlain(bond))
                    continue;
                const Vec a = scene.atomPosition(bond.a), b = scene.atomPosition(bond.b);
                if (halves) {
                    const Vec middle = (a + b) * 0.5;
                    plainPts->SetPoint(idx++, a.data());
                    plainPts->SetPoint(idx++, middle.data());
                    plainPts->SetPoint(idx++, middle.data());
                    plainPts->SetPoint(idx++, b.data());
                } else {
                    plainPts->SetPoint(idx++, a.data());
                    plainPts->SetPoint(idx++, b.data());
                }
            }
            plainPts->Modified();
            vtkIdType tIdx = 0;
            for (const auto &[a, b] : traceSegments) {
                if (!scene.traceSegmentVisible(a, b))
                    continue;
                const Vec from = scene.atomPosition(a), to = scene.atomPosition(b);
                const Vec middle = (from + to) * 0.5;
                tracePts->SetPoint(tIdx++, from.data());
                tracePts->SetPoint(tIdx++, middle.data());
                tracePts->SetPoint(tIdx++, middle.data());
                tracePts->SetPoint(tIdx++, to.data());
            }
            tracePts->Modified();
        } else {
            Lines fixed;
            for (const auto &bond : drawnBonds) {
                if (!isPlain(bond))
                    continue;
                const Vec a = scene.atomPosition(bond.a), b = scene.atomPosition(bond.b);
                if (halves) {
                    const Vec middle = (a + b) * 0.5;
                    fixed.add(a, middle, colors.value(bond.a));
                    fixed.add(middle, b, colors.value(bond.b));
                } else
                    fixed.add(a, b, bond.style->color);
            }
            fixed.show(s.plain);
            Lines trace;
            for (const auto &[a, b] : traceSegments) {
                if (!scene.traceSegmentVisible(a, b))
                    continue;
                const Vec from = scene.atomPosition(a), to = scene.atomPosition(b);
                const Vec middle = (from + to) * 0.5;
                trace.add(from, middle, colors.value(a));
                trace.add(middle, to, colors.value(b));
            }
            trace.show(s.trace);
        }
        s.plainDirty = false;
        s.plainPositionsOnly = false;
    }

    if (!s.bondsDirty && scale == s.bondScale && rotation == s.bondRotation)
        return;
    // Only the small camera-facing bond strokes change on rotation, never the isosurface.
    Lines facing;
    vtkNew<vtkPoints> arrowPoints;
    arrowPoints->SetDataTypeToDouble();
    vtkNew<vtkCellArray> arrowCells;
    vtkNew<vtkUnsignedCharArray> arrowColors;
    arrowColors->SetNumberOfComponents(3);
    for (const auto &bond : drawnBonds) {
        if (isPlain(bond))
            continue;
        const Vec pa = scene.atomPosition(bond.a), pb = scene.atomPosition(bond.b);
        const Vec delta = rotation * (pb - pa);
        const double length = std::hypot(delta.x(), delta.y());
        if (length * scale < 1)
            continue;
        const Vec normal = rotation.transpose() * Vec(-delta.y(), delta.x(), 0) / (length * scale);
        const auto &bstyle = *bond.style;
        const auto color = bstyle.color;
        for (const double offset : bstyle.offsets)
            facing.add(pa + normal * offset, pb + normal * offset, color);
        if (bstyle.dashed) {
            const Vec beside = normal * BondStyle::DashOffset;
            const int segs = std::clamp(int(length * scale / 7), 1, 256);
            for (int j = 0; j < segs; j += 2)
                facing.add(pa + (pb - pa) * (double(j) / segs) + beside,
                           pa + (pb - pa) * (double(j + 1) / segs) + beside, color);
        }
        if (bstyle.arrow) {
            const Vec head = pa + (pb - pa) * BondStyle::ArrowAt;
            const Vec back = head - rotation.transpose() * Vec(delta.x(), delta.y(), 0) *
                                        (BondStyle::ArrowLength / (length * scale));
            const Vec left = back + normal * BondStyle::ArrowHalfWidth,
                      right = back - normal * BondStyle::ArrowHalfWidth;
            const vtkIdType indices[] = {arrowPoints->InsertNextPoint(head.data()),
                                         arrowPoints->InsertNextPoint(left.data()),
                                         arrowPoints->InsertNextPoint(right.data())};
            arrowCells->InsertNextCell(3, indices);
            appendColor(arrowColors, color);
        }
    }
    facing.show(s.bonds);
    s.arrows.data->SetPoints(arrowPoints);
    s.arrows.data->SetPolys(arrowCells);
    s.arrows.data->GetCellData()->SetScalars(arrowColors);
    s.bondsDirty = false;
    s.bondRotation = rotation;
    s.bondScale = scale;
}

bool VtkMoleculeRenderer::draw() {
    if (!isValid())
        return false;
    state->window->Render();
    return true;
}

QImage VtkMoleculeRenderer::image(int scale, int background) {
    if (!isValid() || width() <= 0 || height() <= 0)
        return {};
    auto &s = *state;
    const auto capture = [&](const double *color) {
        const bool gradient = s.renderer->GetGradientBackground();
        double before[3];
        s.renderer->GetBackground(before);
        if (color) {
            s.renderer->GradientBackgroundOff();
            s.renderer->SetBackground(color[0], color[1], color[2]);
        }
        vtkNew<vtkWindowToImageFilter> filter;
        filter->SetInput(s.window);
        filter->SetScale(std::max(1, scale));
        filter->SetInputBufferTypeToRGB();
        filter->ReadFrontBufferOff();
        filter->ShouldRerenderOn();
        filter->Update();
        s.renderer->SetBackground(before);
        s.renderer->SetGradientBackground(gradient);
        auto *data = filter->GetOutput();
        if (!data)
            return QImage();
        int size[3] = {0, 0, 0};
        data->GetDimensions(size);
        const auto *pixels = static_cast<const unsigned char *>(data->GetScalarPointer());
        if (!pixels || size[0] <= 0 || size[1] <= 0)
            return QImage();
        QImage captured(size[0], size[1], QImage::Format_RGB888);
        for (int y = 0; y < size[1]; ++y) // VTK's rows go up.
            std::memcpy(captured.scanLine(size[1] - 1 - y), pixels + size_t(y) * size[0] * 3,
                        size_t(size[0]) * 3);
        return captured;
    };
    QImage result;
    if (background == 2) {
        // Post-process FXAA smears black/white backgrounds differently at edges, causing alpha haloing.
        const bool fxaa = s.renderer->GetUseFXAA();
        s.renderer->SetUseFXAA(false);
        const double black[] = {0, 0, 0}, white[] = {1, 1, 1};
        const auto dark = capture(black), light = capture(white);
        s.renderer->SetUseFXAA(fxaa);
        if (!dark.isNull() && dark.size() == light.size()) {
            result = QImage(dark.size(), QImage::Format_ARGB32_Premultiplied);
            for (int y = 0; y < dark.height(); ++y) {
                const auto *d = dark.constScanLine(y), *l = light.constScanLine(y);
                auto *out = reinterpret_cast<QRgb *>(result.scanLine(y));
                for (int x = 0; x < dark.width(); ++x, d += 3, l += 3) {
                    // Over black a pixel is a·c (already premultiplied); over white a·c + (1 − a).
                    const int alpha =
                        std::clamp(255 - ((l[0] - d[0]) + (l[1] - d[1]) + (l[2] - d[2])) / 3, 0, 255);
                    out[x] = qRgba(std::min<int>(alpha, d[0]), std::min<int>(alpha, d[1]),
                                   std::min<int>(alpha, d[2]), alpha);
                }
            }
        }
    } else {
        const double white[] = {1, 1, 1};
        const auto captured = capture(background == 1 ? white : nullptr);
        if (!captured.isNull())
            result = captured.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    }
    s.window->Render(); // The view as it was.
    return result;
}

quint64 VtkMoleculeRenderer::surfaceBuildCount() const {
    return state->surfaceBuilds;
}

quint64 VtkMoleculeRenderer::cartoonBuildCount() const {
    return state->cartoonUploads;
}

bool VtkMoleculeRenderer::depthPeelingUsed() const {
    return state->renderer->GetLastRenderingUsedDepthPeeling();
}

QPointF VtkMoleculeRenderer::screenPosition(const Vec &position) const {
    auto *r = state->renderer.Get();
    r->SetWorldPoint(position.x(), position.y(), position.z(), 1);
    r->WorldToDisplay();
    const auto *p = r->GetDisplayPoint();
    const auto *size = state->window->GetSize();
    return {p[0] * width() / std::max(1, size[0]), height() - p[1] * height() / std::max(1, size[1])};
}
} // namespace mf
