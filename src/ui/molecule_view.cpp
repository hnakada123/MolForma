// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/molecule_view.h"
#include "foundation/i18n.h"
#include "ui/molecule_painter.h"
#include "ui/molecule_style.h"
#ifdef MOLFORMA_HAS_VTK
#include "ui/vtk_molecule_renderer.h"
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QSurfaceFormat>
#endif
#include <QApplication>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QScopedValueRollback>
#include <QShowEvent>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <functional>

namespace mf {
namespace {
class ViewOverlay : public QWidget {
  public:
    std::function<void(QPainter &)> draw;
    explicit ViewOverlay(QWidget *parent) : QWidget(parent) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setFocusPolicy(Qt::NoFocus);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        draw(painter);
    }
};
} // namespace

void MoleculeView::configureDefaultSurfaceFormat() {
#ifdef MOLFORMA_HAS_VTK
    auto format = QVTKOpenGLNativeWidget::defaultFormat();
    format.setSamples(0);
    format.setAlphaBufferSize(8);
    QSurfaceFormat::setDefaultFormat(format);
#endif
}

RendererChoice rendererChoice(const QVariant &stored) {
    return stored.toString() == "painter" ? RendererChoice::Painter : RendererChoice::Automatic;
}

MoleculeView::MoleculeView([[maybe_unused]] RendererChoice choice, QWidget *parent) : QWidget(parent) {
    setObjectName("moleculeView");
    setFocusPolicy(Qt::StrongFocus);
    setAcceptDrops(true);
    renderTimer.setSingleShot(true);
    connect(&renderTimer, &QTimer::timeout, this, &MoleculeView::renderScene);
#ifdef MOLFORMA_HAS_VTK
    const auto platform = QApplication::platformName();
    if (qEnvironmentVariable("MOLFORMA_RENDERER").toLower() != "painter" &&
        choice != RendererChoice::Painter && platform != "offscreen" && platform != "minimal") {
        // Probe before adding an OpenGL widget to the top-level window's composition path.
        QOpenGLContext context;
        context.setFormat(QVTKOpenGLNativeWidget::defaultFormat());
        QOffscreenSurface probe;
        if (context.create()) {
            probe.setFormat(context.format());
            probe.create();
            const auto version = context.format().version();
            if (version >= qMakePair(3, 2) && probe.isValid() && context.makeCurrent(&probe)) {
                context.doneCurrent();
                renderer = new VtkMoleculeRenderer(this);
                auto *layer = new ViewOverlay(this);
                layer->draw = [this](QPainter &p) { paintContents(p, true); };
                overlay = layer;
            }
        }
        if (!renderer) {
            qWarning("MolForma: OpenGL 3.2 is unavailable; using QPainter rendering.");
            fallback = true;
        }
    }
#endif
    rendererStatus = new QLabel(this);
    rendererStatus->setObjectName("rendererStatus");
    rendererStatus->setAttribute(Qt::WA_TransparentForMouseEvents);
    rendererStatus->setStyleSheet("QLabel { color: #52677c; background: rgba(248, 250, 252, 230); "
                                  "border: 1px solid #cbd5e1; border-radius: 5px; padding: 4px 8px; }");
    rendererStatus->move(12, 12);
    updateRendererStatus();
}

QString MoleculeView::rendererName() const {
    return renderer ? "vtk" : "painter";
}

void MoleculeView::updateRendererStatus() {
    // Only a fallback is worth a note on the picture; the renderer in use is in "MolFormaについて".
    rendererStatus->setText(renderer ? tr("描画: VTK（OpenGL）")
                                     : tr("描画: QPainter（CPU）· OpenGLを使えないため簡易表示"));
    rendererStatus->setToolTip(
        tr("OpenGL 3.2を使えないため、CPUで描画しています。表示は同じ内容で、大きな等値面は"
           "間引いて描きます。"));
    rendererStatus->setVisible(fallback && !renderer);
    rendererStatus->adjustSize();
    rendererStatus->raise();
}

void MoleculeView::scheduleRender() {
    if (renderer) {
        // Render before scheduling composition, so Qt does not first present the old 3D frame.
        if (!renderTimer.isActive())
            renderTimer.start(0);
    } else {
        update();
    }
}

// Selection, labels, monitors and markers are drawn over the 3D scene: they need no new frame of it.
void MoleculeView::scheduleOverlay() {
    if (renderer && overlay && !renderTimer.isActive())
        overlay->update();
    else
        scheduleRender();
}

