// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "model/document.h"
#include <QColor>
#include <QString>
#include <QVector>
#include <algorithm>
#include <array>

namespace mf {
// How the 3D view draws a molecule: what is drawn, how large and in which colors, the same with QPainter
// (molecule_view) and with VTK (vtk_molecule_renderer). The two only differ in how they put it on the
// screen. Lengths are in pixels; `scale` is that of the view, in pixels per Å. The display styles are
// "ball_and_stick", "stick", "spacefill", "wireframe", "backbone" and "cartoon".

// The background of a structure, a gradient from the top of the view to its bottom, or solid black when dark.
inline QColor viewBackground(bool top, bool dark = false) {
    return dark ? QColor("#000000") : QColor(top ? "#f8fafc" : "#e9eff4");
}
// Whether an atom is drawn as a sphere: a ghost and a hydrogen of a view without hydrogens keep their
// flat marks, drawn over the scene.
inline bool atomSphere(const Atom &atom, bool hydrogens) {
    return !atom.ghost && (hydrogens || atom.element != "H");
}
// Whether the bond between two shown atoms is drawn: not one to a hydrogen of a view without hydrogens.
inline bool bondShown(const Atom &a, const Atom &b, bool hydrogens) {
    return hydrogens || (a.element != "H" && b.element != "H");
}
// What an atom is for its size: a hydrogen is smaller than the others; an atom without a bond is all that
// the wireframe style shows of it (an ion), and an atom the backbone/cartoon line runs through is a trace
// node.
enum class AtomSize { Heavy, Hydrogen, Unbonded, TraceNode };
inline AtomSize atomSize(const QString &style, const Atom &atom, bool bonded, bool traceNode) {
    return traceNode                                                 ? AtomSize::TraceNode
           : (style == "wireframe" || style == "cartoon") && !bonded ? AtomSize::Unbonded
           : atom.element == "H"                                     ? AtomSize::Hydrogen
                                                                     : AtomSize::Heavy;
}
// The radius of an atom's sphere. Spacefill spheres have the van der Waals radius (vdw, Å) of the element;
// unbonded ions in cartoon use 0.75 * vdw; the others are sizes on the screen that grow with the scale
// between two limits. 0: the style draws no sphere for it (wireframe bonded atoms, cartoon trace nodes).
inline double atomRadius(const QString &style, AtomSize size, double scale, double vdw) {
    if (style == "spacefill")
        return vdw * scale;
    if (style == "cartoon") {
        if (size == AtomSize::TraceNode)
            return 0.;
        if (size == AtomSize::Unbonded)
            return 0.90 * vdw * scale;
        return std::clamp(scale * .1, 3., 7.);
    }
    if (style == "stick" || size == AtomSize::TraceNode)
        return std::clamp(scale * .1, 3., 7.);
    if (style == "wireframe")
        return size == AtomSize::Unbonded ? std::clamp(scale * .12, 4., 8.) : 0.;
    const bool hydrogen = size == AtomSize::Hydrogen;
    return std::clamp(scale * (hydrogen ? .12 : .20), hydrogen ? 5. : 8., hydrogen ? 11. : 20.);
}
// The width of the line of a bond, and of the line of the backbone style.
inline double bondWidth(const QString &style, double scale) {
    return (style == "stick" || style == "cartoon") ? std::clamp(scale * .2, 5., 12.)
           : style == "wireframe"                   ? 2.
                                                    : 3.5;
}
inline double traceWidth(double scale) {
    return std::clamp(scale * .35, 4., 16.);
}
// How a bond is drawn in ball-and-stick.
struct BondStyle {
    static constexpr double Spacing = 5;    // Between the lines of a multiple bond.
    static constexpr double DashOffset = 5; // The dashed line beside an aromatic bond.
    // The arrowhead of a dative bond: how far along the bond, its length and half its width.
    static constexpr double ArrowAt = .72, ArrowLength = 9, ArrowHalfWidth = 4;
    QColor color;
    QVector<double> offsets; // The parallel lines across the bond: one, two or three.
    bool dashed = false;     // Aromatic.
    bool arrow = false;      // Dative, pointing at the second atom.
};
// The style of each bond kind, made once: views draw every bond on every frame.
inline const BondStyle &bondStyle(BondKind kind) {
    static const auto styles = [] {
        std::array<BondStyle, 5> out;
        for (size_t i = 0; i < out.size(); ++i) {
            const auto k = BondKind(i);
            auto &style = out[i];
            style.color = QColor(k == BondKind::Dative     ? "#2879bd"
                                 : k == BondKind::Aromatic ? "#a36a2b"
                                                           : "#748595");
            const int count = k == BondKind::Double ? 2 : k == BondKind::Triple ? 3 : 1;
            for (int j = 0; j < count; ++j)
                style.offsets << (j - (count - 1) * .5) * BondStyle::Spacing;
            style.dashed = k == BondKind::Aromatic;
            style.arrow = k == BondKind::Dative;
        }
        return out;
    }();
    const size_t i = size_t(kind);
    return styles[i < styles.size() ? i : 0];
}
// Whether a bond is drawn as one plain line along it, the same from every direction.
inline bool plainBond(const BondStyle &style) {
    return style.offsets.size() == 1 && !style.dashed && !style.arrow;
}
// Stick, wireframe and cartoon ligands draw each bond as two halves in the colors of its atoms, one line per
// bond.
inline bool halfBonds(const QString &displayStyle) {
    return displayStyle == "stick" || displayStyle == "wireframe" || displayStyle == "cartoon";
}
// Cartoon element coloring uses vibrant green for carbon (as in PyMOL) and vivid P/N/O tones so
// protein ribbons and nucleic acid ladders stand out cleanly against both light and dark backgrounds.
inline QColor cartoonElementColor(const QString &symbol, const QColor &elementColor) {
    if (symbol == "C")
        return QColor("#2ee03b");
    if (symbol == "P")
        return QColor("#e87814");
    if (symbol == "N")
        return QColor("#3d78f8");
    if (symbol == "O")
        return QColor("#e03c32");
    return elementColor;
}
// Colors for "secondary" (二次構造) color mode.
inline QColor secondaryStructureColor(SecondaryStructure ss, bool nucleic) {
    if (nucleic)
        return QColor("#e08a1e");
    switch (ss) {
    case SecondaryStructure::Helix:
        return QColor("#e05263");
    case SecondaryStructure::Sheet:
        return QColor("#eab82e");
    case SecondaryStructure::Coil:
    case SecondaryStructure::Unknown:
        return QColor("#3cb371");
    }
    return QColor("#3cb371");
}
// The positive and negative lobes of an isosurface.
inline QColor surfaceColor(bool positive) {
    return QColor(positive ? "#ce5268" : "#397cce");
}
} // namespace mf
