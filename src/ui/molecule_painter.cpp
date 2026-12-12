// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/molecule_painter.h"
#include "foundation/i18n.h"
#include "model/geometry.h"
#include "ui/molecule_style.h"
#include "ui/theme.h"
#include <QFontMetrics>
#include <QHash>
#include <QLineF>
#include <QLinearGradient>
#include <QPainter>
#include <QPolygonF>
#include <QRadialGradient>
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace mf {
namespace {
struct LabelCandidate {
    QPointF center;
    double radius = 0.0;
    QString text;
    double z = 0.0;
    bool selected = false, hydrogen = false, metal = false;
    int atom = -1;
};

QString atomLabelText(const Atom &a, int index, bool showIndices) {
    const bool hydrogen = a.element == "H";
    QString label = a.isotope == 2 && hydrogen   ? "D"
                    : a.isotope == 3 && hydrogen ? "T"
                                                 : (a.isotope ? QString::number(a.isotope) : "") + a.element;
    if (showIndices)
        label += QString::number(index + 1);
    if (a.charge)
        label += QString("(%1%2)").arg(a.charge > 0 ? "+" : "").arg(a.charge);
    if (a.stereo == "R" || a.stereo == "S")
        label += " (" + a.stereo + ")";
    return label;
}

// Spatial-hash label placer: places selected atoms, coordination centers and front heavy atoms first,
// trying four corners around each atom while avoiding both already-placed labels and drawn spheres.
class LabelPlacer {
  public:
    void placeAndDraw(QPainter &p, QVector<LabelCandidate> &labels, const QVector<int> &visibleIndices,
                      const QVector<QPointF> &screen, const MoleculeScene &scene, double scale) {
        if (labels.isEmpty())
            return;
        std::stable_sort(labels.begin(), labels.end(), [](const LabelCandidate &a, const LabelCandidate &b) {
            if (a.selected != b.selected)
                return a.selected;
            if (a.metal != b.metal)
                return a.metal;
            if (a.hydrogen != b.hydrogen)
                return !a.hydrogen;
            return a.z > b.z;
        });

        const auto &doc = scene.document();
        QVector<std::pair<QPointF, double>> disks(doc.atomCount(), {QPointF(), 0.0});
        double maxRadius = 20.0;
        for (int idx : visibleIndices) {
            const auto &a = doc.atomAt(idx);
            const double radius =
                a.element == "H" && !scene.hydrogensShown() ? 4.0 : scene.atomRadius(idx, scale);
            disks[idx] = {screen[idx], radius};
            maxRadius = std::max(maxRadius, radius);
        }
        // Cell size scales with the largest drawn sphere (e.g., zoomed spacefill) so overlap checks stay
        // local.
        const double cell = std::max(40.0, maxRadius);
        QHash<QPoint, QVector<int>> grid;
        for (int idx : visibleIndices)
            grid[QPoint(int(std::floor(disks[idx].first.x() / cell)),
                        int(std::floor(disks[idx].first.y() / cell)))]
                << idx;

        const auto coversAtom = [&](const QRectF &box, int own) {
            const double reach = maxRadius;
            for (int x = int(std::floor((box.left() - reach) / cell));
                 x <= int(std::floor((box.right() + reach) / cell)); ++x)
                for (int y = int(std::floor((box.top() - reach) / cell));
                     y <= int(std::floor((box.bottom() + reach) / cell)); ++y)
                    for (int i : grid.value(QPoint(x, y))) {
                        if (i == own)
                            continue;
                        const auto &[center, radius] = disks[i];
                        const QPointF nearest(std::clamp(center.x(), box.left(), box.right()),
                                              std::clamp(center.y(), box.top(), box.bottom()));
                        if (QLineF(nearest, center).length() < radius)
                            return true;
                    }
            return false;
        };

        QVector<QRectF> placed;
        QHash<QPoint, QVector<int>> placedCells;
        const auto visitCells = [&](const QRectF &box, const auto &visit) {
            for (int x = int(std::floor(box.left() / cell)); x <= int(std::floor(box.right() / cell)); ++x)
                for (int y = int(std::floor(box.top() / cell)); y <= int(std::floor(box.bottom() / cell));
                     ++y)
                    if (visit(QPoint(x, y)))
                        return true;
            return false;
        };
        const auto coversLabel = [&](const QRectF &box) {
            return visitCells(box, [&](const QPoint &c) {
                const auto it = placedCells.constFind(c);
                return it != placedCells.cend() &&
                       std::any_of(it->begin(), it->end(), [&](int i) { return placed[i].intersects(box); });
            });
        };

        const auto metrics = p.fontMetrics();
        QHash<QString, QRectF> extents; // Most labels repeat ("C", "H"); measure each text once.
        p.setPen(scene.darkBackground() ? QColor("#e8eef4") : QColor("#20364b"));
        for (const auto &label : labels) {
            auto extent = extents.constFind(label.text);
            if (extent == extents.cend())
                extent = extents.insert(label.text, metrics.boundingRect(label.text));
            const QRectF text = *extent;
            const double r = label.radius;
            const QPointF corners[]{{r + 3, -r - 1},
                                    {r + 3, r + metrics.ascent()},
                                    {-r - 3 - text.width(), -r - 1},
                                    {-r - 3 - text.width(), r + metrics.ascent()}};
            std::optional<QPointF> chosen, fallback;
            for (const auto &corner : corners) {
                const QPointF at = label.center + corner;
                // Two pixels apart, so neighbouring labels never read as one ("H17N14").
                const QRectF box = text.translated(at).adjusted(-2, -1, 2, 1);
                if (coversLabel(box))
                    continue;
                if (!coversAtom(box, label.atom)) {
                    chosen = at;
                    break;
                }
                if (!fallback)
                    fallback = at;
            }
            if (!chosen)
                chosen = fallback;
            if (!chosen)
                continue;
            placed << text.translated(*chosen).adjusted(-2, -1, 2, 1);
            visitCells(placed.last(), [&](const QPoint &c) {
                placedCells[c] << int(placed.size()) - 1;
                return false;
            });
            p.drawText(*chosen, label.text);
        }
    }
};

bool drawEmptyBackground(QPainter &p, const QRect &rect, const MoleculeScene &scene,
                         const SceneOverlayState &state, bool overlayOnly) {
    const bool empty = scene.isEmpty();
    const bool darkScene = scene.darkBackground();
    const bool darkEmpty = empty && (darkScene || darkPalette(state.palette));
    if (darkEmpty) {
        if (!overlayOnly)
            p.fillRect(rect, darkScene ? viewBackground(true, true) : state.palette.color(QPalette::Base));
    } else if (!overlayOnly && (!state.figure || state.figureBackground == ImageBackground::Screen)) {
        if (darkScene) {
            p.fillRect(rect, viewBackground(true, true));
        } else {
            QLinearGradient bg(0, 0, 0, rect.height());
            bg.setColorAt(0, viewBackground(true));
            bg.setColorAt(1, viewBackground(false));
            p.fillRect(rect, bg);
        }
    }
    if (!empty)
        return false;
    p.setPen(darkScene   ? QColor("#b8c7d8")
             : darkEmpty ? state.palette.color(QPalette::PlaceholderText)
                         : QColor("#617487"));
    QFont f = state.font;
    f.setPointSize(16);
    p.setFont(f);
    p.drawText(rect.adjusted(20, 20, -20, -20), Qt::AlignCenter,
               state.emptyMessage.isEmpty()
                   ? tr("分子を作成\n\n左のパレットから原子・骨格を選び、\nこの画面をクリ"
                        "ックしてください。\n\n構造ファイル・SMILESも読み込めます。")
                   : state.emptyMessage);
    return true;
}

void drawAtomOverlayDecoration(QPainter &p, const Atom &a, int index, const QPointF &pos, double z,
                               const MoleculeScene &scene, const ViewCamera &camera,
                               const SceneOverlayState &state, const QSet<AtomId> &centers,
                               QVector<LabelCandidate> &labels, bool drawSphere) {
    const bool hydrogen = a.element == "H";
    if (hydrogen && !scene.hydrogensShown()) {
        p.setPen(QPen(QColor("#4c9a6c"), 1.5));
        p.setBrush(state.selectedIds.contains(a.id) ? QColor("#f6d57b") : QColor("#cfe9db"));
        p.drawEllipse(pos, 4, 4);
        return;
    }
    const double radius = scene.atomRadius(index, camera.scale);
    const QColor color = scene.colors()[index];
    const bool chosen = state.selectedIds.contains(a.id);
    if (!state.figure && chosen) {
        p.setPen(QPen(QColor("#de9c25"), 3));
        p.setBrush(QColor(250, 199, 85, 80));
        p.drawEllipse(pos, radius + 5, radius + 5);
    }
    if (a.ghost || (drawSphere && scene.sphereRadius(index, camera.scale) > 0)) {
        QRadialGradient sphere(pos - QPointF(radius * 0.35, radius * 0.4), radius * 1.5);
        sphere.setColorAt(0, color.lighter(160));
        sphere.setColorAt(0.6, color);
        sphere.setColorAt(1, color.darker(160));
        p.setBrush(a.ghost ? QBrush(Qt::NoBrush) : QBrush(sphere));
        p.setPen(QPen(color.darker(150), a.ghost ? 2 : 1, a.ghost ? Qt::DashLine : Qt::SolidLine));
        p.drawEllipse(pos, radius, radius);
    }
    // The hundreds of Cα of a backbone trace carry labels only when selected.
    if (state.labelMode != "none" && (chosen || !scene.traceNodeFlags().value(index)) &&
        (state.labelMode == "all" || chosen || (state.labelMode == "heavy" && !hydrogen))) {
        labels << LabelCandidate{pos,
                                 radius,
                                 atomLabelText(a, index, state.showIndices),
                                 z,
                                 chosen,
                                 hydrogen,
                                 centers.contains(a.id),
                                 index};
    }
    if (a.fixed) {
        p.setPen(QColor("#c47b12"));
        p.drawText(pos + QPointF(-radius, radius + 14), "■");
    }
}

void drawAnnotationsAndChrome(QPainter &p, const QRect &rect, const MoleculeScene &scene,
                              const ViewCamera &camera, const SceneOverlayState &state,
                              const QVector<int> &visibleIndices, const QVector<QPointF> &screen,
                              QVector<LabelCandidate> &labels) {
    const QSizeF viewport(rect.size());
    const auto &doc = scene.document();
    const auto proj = [&](const Vec &world) { return camera.project(world, viewport); };

    // Recorded E/Z stereo of double bonds, placed after atom labels.
    if (state.labelMode != "none") {
        const auto &bondEnds = scene.bondIndices();
        for (int i = 0; i < doc.bonds().size(); ++i) {
            const auto &b = doc.bonds()[i];
            if (b.stereo != "E" && b.stereo != "Z")
                continue;
            const auto [ai, bi] = bondEnds.value(i, {-1, -1});
            if (ai >= 0 && bi >= 0 && scene.shown(doc.atomAt(ai)) && scene.shown(doc.atomAt(bi)))
                labels << LabelCandidate{proj((scene.atomPosition(ai) + scene.atomPosition(bi)) * 0.5),
                                         2.0,
                                         "(" + b.stereo + ")",
                                         -std::numeric_limits<double>::infinity(),
                                         false,
                                         false,
                                         false,
                                         -1};
        }
    }

    LabelPlacer placer;
    placer.placeAndDraw(p, labels, visibleIndices, screen, scene, camera.scale);

    // Candidate changes: removed atoms at their old place (red), added (green) and moved (orange).
    if (!state.figure) {
        for (const auto &[position, symbol] : state.removedAtoms) {
            const QPointF at = proj(position);
            p.setPen(QPen(QColor("#d23c3c"), 2, Qt::DashLine));
            p.setBrush(QColor(210, 60, 60, 40));
            p.drawEllipse(at, 12, 12);
            p.setPen(QPen(QColor("#d23c3c"), 2));
            p.drawLine(at + QPointF(-6, -6), at + QPointF(6, 6));
            p.drawLine(at + QPointF(-6, 6), at + QPointF(6, -6));
            p.drawText(at + QPointF(13, 13), symbol);
        }
        if (!state.addedAtoms.isEmpty() || !state.movedAtoms.isEmpty()) {
            for (int i = 0; i < doc.atomCount(); ++i) {
                const auto &a = doc.atomAt(i);
                const bool added = state.addedAtoms.contains(a.id);
                const bool moved = state.movedAtoms.contains(a.id);
                if ((!added && !moved) || !scene.shown(a))
                    continue;
                p.setPen(QPen(added ? QColor("#25a35a") : QColor("#e08a1e"), 2.5));
                p.setBrush(Qt::NoBrush);
                const double r = scene.atomRadius(i, camera.scale) + 4;
                p.drawEllipse(screen[i], r, r);
            }
        }
        for (const auto &m : state.markers) {
            const QPointF pos = m.point;
            if (m.site >= 0) {
                const int ci = doc.indexOf(m.center);
                if (ci >= 0) {
                    p.setPen(QPen(QColor("#9978bd"), 1, Qt::DashLine));
                    p.drawLine(screen[ci], pos);
                }
                p.setBrush(QColor("#f1e8fc"));
                p.setPen(QPen(QColor("#9978bd"), 2));
                p.drawEllipse(pos, 12, 12);
                p.drawText(QRectF(pos - QPointF(12, 12), QSizeF(24, 24)), Qt::AlignCenter,
                           QString::number(m.site + 1));
            } else {
                p.setPen(QPen(QColor("#168473"), 1.5));
                p.setBrush(QColor("#e2f6ee"));
                p.drawRoundedRect(QRectF(pos - QPointF(27, 12), QSizeF(54, 24)), 8, 8);
                p.drawText(QRectF(pos - QPointF(27, 12), QSizeF(54, 24)), Qt::AlignCenter,
                           m.n ? tr("＋ N") : tr("＋ C"));
            }
        }
    }

    for (const auto &q : doc.pointCharges()) {
        const auto pos = proj(q.position);
        const QColor c = q.charge > 0 ? QColor("#c75162") : QColor("#407fcc");
        p.setPen(QPen(c, 2));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(pos, 9, 9);
        p.drawLine(pos - QPointF(5, 0), pos + QPointF(5, 0));
        if (q.charge > 0)
            p.drawLine(pos - QPointF(0, 5), pos + QPointF(0, 5));
        p.drawText(pos + QPointF(12, 4), QString::number(q.charge, 'g', 3));
    }

    const auto &hbonds = scene.hydrogenBonds();
    if (!hbonds.isEmpty()) {
        p.setPen(QPen(QColor("#2a7bd6"), 1.6, Qt::DashLine));
        for (const auto &[h, acceptor] : hbonds) {
            const int hi = doc.indexOf(h), ai = doc.indexOf(acceptor);
            if (hi < 0 || ai < 0 || !scene.shown(doc.atomAt(hi)) || !scene.shown(doc.atomAt(ai)))
                continue;
            p.drawLine(screen[hi], screen[ai]);
        }
    }

    for (const auto &ids : state.monitors) {
        if (std::any_of(ids.begin(), ids.end(),
                        [&](const auto &id) { return !doc.contains(id) || !scene.shown(doc.atom(id)); }))
            continue;
        QPolygonF points;
        QVector<Vec> worldPts;
        points.reserve(ids.size());
        worldPts.reserve(ids.size());
        for (const auto &id : ids) {
            const int idx = doc.indexOf(id);
            points << screen[idx];
            worldPts << scene.atomPosition(idx);
        }
        p.setPen(QPen(QColor("#8a4fb8"), 1.6, Qt::DashLine));
        p.setBrush(Qt::NoBrush);
        p.drawPolyline(points);
        QPointF middle(0, 0);
        for (const auto &point : points)
            middle += point;
        middle /= points.size();
        QString text = "—";
        try {
            const double value = measure(worldPts);
            text = ids.size() == 2 ? QString::number(value, 'f', 3) + " Å"
                                   : QString::number(value, 'f', 1) + "°";
        } catch (const std::exception &) {
        }
        const QRectF box = QRectF(p.fontMetrics().boundingRect(text)).adjusted(-4, -2, 4, 2);
        const QRectF placed(middle - QPointF(box.width() / 2, box.height() / 2), box.size());
        p.setPen(QPen(QColor("#8a4fb8"), 1));
        p.setBrush(QColor(255, 255, 255, 220));
        p.drawRoundedRect(placed, 4, 4);
        p.setPen(QColor("#4b2a66"));
        p.drawText(placed, Qt::AlignCenter, text);
    }

    p.setPen(QPen(QColor("#9c6ab0"), 1.5));
    for (const auto &[a, b] : state.overlayLines)
        p.drawLine(proj(a), proj(b));

    for (const auto &[from, vector] : state.arrows) {
        const QPointF a = proj(from), b = proj(from + vector), v = b - a;
        const double length = QLineF(a, b).length();
        if (length < 3)
            continue;
        const QPointF unit = v / length, normal(-unit.y(), unit.x());
        const QColor color("#178a55");
        p.setPen(QPen(color, 2.5, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(a, b - unit * 6);
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawPolygon(QPolygonF{b, b - unit * 10 + normal * 5, b - unit * 10 - normal * 5});
    }

    const QPointF origin(rect.width() - 48, rect.height() - 48);
    for (int axis = 0; axis < 3; ++axis) {
        const Vec v = camera.orientation * Vec::Unit(axis);
        p.setPen(QPen(QColor(axis == 0 ? "#c44d53" : axis == 1 ? "#278660" : "#317bb4"), 2));
        p.drawLine(origin, origin + QPointF(v.x() * 28, -v.y() * 28));
        p.drawText(origin + QPointF(v.x() * 35, -v.y() * 35), QString("XYZ")[axis]);
    }
    if (state.boxing) {
        p.setPen(QPen(QColor("#247a96"), 1, Qt::DashLine));
        p.setBrush(QColor(43, 131, 160, 25));
        p.drawRect(state.boxRect);
    }
}
} // namespace

void paintSoftwareScene(QPainter &p, const QRect &rect, const MoleculeScene &scene, const ViewCamera &camera,
                        const SceneOverlayState &state) {
    p.setRenderHint(QPainter::Antialiasing);
    if (drawEmptyBackground(p, rect, scene, state, false))
        return;

    const QSizeF viewport(rect.size());
    const auto &doc = scene.document();
    const auto &r = camera.orientation;
    const auto proj = [&](const Vec &world) { return camera.project(world, viewport); };

    struct Item {
        double z;
        int kind; // 0: bond, 1: atom, 2: isosurface triangle, 3: backbone trace segment, 4: cartoon triangle.
        int index;
    };
    QVector<Item> items;
    QVector<int> visibleAtoms;
    QVector<QPointF> screen(doc.atomCount());
    const QRectF reach = QRectF(rect).adjusted(-100, -100, 100, 100);
    for (int i = 0; i < doc.atomCount(); ++i) {
        const Vec pos = scene.atomPosition(i);
        screen[i] = proj(pos);
        const double margin = (scene.style() == "spacefill" || scene.style() == "cartoon")
                                  ? scene.atomRadius(i, camera.scale)
                                  : 0.0;
        if (reach.adjusted(-margin, -margin, margin, margin).contains(screen[i]) &&
            scene.shown(doc.atomAt(i))) {
            items << Item{(r * (pos - camera.center)).z(), 1, i};
            visibleAtoms << i;
        }
    }

    const auto crosses = [&](const QPointF &a, const QPointF &b) {
        return std::max(a.x(), b.x()) >= reach.left() && std::min(a.x(), b.x()) <= reach.right() &&
               std::max(a.y(), b.y()) >= reach.top() && std::min(a.y(), b.y()) <= reach.bottom();
    };
    const auto &bondEnds = scene.bondIndices();
    for (int i = 0; scene.style() != "spacefill" && i < doc.bonds().size(); ++i) {
        const auto [ai, bi] = bondEnds.value(i, {-1, -1});
        if (ai >= 0 && bi >= 0 && scene.shown(doc.atomAt(ai)) && scene.shown(doc.atomAt(bi)) &&
            crosses(screen[ai], screen[bi])) {
            const Vec mid = (scene.atomPosition(ai) + scene.atomPosition(bi)) * 0.5;
            items << Item{(r * (mid - camera.center)).z(), 0, i};
        }
    }
    const auto &trace = scene.traceSegments();
    for (int i = 0; i < trace.size(); ++i) {
        const auto [ai, bi] = trace[i];
        if (scene.traceSegmentVisible(ai, bi) && crosses(screen[ai], screen[bi])) {
            const Vec mid = (scene.atomPosition(ai) + scene.atomPosition(bi)) * 0.5;
            items << Item{(r * (mid - camera.center)).z(), 3, i};
        }
    }
    const auto &cartoon = scene.cartoonMesh();
    const auto &cartoonColors = scene.cartoonVertexColors();
    QVector<QPointF> cartoonScreen;
    if (scene.style() == "cartoon" && !cartoon.triangles.isEmpty()) {
        cartoonScreen.resize(cartoon.vertices.size());
        for (int i = 0; i < cartoon.vertices.size(); ++i)
            cartoonScreen[i] = proj(cartoon.vertices[i].position);
        items.reserve(items.size() + cartoon.triangles.size() / 2);
        for (int i = 0; i < cartoon.triangles.size(); ++i) {
            const auto &tri = cartoon.triangles[i];
            const auto &va = cartoon.vertices[tri.a];
            const auto &vb = cartoon.vertices[tri.b];
            const auto &vc = cartoon.vertices[tri.c];
            const Vec face = (vb.position - va.position).cross(vc.position - va.position);
            if ((r * face).z() <= -1e-6)
                continue;
            const QPointF &sa = cartoonScreen[tri.a], &sb = cartoonScreen[tri.b], &sc = cartoonScreen[tri.c];
            const double minX = std::min({sa.x(), sb.x(), sc.x()});
            const double maxX = std::max({sa.x(), sb.x(), sc.x()});
            const double minY = std::min({sa.y(), sb.y(), sc.y()});
            const double maxY = std::max({sa.y(), sb.y(), sc.y()});
            if (maxX < reach.left() || minX > reach.right() || maxY < reach.top() || minY > reach.bottom())
                continue;
            const Vec centroid = (va.position + vb.position + vc.position) / 3.0;
            items << Item{(r * (centroid - camera.center)).z(), 4, i};
        }
    }
    const auto &surface = scene.surfaceTriangles();
    const auto &surfaceColors = scene.surfaceTriangleColors();
    const int stride = int(std::max<qsizetype>(1, (surface.size() + 149999) / 150000));
    for (int i = 0; i < surface.size(); i += stride) {
        const auto &t = surface.at(i);
        if (!((t.positive && scene.showPositiveSurface()) || (!t.positive && scene.showNegativeSurface())))
            continue;
        if (!t.a.allFinite() || !t.b.allFinite() || !t.c.allFinite())
            continue;
        if ((t.b - t.a).cross(t.c - t.a).squaredNorm() <= 1e-40)
            continue;
        items << Item{(r * ((t.a + t.b + t.c) / 3.0 - camera.center)).z(), 2, i};
    }

    std::sort(items.begin(), items.end(), [](const Item &a, const Item &b) { return a.z < b.z; });

    QVector<LabelCandidate> labels;
    QSet<AtomId> centers;
    for (const auto &c : doc.centers())
        centers.insert(c.atom);

    const auto &atomColors = scene.colors();
    const Vec keyLight = Vec(-0.22, 0.30, 0.93).normalized();
    const Vec halfVec = (keyLight + Vec::UnitZ()).normalized();
    for (const auto &item : items) {
        if (item.kind == 4) {
            const auto &tri = cartoon.triangles[item.index];
            const auto &va = cartoon.vertices[tri.a];
            const auto &vb = cartoon.vertices[tri.b];
            const auto &vc = cartoon.vertices[tri.c];
            Vec avgNorm = va.normal + vb.normal + vc.normal;
            if (avgNorm.squaredNorm() <= 1e-12)
                avgNorm = (vb.position - va.position).cross(vc.position - va.position);
            const Vec nCam = (r * avgNorm).normalized();
            const double ndotl = std::max(0.0, nCam.dot(keyLight));
            const double spec = std::pow(std::max(0.0, nCam.dot(halfVec)), 24.0);
            const QColor ca = cartoonColors.value(tri.a, QColor("#2ec73d"));
            const QColor cb = cartoonColors.value(tri.b, QColor("#2ec73d"));
            const QColor cc = cartoonColors.value(tri.c, QColor("#2ec73d"));
            const double diff = 0.28 + 0.72 * ndotl;
            const double shine = 255.0 * 0.25 * spec;
            const auto shade = [&](int a, int b, int c) {
                return std::clamp(qRound(((a + b + c) / 3.0) * diff + shine), 0, 255);
            };
            const QColor shaded(shade(ca.red(), cb.red(), cc.red()),
                                shade(ca.green(), cb.green(), cc.green()),
                                shade(ca.blue(), cb.blue(), cc.blue()));
            p.setPen(QPen(shaded, 0.6));
            p.setBrush(shaded);
            p.drawPolygon(QPolygonF{cartoonScreen[tri.a], cartoonScreen[tri.b], cartoonScreen[tri.c]});
        } else if (item.kind == 3) {
            const auto [ai, bi] = trace[item.index];
            const QPointF middle = (screen[ai] + screen[bi]) * 0.5;
            const double width = traceWidth(camera.scale);
            p.setPen(QPen(atomColors[ai], width, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(screen[ai], middle);
            p.setPen(QPen(atomColors[bi], width, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(middle, screen[bi]);
        } else if (item.kind == 2) {
            const auto &t = surface.at(item.index);
            const Vec smooth = t.na + t.nb + t.nc;
            const Vec rawNormal = smooth.isZero() ? (t.b - t.a).cross(t.c - t.a) : smooth;
            const Vec normal = r * rawNormal.normalized();
            QColor color =
                surfaceColors.size() == surface.size() ? surfaceColors[item.index] : surfaceColor(t.positive);
            color = color.lighter(80 + qRound(30 * std::abs(normal.z())));
            color.setAlpha(scene.surfaceAlpha());
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            p.drawPolygon(QPolygonF{proj(t.a), proj(t.b), proj(t.c)});
        } else if (item.kind == 0) {
            const auto &b = doc.bonds()[item.index];
            const auto [ai, bi] = bondEnds[item.index];
            const auto &a = doc.atomAt(ai), &c = doc.atomAt(bi);
            if (!bondShown(a, c, scene.hydrogensShown()))
                continue;
            const QPointF from = screen[ai], to = screen[bi], v = to - from;
            const double len = QLineF(from, to).length();
            if (len < 1)
                continue;
            const QPointF normal(-v.y() / len, v.x() / len);
            if (halfBonds(scene.style())) {
                const double width = bondWidth(scene.style(), camera.scale);
                const QPointF middle = (from + to) * 0.5;
                p.setPen(QPen(atomColors[ai], width, Qt::SolidLine, Qt::RoundCap));
                p.drawLine(from, middle);
                p.setPen(QPen(atomColors[bi], width, Qt::SolidLine, Qt::RoundCap));
                p.drawLine(middle, to);
                continue;
            }
            const auto &bstyle = bondStyle(b.kind);
            p.setPen(QPen(bstyle.color, bondWidth(scene.style(), camera.scale), Qt::SolidLine, Qt::RoundCap));
            for (const double offset : bstyle.offsets)
                p.drawLine(from + normal * offset, to + normal * offset);
            if (bstyle.dashed) {
                p.setPen(QPen(bstyle.color, 1.7, Qt::DashLine));
                p.drawLine(from + normal * BondStyle::DashOffset, to + normal * BondStyle::DashOffset);
            }
            if (bstyle.arrow) {
                const QPointF head = from + v * BondStyle::ArrowAt;
                const QPointF back = head - v / len * BondStyle::ArrowLength;
                p.setBrush(bstyle.color);
                p.setPen(Qt::NoPen);
                p.drawPolygon(QPolygonF{head, back + normal * BondStyle::ArrowHalfWidth,
                                        back - normal * BondStyle::ArrowHalfWidth});
            }
        } else {
            drawAtomOverlayDecoration(p, doc.atomAt(item.index), item.index, screen[item.index], item.z,
                                      scene, camera, state, centers, labels, true);
        }
    }

    drawAnnotationsAndChrome(p, rect, scene, camera, state, visibleAtoms, screen, labels);
}

void paintSceneOverlay(QPainter &p, const QRect &rect, const MoleculeScene &scene, const ViewCamera &camera,
                       const SceneOverlayState &state) {
    p.setRenderHint(QPainter::Antialiasing);
    if (drawEmptyBackground(p, rect, scene, state, true))
        return;

    const QSizeF viewport(rect.size());
    const auto &doc = scene.document();
    const auto &r = camera.orientation;
    const QRectF reach = QRectF(rect).adjusted(-100, -100, 100, 100);

    QVector<QPointF> screen(doc.atomCount());
    QVector<int> visibleAtoms;
    visibleAtoms.reserve(doc.atomCount());
    QSet<AtomId> centers;
    for (const auto &c : doc.centers())
        centers.insert(c.atom);
    QVector<LabelCandidate> labels;

    // Project once and draw only 2D overlay items in back-to-front atom order (no 3D bond/surface sorting).
    QVector<std::pair<double, int>> visibleZ;
    visibleZ.reserve(doc.atomCount());
    for (int i = 0; i < doc.atomCount(); ++i) {
        const Vec pos = scene.atomPosition(i);
        screen[i] = camera.project(pos, viewport);
        const auto &a = doc.atomAt(i);
        if (!scene.shown(a))
            continue;
        const double margin = scene.style() == "spacefill" ? scene.atomRadius(i, camera.scale) : 0.0;
        if (!reach.adjusted(-margin, -margin, margin, margin).contains(screen[i]))
            continue;
        visibleAtoms << i;
        visibleZ << std::pair{(r * (pos - camera.center)).z(), i};
    }
    std::sort(visibleZ.begin(), visibleZ.end(),
              [](const auto &a, const auto &b) { return a.first < b.first; });
    for (const auto &[z, i] : visibleZ)
        drawAtomOverlayDecoration(p, doc.atomAt(i), i, screen[i], z, scene, camera, state, centers, labels,
                                  false);

    drawAnnotationsAndChrome(p, rect, scene, camera, state, visibleAtoms, screen, labels);
}
} // namespace mf