void MoleculeView::renderNow() {
    renderTimer.stop();
    if (renderer) {
        renderScene();
        if (overlay)
            overlay->repaint(); // The labels and markers drawn over the scene.
    } else
        repaint();
}

QImage MoleculeView::renderImage(int factor, ImageBackground background) {
    factor = std::max(1, factor);
    // A figure: the editing marks left out while it is painted. Its pixels are those of the screen (the
    // view's size times the device pixel ratio) times the factor.
    const QScopedValueRollback keepFigure(figure, true);
    const QScopedValueRollback keepBackground(figureBackground, background);
    QImage image;
#ifdef MOLFORMA_HAS_VTK
    if (renderer && isVisible() && renderer->isValid()) {
        renderTimer.stop();
        renderScene();
        if (renderer && renderer->isValid()) {
            image = renderer->image(factor, background == ImageBackground::Screen  ? 0
                                            : background == ImageBackground::White ? 1
                                                                                   : 2);
            if (!image.isNull()) {
                QPainter p(&image);
                const double ratio = double(image.width()) / std::max(1, width());
                p.scale(ratio, ratio);
                paintContents(p, true);
            }
        }
    }
#endif
    if (image.isNull()) {
        const double dpr = devicePixelRatioF();
        const double ratio = dpr * factor;
        image = QImage(
            QSize(std::max(1, qRound(width() * dpr) * factor), std::max(1, qRound(height() * dpr) * factor)),
            QImage::Format_ARGB32_Premultiplied);
        image.fill(background == ImageBackground::Transparent ? Qt::transparent : Qt::white);
        QPainter p(&image);
        p.scale(ratio, ratio);
        paintContents(p, false);
    }
    return image;
}

void MoleculeView::setStyle(const QString &style) {
    scene.setStyle(style);
    moleculeDirty = true;
    scheduleRender();
}

void MoleculeView::setDarkBackground(bool dark) {
    if (scene.darkBackground() == dark)
        return;
    scene.setDarkBackground(dark);
    moleculeDirty = true;
    scheduleRender();
}

void MoleculeView::setHidden(const QSet<AtomId> &ids) {
    scene.setHidden(ids, selected, selectedIds);
    moleculeDirty = true;
    scheduleRender();
}

void MoleculeView::setHydrogenBonds(bool on) {
    scene.setHydrogenBonds(on);
    scheduleOverlay();
}

void MoleculeView::renderScene() {
#ifdef MOLFORMA_HAS_VTK
    if (!renderer || !isVisible())
        return;
    if (moleculeDirty) {
        renderer->setScene(scene);
        moleculeDirty = positionsDirty = false;
    } else if (positionsDirty) {
        renderer->setPositions(scene);
        positionsDirty = false;
    }
    if (surfaceDirty) {
        renderer->setSurface(scene);
        surfaceDirty = false;
    }
    renderer->setSurfaceStyle(scene.showPositiveSurface(), scene.showNegativeSurface(), scene.surfaceAlpha());
    renderer->setCamera(cam, scene);
    if (renderer->draw()) {
        overlay->update();
    } else {
        qWarning("MolForma: OpenGL widget initialization failed; using QPainter rendering.");
        fallback = true;
        delete overlay;
        overlay = nullptr;
        delete renderer;
        renderer = nullptr;
        updateRendererStatus();
        update();
    }
#endif
}

void MoleculeView::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
#ifdef MOLFORMA_HAS_VTK
    if (renderer) {
        renderer->setGeometry(rect());
        overlay->setGeometry(rect());
        overlay->raise();
    }
#endif
    rendererStatus->raise();
    scheduleRender();
}

void MoleculeView::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    if (cam.fitPending) // After the layout has given the newly shown tab its size.
        QTimer::singleShot(0, this, [this] {
            if (cam.fitPending && isVisible())
                fit();
        });
    scheduleRender();
}

void MoleculeView::setDocument(const Document &d) {
    const SceneChange change = scene.setDocument(d, selected, selectedIds, monitors);
    if (change == SceneChange::None)
        return;
    if (change == SceneChange::OverlayOnly) {
        scheduleOverlay();
        return;
    }
    // External document updates cancel any live move-drag preview so stale deltas are never emitted.
    if (dragStartedPreview) {
        dragStartedPreview = false;
        dragMoving.clear();
        dragFixed = false;
        pressedAtom = {};
    }
    if (change == SceneChange::PositionsOnly) {
        positionsDirty = true;
        scheduleRender();
        return;
    }
    moleculeDirty = true;
    scheduleRender();
}

