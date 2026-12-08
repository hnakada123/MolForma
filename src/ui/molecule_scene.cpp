// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/molecule_scene.h"
#include "editing/peptide.h"
#include "model/geometry.h"
#include "ui/theme.h"
#include <QHash>
#include <QStringList>
#include <algorithm>

namespace mf {
double MoleculeScene::sphereRadius(int atom, double scale) const {
    const auto size =
        atomSize(displayStyle, doc.atomAt(atom), bondedAtoms.value(atom), traceNodes.value(atom));
    return mf::atomRadius(displayStyle, size, scale, vdwRadii.value(atom, 1.7));
}

double MoleculeScene::atomRadius(int atom, double scale) const {
    return std::max(2.0, sphereRadius(atom, scale));
}

QVector<Vec> MoleculeScene::fitTargets() const {
    QVector<Vec> points;
    points.reserve(doc.atomCount() + doc.pointCharges().size());
    for (int i = 0; i < doc.atomCount(); ++i)
        points << atomPosition(i);
    for (const auto &triangle : std::as_const(surface))
        points << triangle.a << triangle.b << triangle.c;
    for (const auto &q : doc.pointCharges())
        points << q.position;
    for (const auto &c : doc.centers()) {
        const int idx = doc.indexOf(c.atom);
        if (idx < 0)
            continue;
        const Vec origin = atomPosition(idx);
        for (const auto &site : c.sites)
            points << origin + site.direction * site.distance;
    }
    return points;
}

void MoleculeScene::indexAtoms() {
    bondEnds.clear();
    bondEnds.reserve(doc.bonds().size());
    bondedAtoms.fill(false, doc.atomCount());
    for (const auto &b : doc.bonds()) {
        const int ia = doc.indexOf(b.a), ib = doc.indexOf(b.b);
        bondEnds.append({ia, ib});
        if (ia >= 0)
            bondedAtoms[ia] = true;
        if (ib >= 0)
            bondedAtoms[ib] = true;
    }
    vdwRadii.clear();
    vdwRadii.reserve(doc.atomCount());
    for (const auto &a : doc.atoms())
        vdwRadii << element(a.element).vdw;
}

void MoleculeScene::indexTrace() {
    auto line = displayStyle == "backbone" ? backboneTrace(doc) : BackboneTrace();
    traced = line.covered;
    trace = line.segments;
    traceNodes = line.nodes;
    traceNodes.resize(doc.atomCount());
}

void MoleculeScene::findHydrogenBonds() {
    hbonds = showHydrogenBonds ? mf::hydrogenBonds(doc) : QVector<std::pair<AtomId, AtomId>>();
}

void MoleculeScene::refreshColors() {
    static const QColor chainColors[] = {
        QColor("#4e79a7"), QColor("#f28e2b"), QColor("#59a14f"), QColor("#e15759"), QColor("#76b7b2"),
        QColor("#edc948"), QColor("#b07aa1"), QColor("#ff9da7"), QColor("#9c755f"), QColor("#bab0ac")};
    QHash<AtomId, QColor> colors;
    QHash<ChainId, int> chains;
    for (const auto &r : doc.residues()) {
        QColor color;
        if (colorMode == "residue")
            color = QColor::fromHsv(int(qHash(r.id, 0) % 360), 135, 205);
        else if (colorMode == "chain" && polymerResidue(r)) {
            const int chain = *chains.insert(r.chain, chains.value(r.chain, int(chains.size())));
            color = chainColors[chain % std::size(chainColors)];
        } else
            continue;
        for (AtomId id : r.atoms)
            colors.insert(id, color);
    }
    atomColors.clear();
    atomColors.reserve(doc.atomCount());
    for (const auto &atom : doc.atoms())
        atomColors << (colorMode == "uniform" ? uniformColor
                                              : colors.value(atom.id, toColor(element(atom.element).color)));
}

void MoleculeScene::rebuildRenderIndex() {
    visibleAtoms.clear();
    atomSizes.clear();
    visibleAtoms.reserve(doc.atomCount());
    atomSizes.reserve(doc.atomCount());
    for (int i = 0; i < doc.atomCount(); ++i) {
        const auto &atom = doc.atomAt(i);
        // Ghosts and hidden-hydrogen handles retain their established 2D overlay notation.
        if (!atomSphere(atom, showHydrogens) || !shown(atom))
            continue;
        visibleAtoms << i;
        atomSizes << atomSize(displayStyle, atom, bondedAtoms.value(i), traceNodes.value(i));
    }
    drawnBonds.clear();
    drawnBonds.reserve(doc.bonds().size());
    for (int i = 0; i < doc.bonds().size(); ++i) {
        const auto [ai, bi] = bondEnds.value(i, {-1, -1});
        if (ai < 0 || bi < 0)
            continue;
        const auto &a = doc.atomAt(ai), &b = doc.atomAt(bi);
        if (!bondShown(a, b, showHydrogens) || !shown(a) || !shown(b))
            continue;
        drawnBonds.append({ai, bi, &bondStyle(doc.bonds()[i].kind)});
    }
    ++topologyBuilds;
}

SceneChange MoleculeScene::setDocument(const Document &d, AtomIds &selected, QSet<AtomId> &selectedIds,
                                       QVector<AtomIds> &monitors) {
    const auto shared = [](const auto &a, const auto &b) {
        return a.constData() == b.constData() && a.size() == b.size();
    };
    if (shared(doc.atoms(), d.atoms()) && shared(doc.bonds(), d.bonds()) &&
        shared(doc.residues(), d.residues())) {
        const bool hadPreview = clearDragPreview();
        const bool sameOverlay =
            shared(doc.centers(), d.centers()) && shared(doc.pointCharges(), d.pointCharges());
        doc = d;
        if (hadPreview)
            return SceneChange::PositionsOnly;
        return sameOverlay ? SceneChange::None : SceneChange::OverlayOnly;
    }

    // Any external document update invalidates a live drag preview.
    clearDragPreview();

    const bool sameIdMove = shared(doc.bonds(), d.bonds()) && shared(doc.residues(), d.residues()) &&
                            doc.atomCount() == d.atomCount() &&
                            std::equal(doc.atoms().begin(), doc.atoms().end(), d.atoms().begin(),
                                       [](const Atom &a, const Atom &b) {
                                           return a.id == b.id && a.element == b.element &&
                                                  a.ghost == b.ghost && a.isotope == b.isotope &&
                                                  a.charge == b.charge && a.fixed == b.fixed &&
                                                  a.stereo == b.stereo;
                                       });

    // Trajectory / optimization playback creates fresh Document instances per frame (distinct AtomIds
    // and bond vectors) with identical topology. Reuse retained scene indices when topology matches.
    bool sameTopologyFrame = false;
    if (!sameIdMove && doc.atomCount() > 0 && doc.atomCount() == d.atomCount() &&
        doc.bonds().size() == d.bonds().size() && doc.residues().isEmpty() && d.residues().isEmpty() &&
        hidden.isEmpty() && (colorMode == "element" || colorMode == "uniform")) {
        sameTopologyFrame = std::equal(
            doc.atoms().begin(), doc.atoms().end(), d.atoms().begin(), [](const Atom &a, const Atom &b) {
                return a.element == b.element && a.ghost == b.ghost && a.isotope == b.isotope &&
                       a.charge == b.charge && a.fixed == b.fixed && a.stereo == b.stereo;
            });
        for (int i = 0; sameTopologyFrame && i < d.bonds().size(); ++i) {
            const auto &nb = d.bonds()[i];
            const auto &ob = doc.bonds()[i];
            const auto [oai, obi] = bondEnds.value(i, {-1, -1});
            sameTopologyFrame = d.indexOf(nb.a) == oai && d.indexOf(nb.b) == obi && nb.kind == ob.kind &&
                                nb.stereo == ob.stereo;
        }
    }

    doc = d;
    if (sameIdMove || sameTopologyFrame) {
        if (sameTopologyFrame) {
            const auto absent = [&](AtomId id) { return !doc.contains(id); };
            selected.removeIf(absent);
            selectedIds = QSet<AtomId>(selected.begin(), selected.end());
            monitors.removeIf(
                [&](const AtomIds &ids) { return std::any_of(ids.begin(), ids.end(), absent); });
        }
        if (displayStyle == "backbone") {
            const auto oldTrace = trace;
            indexTrace();
            if (trace != oldTrace) {
                rebuildRenderIndex();
                findHydrogenBonds();
                return SceneChange::TopologyChanged;
            }
        }
        findHydrogenBonds();
        return SceneChange::PositionsOnly;
    }

    indexAtoms();
    indexTrace();
    const auto absent = [&](AtomId id) { return !doc.contains(id); };
    selected.removeIf(absent);
    selectedIds = QSet<AtomId>(selected.begin(), selected.end());
    hidden.removeIf(absent);
    monitors.removeIf([&](const AtomIds &ids) { return std::any_of(ids.begin(), ids.end(), absent); });
    findHydrogenBonds();
    refreshColors();
    rebuildRenderIndex();
    return SceneChange::TopologyChanged;
}

void MoleculeScene::setStyle(const QString &style) {
    displayStyle =
        QStringList{"ball_and_stick", "stick", "spacefill", "wireframe", "backbone"}.contains(style)
            ? style
            : QString("ball_and_stick");
    indexTrace();
    rebuildRenderIndex();
}

void MoleculeScene::setHidden(const QSet<AtomId> &ids, AtomIds &selected, QSet<AtomId> &selectedIds) {
    hidden = ids;
    selected.removeIf([&](AtomId id) { return hidden.contains(id); });
    selectedIds = QSet<AtomId>(selected.begin(), selected.end());
    rebuildRenderIndex();
}

void MoleculeScene::setShowHydrogens(bool value) {
    showHydrogens = value;
    rebuildRenderIndex();
}

void MoleculeScene::setHydrogenBonds(bool on) {
    showHydrogenBonds = on;
    findHydrogenBonds();
}

void MoleculeScene::setColorMode(const QString &mode) {
    colorMode = mode;
    refreshColors();
    rebuildRenderIndex();
}

void MoleculeScene::setUniformColor(const QColor &color) {
    uniformColor = color;
    refreshColors();
    rebuildRenderIndex();
}

bool MoleculeScene::setSurface(const QVector<SurfaceTriangle> &triangles, const QVector<QColor> &colors) {
    if (surface.constData() == triangles.constData() && surface.size() == triangles.size() &&
        surfaceColors == colors)
        return false;
    surfaceColors = colors;
    surface = triangles;
    return true;
}

void MoleculeScene::setSurfaceStyle(bool positive, bool negative, int opacity) {
    positiveSurface = positive;
    negativeSurface = negative;
    surfaceOpacity = std::clamp(opacity, 0, 255);
}

const Document &MoleculeScene::displayedDocument() const {
    if (!dragPreviewActive)
        return doc;
    if (!previewDoc) {
        Document copy = doc;
        for (int i = 0; i < copy.atomCount(); ++i)
            if (dragMask.value(i))
                copy.setAtomPosition(copy.atomAt(i).id, doc.atomAt(i).position + dragDelta);
        previewDoc = std::move(copy);
    }
    return *previewDoc;
}

void MoleculeScene::setDragPreview(const QVector<int> &moving, const Vec &delta) {
    dragMask.fill(false, doc.atomCount());
    for (int idx : moving)
        if (idx >= 0 && idx < doc.atomCount())
            dragMask[idx] = true;
    dragDelta = delta;
    dragPreviewActive = !moving.isEmpty();
    previewDoc.reset();
}

void MoleculeScene::updateDragDelta(const Vec &delta) {
    if (dragPreviewActive) {
        dragDelta = delta;
        previewDoc.reset();
    }
}

bool MoleculeScene::clearDragPreview() {
    const bool wasActive = dragPreviewActive;
    dragPreviewActive = false;
    dragDelta = Vec::Zero();
    dragMask.clear();
    previewDoc.reset();
    return wasActive;
}
} // namespace mf