void MoleculeView::setSelection(const AtomIds &ids) {
    selected = ids;
    selectedIds = QSet<AtomId>(ids.begin(), ids.end());
    scheduleOverlay();
}

void MoleculeView::setSurface(const QVector<SurfaceTriangle> &triangles, const QVector<QColor> &colors) {
    if (!scene.setSurface(triangles, colors))
        return;
    surfaceDirty = true;
    scheduleRender();
}

void MoleculeView::setSurfaceStyle(bool positive, bool negative, int opacity) {
    scene.setSurfaceStyle(positive, negative, opacity);
    scheduleRender();
}

Vec MoleculeView::angles() const {
    return cam.angles();
}

QPointF MoleculeView::project(const Vec &p) const {
    return cam.project(p, size());
}

Vec MoleculeView::worldPosition(const QPointF &p) const {
    return cam.worldPosition(p, size());
}

QPointF MoleculeView::atomScreenPosition(AtomId id) const {
    const int idx = scene.document().indexOf(id);
    if (idx < 0)
        return project(scene.document().atom(id).position);
    return project(scene.atomPosition(idx));
}

void MoleculeView::fit() {
    cam.fitPoints(scene.fitTargets(), size(), isVisible());
    scheduleRender();
}

void MoleculeView::keepInView() {
    if (cam.fitPending || !isVisible()) {
        fit();
        return;
    }
    const QRectF area = QRectF(rect()).adjusted(12, 12, -12, -12);
    const auto outside = [&](const Vec &p) { return !area.contains(project(p)); };
    bool fits = true;
    const auto &doc = scene.document();
    for (int i = 0; i < doc.atomCount(); ++i)
        fits &= !scene.shown(doc.atomAt(i)) || !outside(scene.atomPosition(i));
    for (const auto &q : doc.pointCharges())
        fits &= !outside(q.position);
    if (!fits)
        fit();
}

void MoleculeView::viewFrom(int axis) {
    setAngles(axis == 0 ? -90 : 0, axis == 1 ? 90 : 0, 0);
    fit();
    emit orientationChanged();
}

void MoleculeView::setAngles(double y, double p, double r) {
    cam.setAngles(y, p, r);
    scheduleRender();
}

AtomId MoleculeView::hitAtom(const QPointF &p) const {
    AtomId result;
    double front = -1e100;
    const auto &doc = scene.document();
    for (int i = 0; i < doc.atomCount(); ++i) {
        const auto &a = doc.atomAt(i);
        if (!scene.shown(a))
            continue;
        const double drawn = scene.sphereRadius(i, cam.scale);
        const double radius = scene.style() == "spacefill" ? scene.atomRadius(i, cam.scale)
                              : a.element == "H" ? (scene.hydrogensShown() ? std::max(10.0, drawn) : 6.0)
                                                 : std::max(14.0, drawn);
        const Vec pos = scene.atomPosition(i);
        const double dist = QLineF(project(pos), p).length();
        const double z = (cam.orientation * (pos - cam.center)).z();
        if (dist <= radius && z > front) {
            front = z;
            result = a.id;
        }
    }
    return result;
}

const Bond *MoleculeView::hitBond(const QPointF &p) const {
    if (scene.style() == "spacefill")
        return nullptr;
    const auto &doc = scene.document();
    const auto &bondEnds = scene.bondIndices();
    const Bond *result = nullptr;
    double bestZ = -1e100;
    double bestDist = 8.0;
    for (int i = 0; i < doc.bonds().size(); ++i) {
        const auto [ai, bi] = bondEnds.value(i, {-1, -1});
        if (ai < 0 || bi < 0)
            continue;
        const auto &a = doc.atomAt(ai), &c = doc.atomAt(bi);
        if (!bondShown(a, c, scene.hydrogensShown()) || !scene.shown(a) || !scene.shown(c))
            continue;
        const Vec pa = scene.atomPosition(ai), pc = scene.atomPosition(bi);
        const QPointF from = project(pa), to = project(pc), v = to - from;
        const double length = QPointF::dotProduct(v, v);
        if (length < 1)
            continue;
        const double t = std::clamp(QPointF::dotProduct(p - from, v) / length, 0.0, 1.0);
        const double dist = QLineF(p, from + t * v).length();
        if (dist >= 8.0)
            continue;
        const double z = (cam.orientation * (pa + (pc - pa) * t - cam.center)).z();
        if (!result || z > bestZ + 1e-6 || (std::abs(z - bestZ) <= 1e-6 && dist < bestDist)) {
            bestZ = z;
            bestDist = dist;
            result = &doc.bonds()[i];
        }
    }
    return result;
}

// The handles beside the molecule, where they are in the view now: the free sites of the coordination
// centers and, while an amino acid is placed, the termini of the residues that take one.
QVector<MoleculeView::Marker> MoleculeView::markerList() const {
    QVector<Marker> markers;
    const auto &doc = scene.document();
    for (const auto &c : doc.centers()) {
        const int atom = doc.indexOf(c.atom);
        if (atom < 0)
            continue;
        const Vec origin = scene.atomPosition(atom);
        for (int i = 0; i < c.sites.size(); ++i)
            if (!c.sites[i].occupied())
                markers << Marker{
                    project(origin + c.sites[i].direction * c.sites[i].distance), c.atom, {}, i, false};
    }
    if (aminoHandles)
        for (const auto &res : doc.residues())
            for (bool n : {true, false}) {
                const auto state = n ? res.nTerminal : res.cTerminal;
                if (state != TerminalState::Neutral && state != TerminalState::Charged)
                    continue;
                const int atom = doc.indexOf(res.atoms.value(n ? "N" : "C"));
                if (atom >= 0)
                    markers << Marker{
                        project(scene.atomPosition(atom)) + QPointF(n ? -38 : 38, -32), {}, res.id, -1, n};
            }
    return markers;
}

std::optional<MoleculeView::Marker> MoleculeView::hitMarker(const QPointF &p) const {
    const auto markers = markerList();
    for (int i = markers.size() - 1; i >= 0; --i)
        if (QLineF(p, markers[i].point).length() < (markers[i].site < 0 ? 27 : 15))
            return markers[i];
    return std::nullopt;
}

void MoleculeView::paintEvent(QPaintEvent *) {
#ifdef MOLFORMA_HAS_VTK
    // QWidget::grab() can paint synchronously before the coalescing timer fires.
    if (renderer && renderer->isValid() && renderTimer.isActive()) {
        renderTimer.stop();
        renderScene();
    }
#endif
    if (renderer)
        return;
    QPainter p(this);
    paintContents(p, false);
}

void MoleculeView::paintContents(QPainter &p, bool overlayOnly) {
    SceneOverlayState state;
    state.selectedIds = selectedIds;
    state.labelMode = labelMode;
    state.showIndices = showIndices;
    state.figure = figure;
    state.figureBackground = figureBackground;
    state.emptyMessage = emptyMessage;
    if (!figure) {
        state.removedAtoms = removedAtoms;
        state.addedAtoms = addedAtoms;
        state.movedAtoms = movedAtoms;
        const auto ms = markerList();
        state.markers.reserve(ms.size());
        for (const auto &m : ms)
            state.markers << SceneMarker{m.point, m.center, m.residue, m.site, m.n};
    }
    state.monitors = monitors;
    state.overlayLines = overlayLines;
    state.arrows = arrows;
    state.boxing = boxing;
    state.boxRect = QRectF(press, last).normalized();
    state.palette = palette();
    state.font = font();
    if (overlayOnly)
        paintSceneOverlay(p, rect(), scene, cam, state);
    else
        paintSoftwareScene(p, rect(), scene, cam, state);
}

void MoleculeView::mousePressEvent(QMouseEvent *e) {
    setFocus();
    press = last = e->position();
    pressedButton = e->button();
    pressModifiers = e->modifiers();
    pressedAtom = hitAtom(press);
    dragging = false;
    boxing = false;
    dragStartedPreview = false;
    dragFixed = false;
    dragMoving.clear();
    dragAtoms.clear();
    if (scene.clearDragPreview()) {
        positionsDirty = true;
        scheduleRender();
    }
    if (tool == EditorTool::Move && pressedAtom.valid() && pressedButton == Qt::LeftButton &&
        !pressModifiers.testFlag(Qt::AltModifier))
        emit dragStarted(pressedAtom);
}

void MoleculeView::mouseMoveEvent(QMouseEvent *e) {
    if (pressedButton == Qt::NoButton)
        return;
    const QPointF delta = e->position() - last;
    if (QLineF(press, e->position()).length() > 4)
        dragging = true;
    if (dragging) {
        if (pressedButton == Qt::RightButton)
            cam.panBy(delta);
        else if (pressedButton == Qt::LeftButton &&
                 (pressModifiers & (Qt::ShiftModifier | Qt::ControlModifier)) && tool == EditorTool::Select)
            boxing = true;
        else if (tool != EditorTool::Move || !pressedAtom.valid() ||
                 pressModifiers.testFlag(Qt::AltModifier) || pressedButton == Qt::MiddleButton) {
            cam.rotateTrackball(delta);
            emit orientationChanged();
        } else if (pressedButton == Qt::LeftButton) {
            // Non-destructive drag preview: atoms follow the cursor through MoleculeScene's
            // preview offset without mutating the underlying Document.
            const auto &doc = scene.document();
            if (!dragStartedPreview) {
                dragStartedPreview = true;
                dragMoving.clear();
                for (int i = 0; i < doc.atomCount(); ++i)
                    if (dragAtoms.contains(doc.atomAt(i).id) || doc.atomAt(i).id == pressedAtom)
                        dragMoving << i;
                dragFixed = std::any_of(dragMoving.begin(), dragMoving.end(),
                                        [&](int i) { return doc.atomAt(i).fixed; });
                if (!dragFixed && !dragMoving.isEmpty())
                    scene.setDragPreview(dragMoving, worldPosition(e->position()) - worldPosition(press));
            } else if (!dragFixed && scene.hasDragPreview()) {
                scene.updateDragDelta(worldPosition(e->position()) - worldPosition(press));
            }
            positionsDirty = true;
        }
    }
    last = e->position();
    if (boxing)
        scheduleOverlay(); // Only the rectangle moved.
    else if (dragging)
        scheduleRender();
}

void MoleculeView::mouseReleaseEvent(QMouseEvent *e) {
    const auto button = pressedButton;
    pressedButton = Qt::NoButton;
    dragStartedPreview = false;
    dragMoving.clear();
    if (scene.clearDragPreview()) {
        positionsDirty = true;
        scheduleRender();
    }
    if (dragging) {
        if (boxing) {
            AtomIds ids;
            const auto box = QRectF(press, e->position()).normalized();
            const auto &doc = scene.document();
            for (int i = 0; i < doc.atomCount(); ++i) {
                const auto &a = doc.atomAt(i);
                if (scene.shown(a) && (scene.hydrogensShown() || a.element != "H") &&
                    box.contains(project(scene.atomPosition(i))))
                    ids << a.id;
            }
            emit rectangleSelected(ids, pressModifiers.testFlag(Qt::ControlModifier));
            boxing = false;
            scheduleOverlay();
        } else if (button == Qt::LeftButton && tool == EditorTool::Move && pressedAtom.valid() &&
                   !pressModifiers.testFlag(Qt::AltModifier))
            emit atomDragged(pressedAtom, worldPosition(e->position()) - worldPosition(press));
        return;
    }
    if (button == Qt::RightButton) {
        emit contextRequested(e->globalPosition().toPoint(), hitAtom(e->position()));
        return;
    }
    if (button != Qt::LeftButton)
        return;
    if (const auto m = hitMarker(e->position())) {
        if (m->site >= 0)
            emit siteClicked(m->center, m->site);
        else
            emit terminusClicked(m->residue, m->n);
        return;
    }
    const auto id = hitAtom(e->position());
    if (id.valid())
        emit atomClicked(id, e->modifiers());
    else if (const auto *b = hitBond(e->position()))
        emit bondClicked(b->a, b->b);
    else
        emit blankClicked(worldPosition(e->position()));
}

void MoleculeView::wheelEvent(QWheelEvent *e) {
    cam.zoomAt(e->position(), e->angleDelta().y(), size());
    scheduleRender();
    e->accept();
}

void MoleculeView::keyPressEvent(QKeyEvent *e) {
    if (QList<int>{Qt::Key_Delete, Qt::Key_Escape, Qt::Key_H, Qt::Key_1, Qt::Key_2, Qt::Key_3}.contains(
            e->key())) {
        emit shortcut(e->key());
        e->accept();
    } else
        QWidget::keyPressEvent(e);
}

void MoleculeView::dragEnterEvent(QDragEnterEvent *e) {
    if (e->mimeData()->hasFormat("application/x-molforma-template"))
        e->acceptProposedAction();
}

void MoleculeView::dropEvent(QDropEvent *e) {
    const QString key = QString::fromUtf8(e->mimeData()->data("application/x-molforma-template"));
    AtomId c;
    ResidueId res;
    int site = -1;
    bool n = false;
    if (const auto m = hitMarker(e->position())) {
        if (m->site >= 0) {
            c = m->center;
            site = m->site;
        } else {
            res = m->residue;
            n = m->n;
        }
    }
    emit templateDropped(key, hitAtom(e->position()), worldPosition(e->position()), c, site, res, n);
    e->acceptProposedAction();
}
} // namespace mf
