// SPDX-License-Identifier: GPL-2.0-or-later
#include "editing/cartoon.h"
#include "editing/peptide.h"
#include <Eigen/Geometry>
#include <QHash>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace mf {
namespace {

constexpr double Pi = 3.14159265358979323846;

Vec safeNormalized(const Vec &v, const Vec &fallback = Vec::UnitZ()) {
    const double len = v.norm();
    return len > 1e-9 && std::isfinite(len) ? (v / len) : fallback;
}

Vec arbitraryPerp(const Vec &t) {
    const Vec axis = std::abs(t.x()) < 0.9 ? Vec::UnitX() : Vec::UnitY();
    return safeNormalized(t.cross(axis), Vec::UnitY());
}

// Parallel-transport vector `v` (orthogonal to `tPrev`) onto the plane orthogonal to `tCurr`.
Vec parallelTransport(const Vec &v, const Vec &tPrev, const Vec &tCurr) {
    const Vec axis = tPrev.cross(tCurr);
    const double sinA = axis.norm();
    const double cosA = std::clamp(tPrev.dot(tCurr), -1.0, 1.0);
    Vec out = v;
    if (sinA > 1e-8) {
        const Vec k = axis / sinA;
        const double angle = std::atan2(sinA, cosA);
        out = Eigen::AngleAxisd(angle, k) * v;
    } else if (cosA < 0.0) {
        out = -v;
    }
    out -= tCurr * out.dot(tCurr);
    return safeNormalized(out, arbitraryPerp(tCurr));
}

double smoothstep(double edge0, double edge1, double x) {
    if (edge1 <= edge0)
        return x >= edge1 ? 1.0 : 0.0;
    const double t = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

struct HermiteResult {
    Vec position;
    Vec tangent;
};

HermiteResult evalHermite(const Vec &p1, const Vec &m1, const Vec &p2, const Vec &m2, double t) {
    const double t2 = t * t;
    const double t3 = t2 * t;
    const double h00 = 2.0 * t3 - 3.0 * t2 + 1.0;
    const double h10 = t3 - 2.0 * t2 + t;
    const double h01 = -2.0 * t3 + 3.0 * t2;
    const double h11 = t3 - t2;
    const Vec pos = h00 * p1 + h10 * m1 + h01 * p2 + h11 * m2;

    const double dh00 = 6.0 * t2 - 6.0 * t;
    const double dh10 = 3.0 * t2 - 4.0 * t + 1.0;
    const double dh01 = -6.0 * t2 + 6.0 * t;
    const double dh11 = 3.0 * t2 - 2.0 * t;
    const Vec d = dh00 * p1 + dh10 * m1 + dh01 * p2 + dh11 * m2;
    return {pos, safeNormalized(d, safeNormalized(p2 - p1))};
}

// --- Kabsch–Sander (DSSP) backbone hydrogen-bond secondary structure classifier ---

struct CellKey {
    int x = 0, y = 0, z = 0;
    bool operator==(const CellKey &) const noexcept = default;
};

size_t qHash(const CellKey &k, size_t seed = 0) noexcept {
    return qHashMulti(seed, k.x, k.y, k.z);
}

struct BackboneRes {
    ResidueId id;
    int segment = -1;
    int seqPos = 0;
    Vec n = Vec::Zero(), ca = Vec::Zero(), c = Vec::Zero(), o = Vec::Zero(), h = Vec::Zero();
    bool hasH = false;
    bool hasO = false;
};

void detectUnannotatedSecondaryStructure(const Document &d, const QSet<ChainId> &chainsToDetect,
                                         QHash<ResidueId, SecondaryStructure> &out) {
    QVector<BackboneRes> list;
    int segmentId = 0;
    for (const auto &chain : d.chains()) {
        if (!chainsToDetect.contains(chain.id))
            continue;
        bool hasPrev = false;
        Vec prevCa = Vec::Zero();
        int seqPos = 0;
        for (ResidueId rid : chain.residues) {
            const auto *r = d.findResidue(rid);
            if (!r || !aminoResidue(*r)) {
                if (hasPrev) {
                    ++segmentId;
                    hasPrev = false;
                }
                continue;
            }
            const int iN = d.indexOf(r->atoms.value("N"));
            const int iCa = d.indexOf(r->atoms.value("CA"));
            const int iC = d.indexOf(r->atoms.value("C"));
            if (iN < 0 || iCa < 0 || iC < 0) {
                if (hasPrev) {
                    ++segmentId;
                    hasPrev = false;
                }
                continue;
            }
            const Vec pCa = d.atomAt(iCa).position;
            if (hasPrev && (pCa - prevCa).norm() > 4.5) {
                ++segmentId;
                seqPos = 0;
                hasPrev = false;
            }
            BackboneRes br;
            br.id = rid;
            br.segment = segmentId;
            br.seqPos = seqPos++;
            br.n = d.atomAt(iN).position;
            br.ca = pCa;
            br.c = d.atomAt(iC).position;
            if (const int iO = d.indexOf(r->atoms.value("O")); iO >= 0) {
                br.o = d.atomAt(iO).position;
                br.hasO = true;
            }
            if (hasPrev && r->code != "PRO" && !list.isEmpty() && list.last().segment == segmentId &&
                list.last().hasO) {
                const Vec coDir = safeNormalized(list.last().c - list.last().o);
                br.h = br.n + coDir * 1.01;
                br.hasH = true;
            }
            list.append(br);
            prevCa = pCa;
            hasPrev = true;
        }
        if (hasPrev)
            ++segmentId;
    }

    const int n = int(list.size());
    if (n == 0)
        return;

    constexpr double CellSize = 5.5;
    const auto cellOf = [](const Vec &p) {
        return CellKey{int(std::floor(p.x() / CellSize)), int(std::floor(p.y() / CellSize)),
                       int(std::floor(p.z() / CellSize))};
    };
    QHash<CellKey, QVector<int>> acceptorGrid;
    for (int j = 0; j < n; ++j)
        if (list[j].hasO)
            acceptorGrid[cellOf(list[j].o)].append(j);

    // Kabsch–Sander electrostatic H-bond energy (kcal/mol): E < -0.5 indicates an H-bond.
    // Store up to the 2 strongest acceptors per donor (matching DSSP).
    QVector<std::array<int, 2>> hbondAcceptors(n, {-1, -1});
    for (int i = 0; i < n; ++i) {
        if (!list[i].hasH)
            continue;
        const CellKey base = cellOf(list[i].n);
        double bestE[2] = {-0.5, -0.5};
        int bestJ[2] = {-1, -1};
        for (int dx = -1; dx <= 1; ++dx)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dz = -1; dz <= 1; ++dz) {
                    const auto it = acceptorGrid.constFind({base.x + dx, base.y + dy, base.z + dz});
                    if (it == acceptorGrid.cend())
                        continue;
                    for (int j : it.value()) {
                        if (list[i].segment == list[j].segment &&
                            std::abs(list[i].seqPos - list[j].seqPos) < 2)
                            continue;
                        const double rON = (list[j].o - list[i].n).norm();
                        if (rON > 5.2 || rON < 0.5)
                            continue;
                        const double rCH = (list[j].c - list[i].h).norm();
                        const double rOH = (list[j].o - list[i].h).norm();
                        const double rCN = (list[j].c - list[i].n).norm();
                        if (rCH < 0.5 || rOH < 0.5 || rCN < 0.5)
                            continue;
                        const double energy = 27.888 * (1.0 / rON + 1.0 / rCH - 1.0 / rOH - 1.0 / rCN);
                        if (energy < bestE[0]) {
                            bestE[1] = bestE[0];
                            bestJ[1] = bestJ[0];
                            bestE[0] = energy;
                            bestJ[0] = j;
                        } else if (energy < bestE[1]) {
                            bestE[1] = energy;
                            bestJ[1] = j;
                        }
                    }
                }
        hbondAcceptors[i] = {bestJ[0], bestJ[1]};
    }

    const auto hasHBond = [&](int donor, int acceptor) {
        if (donor < 0 || donor >= n || acceptor < 0 || acceptor >= n)
            return false;
        const auto &a = hbondAcceptors[donor];
        return a[0] == acceptor || a[1] == acceptor;
    };
    const auto sameSeg = [&](int a, int b) {
        return a >= 0 && b >= 0 && a < n && b < n && list[a].segment == list[b].segment;
    };

    QVector<SecondaryStructure> ss(n, SecondaryStructure::Coil);

    // 4-turns (α-helices): two consecutive (i+4 -> i) H-bonds mark i+1..i+4 as Helix.
    QVector<bool> turn4(n, false);
    for (int i = 0; i + 4 < n; ++i)
        if (sameSeg(i, i + 4) && hasHBond(i + 4, i))
            turn4[i] = true;
    for (int i = 0; i + 4 < n; ++i)
        if (turn4[i] && i + 1 < n && turn4[i + 1] && sameSeg(i, i + 5)) {
            for (int k = i + 1; k <= i + 4; ++k)
                ss[k] = SecondaryStructure::Helix;
        }

    // 3-turns (3_10 helices) where not already α-helix.
    QVector<bool> turn3(n, false);
    for (int i = 0; i + 3 < n; ++i)
        if (sameSeg(i, i + 3) && hasHBond(i + 3, i))
            turn3[i] = true;
    for (int i = 0; i + 3 < n; ++i)
        if (turn3[i] && i + 1 < n && turn3[i + 1] && sameSeg(i, i + 4)) {
            for (int k = i + 1; k <= i + 3; ++k)
                if (ss[k] == SecondaryStructure::Coil)
                    ss[k] = SecondaryStructure::Helix;
        }

    // β-bridges and ladders (≥2 consecutive bridges -> Sheet).
    const auto isBridge = [&](int i, int j) {
        if (i < 0 || j < 0 || i >= n || j >= n || i == j)
            return false;
        if (sameSeg(i, j) && std::abs(i - j) < 3)
            return false;
        // Antiparallel bridge
        if (hasHBond(i, j) && hasHBond(j, i))
            return true;
        if (sameSeg(i - 1, i + 1) && sameSeg(j - 1, j + 1) && hasHBond(i - 1, j + 1) &&
            hasHBond(j - 1, i + 1))
            return true;
        // Parallel bridge
        if (sameSeg(i - 1, i + 1) && hasHBond(i - 1, j) && hasHBond(j, i + 1))
            return true;
        if (sameSeg(j - 1, j + 1) && hasHBond(j - 1, i) && hasHBond(i, j + 1))
            return true;
        return false;
    };

    // Collect candidate bridge partners via H-bond graph to stay O(N).
    QVector<QVector<int>> donorsOf(n);
    for (int i = 0; i < n; ++i)
        for (int j : hbondAcceptors[i])
            if (j >= 0)
                donorsOf[j].append(i);

    QSet<uint64_t> bridges;
    const auto bridgeKey = [](int a, int b) -> uint64_t {
        return (uint64_t(uint32_t(a)) << 32) | uint64_t(uint32_t(b));
    };
    const auto consider = [&](int i, int j) {
        if (i >= 0 && j >= 0 && i < n && j < n && isBridge(i, j)) {
            bridges.insert(bridgeKey(i, j));
            bridges.insert(bridgeKey(j, i));
        }
    };
    for (int i = 0; i < n; ++i) {
        for (int j : hbondAcceptors[i]) {
            if (j < 0)
                continue;
            consider(i, j);
            consider(i + 1, j);
            consider(i + 1, j - 1);
            consider(i, j - 1);
        }
        for (int j : donorsOf[i]) {
            consider(i, j);
            consider(i - 1, j);
            consider(i - 1, j + 1);
            consider(i, j + 1);
        }
    }
    for (uint64_t key : bridges) {
        const int i = int(key >> 32);
        const int j = int(uint32_t(key));
        const bool inLadder =
            (sameSeg(i, i + 1) && ((sameSeg(j, j + 1) && bridges.contains(bridgeKey(i + 1, j + 1))) ||
                                   (sameSeg(j, j - 1) && bridges.contains(bridgeKey(i + 1, j - 1))))) ||
            (sameSeg(i, i - 1) && ((sameSeg(j, j - 1) && bridges.contains(bridgeKey(i - 1, j - 1))) ||
                                   (sameSeg(j, j + 1) && bridges.contains(bridgeKey(i - 1, j + 1)))));
        if (inLadder) {
            if (ss[i] == SecondaryStructure::Coil)
                ss[i] = SecondaryStructure::Sheet;
            if (ss[j] == SecondaryStructure::Coil)
                ss[j] = SecondaryStructure::Sheet;
        }
    }

    for (int i = 0; i < n; ++i)
        out.insert(list[i].id, ss[i]);
}

// --- Mesh Emission Helpers (outward CCW winding guaranteed) ---

void addQuad(CartoonMesh &mesh, int v00, int v01, int v10, int v11) {
    mesh.triangles.append({v00, v01, v11});
    mesh.triangles.append({v00, v11, v10});
}

void connectRings(CartoonMesh &mesh, int base0, int base1, int ringSize) {
    for (int k = 0; k < ringSize; ++k) {
        const int next = (k + 1) % ringSize;
        addQuad(mesh, base0 + k, base0 + next, base1 + k, base1 + next);
    }
}

int emitEllipseRing(CartoonMesh &mesh, const Vec &center, const Vec &nAxis, const Vec &wAxis,
                    double halfThick, double halfWidth, int ringSize, int atomIndex, SecondaryStructure ss,
                    bool nucleic) {
    const int base = int(mesh.vertices.size());
    const double invA = 1.0 / std::max(1e-6, halfThick);
    const double invB = 1.0 / std::max(1e-6, halfWidth);
    for (int k = 0; k < ringSize; ++k) {
        const double theta = (2.0 * Pi * k) / ringSize;
        const double c = std::cos(theta);
        const double s = std::sin(theta);
        const Vec pos = center + (halfThick * c) * nAxis + (halfWidth * s) * wAxis;
        const Vec norm = safeNormalized((c * invA) * nAxis + (s * invB) * wAxis, nAxis);
        mesh.vertices.append({pos, norm, atomIndex, ss, nucleic});
    }
    return base;
}

void emitEllipsoidCap(CartoonMesh &mesh, const Vec &center, const Vec &tAxis, const Vec &nAxis,
                      const Vec &wAxis, double halfThick, double halfWidth, int ringSize, int firstRingBase,
                      bool isEnd, int atomIndex, SecondaryStructure ss, bool nucleic) {
    const double capDepth = std::min(halfThick, halfWidth);
    const Vec dir = isEnd ? tAxis : -tAxis;
    constexpr int LatSteps = 3;
    int prevRing = firstRingBase;
    for (int step = 1; step < LatSteps; ++step) {
        const double phi = (0.5 * Pi * step) / LatSteps;
        const double rScale = std::cos(phi);
        const double zOff = std::sin(phi) * capDepth;
        const int currRing = int(mesh.vertices.size());
        const double a = std::max(1e-6, halfThick);
        const double b = std::max(1e-6, halfWidth);
        const double cDepth = std::max(1e-6, capDepth);
        for (int k = 0; k < ringSize; ++k) {
            const double theta = (2.0 * Pi * k) / ringSize;
            const double ct = std::cos(theta);
            const double st = std::sin(theta);
            const Vec pos =
                center + zOff * dir + (halfThick * rScale * ct) * nAxis + (halfWidth * rScale * st) * wAxis;
            const Vec norm = safeNormalized(
                (rScale * ct / a) * nAxis + (rScale * st / b) * wAxis + (std::sin(phi) / cDepth) * dir, dir);
            mesh.vertices.append({pos, norm, atomIndex, ss, nucleic});
        }
        if (isEnd)
            connectRings(mesh, prevRing, currRing, ringSize);
        else
            connectRings(mesh, currRing, prevRing, ringSize);
        prevRing = currRing;
    }
    const int pole = int(mesh.vertices.size());
    mesh.vertices.append({center + capDepth * dir, dir, atomIndex, ss, nucleic});
    for (int k = 0; k < ringSize; ++k) {
        const int next = (k + 1) % ringSize;
        if (isEnd)
            mesh.triangles.append({pole, prevRing + k, prevRing + next});
        else
            mesh.triangles.append({pole, prevRing + next, prevRing + k});
    }
}

void emitFlatEllipseCap(CartoonMesh &mesh, const Vec &center, const Vec &tAxis, const Vec &nAxis,
                        const Vec &wAxis, double halfThick, double halfWidth, int ringSize, bool isEnd,
                        int atomIndex, SecondaryStructure ss, bool nucleic) {
    const Vec dir = isEnd ? tAxis : -tAxis;
    const int centerIdx = int(mesh.vertices.size());
    mesh.vertices.append({center, dir, atomIndex, ss, nucleic});
    const int rimBase = int(mesh.vertices.size());
    for (int k = 0; k < ringSize; ++k) {
        const double theta = (2.0 * Pi * k) / ringSize;
        const Vec pos =
            center + (halfThick * std::cos(theta)) * nAxis + (halfWidth * std::sin(theta)) * wAxis;
        mesh.vertices.append({pos, dir, atomIndex, ss, nucleic});
    }
    for (int k = 0; k < ringSize; ++k) {
        const int next = (k + 1) % ringSize;
        if (isEnd)
            mesh.triangles.append({centerIdx, rimBase + k, rimBase + next});
        else
            mesh.triangles.append({centerIdx, rimBase + next, rimBase + k});
    }
}

// Emits 8 vertices of a crisp rectangular cross-section (4 faces × 2 corners, each with flat face normal).
// Order around perimeter (CCW looking from +T toward origin, matching N×W = T):
//   Face 0 (top, +N):    c0=(+h,-w) -> c1=(+h,+w)
//   Face 1 (right, +W):  c2=(+h,+w) -> c3=(-h,+w)
//   Face 2 (bottom, -N): c4=(-h,+w) -> c5=(-h,-w)
//   Face 3 (left, -W):   c6=(-h,-w) -> c7=(+h,-w)
// Wait: check winding! For N=(1,0,0), W=(0,1,0), T=(0,0,1):
//  c0=(+h,-w) -> c1=(+h,+w): dTheta = (0, +2w, 0) = +W; dS = +T; dTheta × dS = W × T = +N! OUTWARD!
//  c2=(+h,+w) -> c3=(-h,+w): dTheta = (-2h, 0, 0) = -N; dS = +T; dTheta × dS = (-N) × T = +W! OUTWARD!
//  c4=(-h,+w) -> c5=(-h,-w): dTheta = (0, -2w, 0) = -W; dS = +T; dTheta × dS = (-W) × T = -N! OUTWARD!
//  c6=(-h,-w) -> c7=(+h,-w): dTheta = (+2h, 0, 0) = +N; dS = +T; dTheta × dS = N × T = -W! OUTWARD!
int emitRectRing(CartoonMesh &mesh, const Vec &center, const Vec &nAxis, const Vec &wAxis, double halfThick,
                 double halfWidth, int atomIndex, SecondaryStructure ss) {
    const int base = int(mesh.vertices.size());
    const Vec pTL = center + halfThick * nAxis - halfWidth * wAxis;
    const Vec pTR = center + halfThick * nAxis + halfWidth * wAxis;
    const Vec pBR = center - halfThick * nAxis + halfWidth * wAxis;
    const Vec pBL = center - halfThick * nAxis - halfWidth * wAxis;
    mesh.vertices.append({pTL, nAxis, atomIndex, ss, false});
    mesh.vertices.append({pTR, nAxis, atomIndex, ss, false});
    mesh.vertices.append({pTR, wAxis, atomIndex, ss, false});
    mesh.vertices.append({pBR, wAxis, atomIndex, ss, false});
    mesh.vertices.append({pBR, -nAxis, atomIndex, ss, false});
    mesh.vertices.append({pBL, -nAxis, atomIndex, ss, false});
    mesh.vertices.append({pBL, -wAxis, atomIndex, ss, false});
    mesh.vertices.append({pTL, -wAxis, atomIndex, ss, false});
    return base;
}

void connectRectRings(CartoonMesh &mesh, int base0, int base1) {
    for (int f = 0; f < 4; ++f) {
        const int i = 2 * f;
        addQuad(mesh, base0 + i, base0 + i + 1, base1 + i, base1 + i + 1);
    }
}

void emitRectCap(CartoonMesh &mesh, const Vec &center, const Vec &tAxis, const Vec &nAxis, const Vec &wAxis,
                 double halfThick, double halfWidth, bool isEnd, int atomIndex, SecondaryStructure ss) {
    const Vec norm = isEnd ? tAxis : -tAxis;
    const Vec pTL = center + halfThick * nAxis - halfWidth * wAxis;
    const Vec pTR = center + halfThick * nAxis + halfWidth * wAxis;
    const Vec pBR = center - halfThick * nAxis + halfWidth * wAxis;
    const Vec pBL = center - halfThick * nAxis - halfWidth * wAxis;
    const int b = int(mesh.vertices.size());
    mesh.vertices.append({pTL, norm, atomIndex, ss, false});
    mesh.vertices.append({pTR, norm, atomIndex, ss, false});
    mesh.vertices.append({pBR, norm, atomIndex, ss, false});
    mesh.vertices.append({pBL, norm, atomIndex, ss, false});
    // Check: (pTR - pTL) × (pBL - pTL) = (+2w·W) × (-2h·N) = -4wh(W×N) = +4wh·T!
    if (isEnd) {
        mesh.triangles.append({b + 0, b + 1, b + 2});
        mesh.triangles.append({b + 0, b + 2, b + 3});
    } else {
        mesh.triangles.append({b + 0, b + 2, b + 1});
        mesh.triangles.append({b + 0, b + 3, b + 2});
    }
}

// Emits the two flat back-facing shoulder triangles/quads where a β-strand shaft widens into an arrowhead.
void emitArrowShoulders(CartoonMesh &mesh, const Vec &center, const Vec &tAxis, const Vec &nAxis,
                        const Vec &wAxis, double halfThick, double wInner, double wOuter, int atomIndex,
                        SecondaryStructure ss) {
    const Vec norm = -tAxis;
    // Right wing (+W): between wInner and wOuter; left wing (-W): between -wOuter and -wInner.
    for (double sign : {1.0, -1.0}) {
        const double wA = sign > 0 ? wInner : -wOuter;
        const double wB = sign > 0 ? wOuter : -wInner;
        const Vec pTL = center + halfThick * nAxis + wA * wAxis;
        const Vec pTR = center + halfThick * nAxis + wB * wAxis;
        const Vec pBR = center - halfThick * nAxis + wB * wAxis;
        const Vec pBL = center - halfThick * nAxis + wA * wAxis;
        const int b = int(mesh.vertices.size());
        mesh.vertices.append({pTL, norm, atomIndex, ss, false});
        mesh.vertices.append({pTR, norm, atomIndex, ss, false});
        mesh.vertices.append({pBR, norm, atomIndex, ss, false});
        mesh.vertices.append({pBL, norm, atomIndex, ss, false});
        // Normal is -T, so reverse winding relative to +T cap.
        mesh.triangles.append({b + 0, b + 2, b + 1});
        mesh.triangles.append({b + 0, b + 3, b + 2});
    }
}

// --- Protein Segment Builder ---

struct ProteinNode {
    Vec ca = Vec::Zero();
    Vec smoothPos = Vec::Zero();
    Vec cPos = Vec::Zero();
    Vec oPos = Vec::Zero();
    bool hasCO = false;
    int caIndex = -1;
    SecondaryStructure ss = SecondaryStructure::Coil;
};

void buildProteinSegment(CartoonMesh &mesh, QVector<ProteinNode> &nodes) {
    const int m = int(nodes.size());
    if (m < 2)
        return;

    // Filter out isolated 1-residue Sheet or <3-residue Helix artifacts so arrows/ribbons stay well-formed.
    for (int i = 0; i < m;) {
        int j = i + 1;
        while (j < m && nodes[j].ss == nodes[i].ss)
            ++j;
        const int len = j - i;
        if ((nodes[i].ss == SecondaryStructure::Sheet && len < 2) ||
            (nodes[i].ss == SecondaryStructure::Helix && len < 3)) {
            for (int k = i; k < j; ++k)
                nodes[k].ss = SecondaryStructure::Coil;
        }
        i = j;
    }

    // Smooth pleated β-strand Cα zig-zags and flowing coil loops (matching PyMOL's cartoon_smooth_loops
    // and cartoon_flat_sheets), while keeping α-helix Cα positions intact for full spiral radius.
    for (int i = 0; i < m; ++i)
        nodes[i].smoothPos = nodes[i].ca;
    for (int pass = 0; pass < 2; ++pass) {
        QVector<Vec> nextPos(m);
        for (int i = 0; i < m; ++i)
            nextPos[i] = nodes[i].smoothPos;
        for (int i = 1; i + 1 < m; ++i) {
            if (nodes[i].ss == SecondaryStructure::Sheet && pass == 0) {
                const double w = (nodes[i - 1].ss == SecondaryStructure::Sheet &&
                                  nodes[i + 1].ss == SecondaryStructure::Sheet)
                                     ? 0.25
                                     : 0.20;
                nextPos[i] = w * nodes[i - 1].smoothPos + (1.0 - 2.0 * w) * nodes[i].smoothPos +
                             w * nodes[i + 1].smoothPos;
            } else if (nodes[i].ss == SecondaryStructure::Coil) {
                const double w = 0.22;
                nextPos[i] = w * nodes[i - 1].smoothPos + (1.0 - 2.0 * w) * nodes[i].smoothPos +
                             w * nodes[i + 1].smoothPos;
            }
        }
        for (int i = 0; i < m; ++i)
            nodes[i].smoothPos = nextPos[i];
    }

    // Hermite tangents: s = 0.80 inside α-helices preserves circular radius; s = 0.50 elsewhere.
    QVector<Vec> tangents(m);
    QVector<Vec> unitT(m);
    for (int i = 0; i < m; ++i) {
        const Vec prev = i > 0 ? nodes[i - 1].smoothPos : (2.0 * nodes[0].smoothPos - nodes[1].smoothPos);
        const Vec next =
            i + 1 < m ? nodes[i + 1].smoothPos : (2.0 * nodes[m - 1].smoothPos - nodes[m - 2].smoothPos);
        const double tension = nodes[i].ss == SecondaryStructure::Helix ? 0.80 : 0.50;
        tangents[i] = tension * (next - prev);
        unitT[i] = safeNormalized(next - prev, Vec::UnitZ());
    }

    // Compute per-residue ribbon width vectors W[i] perpendicular to unitT[i].
    QVector<Vec> widthVec(m, Vec::Zero());
    for (int i = 0; i < m; ++i) {
        Vec raw = Vec::Zero();
        if (nodes[i].hasCO) {
            raw = nodes[i].oPos - nodes[i].cPos;
        } else if (i > 0 && i + 1 < m) {
            raw = (nodes[i].ca - nodes[i - 1].ca).cross(nodes[i + 1].ca - nodes[i].ca);
        }
        raw -= unitT[i] * raw.dot(unitT[i]);
        widthVec[i] = raw.norm() > 1e-6 ? raw.normalized() : arbitraryPerp(unitT[i]);
    }

    // Align and smooth W within each Helix or Sheet run.
    struct Run {
        int start = 0;
        int end = 0; // inclusive
        SecondaryStructure ss = SecondaryStructure::Coil;
    };
    QVector<Run> runs;
    for (int i = 0; i < m;) {
        int j = i + 1;
        while (j < m && nodes[j].ss == nodes[i].ss)
            ++j;
        runs.append({i, j - 1, nodes[i].ss});
        i = j;
    }
    for (const auto &run : runs) {
        if (run.ss == SecondaryStructure::Coil)
            continue;
        for (int k = run.start + 1; k <= run.end; ++k)
            if (widthVec[k].dot(widthVec[k - 1]) < 0.0)
                widthVec[k] = -widthVec[k];
        if (run.end - run.start >= 2) {
            QVector<Vec> smoothed(run.end - run.start + 1);
            for (int k = run.start; k <= run.end; ++k) {
                Vec avg = widthVec[k];
                if (k > run.start && k < run.end)
                    avg = 0.25 * widthVec[k - 1] + 0.5 * widthVec[k] + 0.25 * widthVec[k + 1];
                else if (k == run.start)
                    avg = 0.7 * widthVec[k] + 0.3 * widthVec[k + 1];
                else
                    avg = 0.3 * widthVec[k - 1] + 0.7 * widthVec[k];
                avg -= unitT[k] * avg.dot(unitT[k]);
                smoothed[k - run.start] = safeNormalized(avg, widthVec[k]);
            }
            for (int k = run.start; k <= run.end; ++k)
                widthVec[k] = smoothed[k - run.start];
        }
    }

    // Align consecutive structured runs with minimal twist and parallel-transport through Coil runs.
    for (int rIdx = 0; rIdx < runs.size(); ++rIdx) {
        const auto &run = runs[rIdx];
        if (run.ss != SecondaryStructure::Coil) {
            if (run.start > 0) {
                const Vec ref =
                    parallelTransport(widthVec[run.start - 1], unitT[run.start - 1], unitT[run.start]);
                if (widthVec[run.start].dot(ref) < 0.0)
                    for (int k = run.start; k <= run.end; ++k)
                        widthVec[k] = -widthVec[k];
            }
            continue;
        }
        // Coil run: parallel-transport from start (or arbitrary if start == 0).
        if (run.start > 0)
            widthVec[run.start] =
                parallelTransport(widthVec[run.start - 1], unitT[run.start - 1], unitT[run.start]);
        for (int k = run.start + 1; k <= run.end; ++k)
            widthVec[k] = parallelTransport(widthVec[k - 1], unitT[k - 1], unitT[k]);

        // If another structured run follows this coil, align that run's sign and distribute residual twist
        // smoothly across the coil residues.
        if (rIdx + 1 < runs.size()) {
            const auto &nextRun = runs[rIdx + 1];
            const Vec transportedAtNext =
                parallelTransport(widthVec[run.end], unitT[run.end], unitT[nextRun.start]);
            if (widthVec[nextRun.start].dot(transportedAtNext) < 0.0)
                for (int k = nextRun.start; k <= nextRun.end; ++k)
                    widthVec[k] = -widthVec[k];
            const Vec targetW = widthVec[nextRun.start];
            const Vec nNext = safeNormalized(targetW.cross(unitT[nextRun.start]));
            const double twistAngle = std::atan2(transportedAtNext.cross(targetW).dot(unitT[nextRun.start]),
                                                 std::clamp(transportedAtNext.dot(targetW), -1.0, 1.0));
            const int span = nextRun.start - run.start;
            if (span > 0 && std::abs(twistAngle) > 1e-4 && std::abs(twistAngle) < Pi - 1e-4) {
                for (int k = run.start; k <= run.end; ++k) {
                    const double frac = double(k - run.start + 1) / double(span + 1);
                    widthVec[k] = Eigen::AngleAxisd(twistAngle * frac, unitT[k]) * widthVec[k];
                    widthVec[k] -= unitT[k] * widthVec[k].dot(unitT[k]);
                    widthVec[k] = safeNormalized(widthVec[k], arbitraryPerp(unitT[k]));
                }
            }
            (void)nNext;
        }
    }

    // Spline evaluator at continuous parameter u in [0, m - 1].
    struct Frame {
        Vec pos;
        Vec t;
        Vec n;
        Vec w;
        int atomIndex;
        SecondaryStructure ss;
    };
    const auto evalFrame = [&](double u) -> Frame {
        u = std::clamp(u, 0.0, double(m - 1));
        int seg = int(std::floor(u));
        if (seg >= m - 1)
            seg = m - 2;
        const double localT = u - seg;
        const auto h = evalHermite(nodes[seg].smoothPos, tangents[seg], nodes[seg + 1].smoothPos,
                                   tangents[seg + 1], localT);
        Vec w0 = widthVec[seg];
        Vec w1 = widthVec[seg + 1];
        if (w0.dot(w1) < 0.0)
            w1 = -w1;
        Vec w = (1.0 - localT) * w0 + localT * w1;
        w -= h.tangent * w.dot(h.tangent);
        w = safeNormalized(w, arbitraryPerp(h.tangent));
        // Right-handed (N, W, T): N = W × T, then re-orthogonalize W = T × N.
        Vec nAxis = safeNormalized(w.cross(h.tangent), arbitraryPerp(h.tangent));
        w = safeNormalized(h.tangent.cross(nAxis), w);
        const int nearest = std::clamp(int(std::round(u)), 0, m - 1);
        return {h.position, h.tangent, nAxis, w, nodes[nearest].caIndex, nodes[nearest].ss};
    };

    // Identify Sheet intervals [uStart, uEnd] and non-sheet (Coil/Helix) intervals.
    struct Interval {
        double uStart = 0.0;
        double uEnd = 0.0;
        bool isSheet = false;
    };
    QVector<Interval> sheetIntervals;
    for (const auto &run : runs) {
        if (run.ss != SecondaryStructure::Sheet)
            continue;
        const double uStart = run.start == 0 ? 0.0 : (run.start - 0.5);
        const double uEnd = run.end == m - 1 ? double(m - 1) : (run.end + 0.5);
        sheetIntervals.append({uStart, uEnd, true});
    }

    QVector<Interval> tubeIntervals;
    double cursor = 0.0;
    for (const auto &si : sheetIntervals) {
        if (si.uStart > cursor + 1e-4)
            tubeIntervals.append({cursor, si.uStart, false});
        cursor = si.uEnd;
    }
    if (double(m - 1) > cursor + 1e-4)
        tubeIntervals.append({cursor, double(m - 1), false});

    // Helix blend factor h(u) in [0, 1] with smooth taper across Helix <-> Coil boundaries.
    const auto helixWeight = [&](double u) -> double {
        double best = 0.0;
        for (const auto &run : runs) {
            if (run.ss != SecondaryStructure::Helix)
                continue;
            const double start = run.start == 0 ? -1.0 : (run.start - 0.45);
            const double end = run.end == m - 1 ? double(m) : (run.end + 0.45);
            if (u < start || u > end)
                continue;
            constexpr double Taper = 0.40;
            const double wIn = run.start == 0 ? 1.0 : smoothstep(start, start + Taper, u);
            const double wOut = run.end == m - 1 ? 1.0 : (1.0 - smoothstep(end - Taper, end, u));
            best = std::max(best, std::min(wIn, wOut));
        }
        return best;
    };

    // 1. Emit continuous Coil / α-Helix elliptical ribbons and tubes.
    constexpr double CoilRadius = 0.30;
    constexpr double HelixHalfWidth = 1.24;
    constexpr double HelixHalfThick = 0.24;
    constexpr int SubSteps = 6;

    for (const auto &iv : tubeIntervals) {
        const double span = iv.uEnd - iv.uStart;
        if (span < 1e-4)
            continue;
        const int steps = std::max(2, int(std::ceil(span * SubSteps)));
        // Use 12 sides whenever a helix is present in this interval, else 8 sides for lightweight coil tubes.
        bool hasHelix = false;
        for (int s = 0; s <= steps && !hasHelix; ++s) {
            const double u = iv.uStart + span * (double(s) / steps);
            if (helixWeight(u) > 0.01)
                hasHelix = true;
        }
        const int ringSize = hasHelix ? 12 : 8;
        int prevRing = -1;
        Frame firstFrame, lastFrame;
        double firstThick = CoilRadius, firstWidth = CoilRadius;
        double lastThick = CoilRadius, lastWidth = CoilRadius;
        int firstRingBase = -1;
        for (int s = 0; s <= steps; ++s) {
            const double u = iv.uStart + span * (double(s) / steps);
            const Frame f = evalFrame(u);
            const double hw = helixWeight(u);
            const double halfThick = CoilRadius + (HelixHalfThick - CoilRadius) * hw;
            const double halfWidth = CoilRadius + (HelixHalfWidth - CoilRadius) * hw;
            const SecondaryStructure vertSS = hw > 0.5 ? SecondaryStructure::Helix : SecondaryStructure::Coil;
            const int ringBase = emitEllipseRing(mesh, f.pos, f.n, f.w, halfThick, halfWidth, ringSize,
                                                 f.atomIndex, vertSS, false);
            if (s == 0) {
                firstFrame = f;
                firstThick = halfThick;
                firstWidth = halfWidth;
                firstRingBase = ringBase;
            }
            if (s == steps) {
                lastFrame = f;
                lastThick = halfThick;
                lastWidth = halfWidth;
            }
            if (prevRing >= 0)
                connectRings(mesh, prevRing, ringBase, ringSize);
            prevRing = ringBase;
        }
        const bool openStart = iv.uStart <= 1e-4;
        const bool openEnd = iv.uEnd >= double(m - 1) - 1e-4;
        if (openStart)
            emitEllipsoidCap(
                mesh, firstFrame.pos, firstFrame.t, firstFrame.n, firstFrame.w, firstThick, firstWidth,
                ringSize, firstRingBase, false, firstFrame.atomIndex,
                helixWeight(iv.uStart) > 0.5 ? SecondaryStructure::Helix : SecondaryStructure::Coil, false);
        else
            emitFlatEllipseCap(mesh, firstFrame.pos, firstFrame.t, firstFrame.n, firstFrame.w, firstThick,
                               firstWidth, ringSize, false, firstFrame.atomIndex, SecondaryStructure::Coil,
                               false);
        if (openEnd)
            emitEllipsoidCap(
                mesh, lastFrame.pos, lastFrame.t, lastFrame.n, lastFrame.w, lastThick, lastWidth, ringSize,
                prevRing, true, lastFrame.atomIndex,
                helixWeight(iv.uEnd) > 0.5 ? SecondaryStructure::Helix : SecondaryStructure::Coil, false);
        else
            emitFlatEllipseCap(mesh, lastFrame.pos, lastFrame.t, lastFrame.n, lastFrame.w, lastThick,
                               lastWidth, ringSize, true, lastFrame.atomIndex, SecondaryStructure::Coil,
                               false);
    }

    // 2. Emit crisp flat β-strand ribbons with widened tapered arrowheads.
    constexpr double SheetHalfWidth = 1.15;
    constexpr double SheetHalfThick = 0.21;
    constexpr double ArrowHalfWidth = 1.80;
    constexpr double ArrowTipHalfWidth = 0.24;
    constexpr double ArrowTipHalfThick = 0.22;

    for (const auto &si : sheetIntervals) {
        const double span = si.uEnd - si.uStart;
        if (span < 0.2)
            continue;
        const double headLen = std::min(0.85, span * 0.42);
        const double uHead = si.uEnd - headLen;

        // Shaft [uStart, uHead]
        const double shaftSpan = uHead - si.uStart;
        const int shaftSteps = std::max(2, int(std::ceil(shaftSpan * SubSteps)));
        int prevRing = -1;
        Frame startFrame;
        for (int s = 0; s <= shaftSteps; ++s) {
            const double u = si.uStart + shaftSpan * (double(s) / shaftSteps);
            const Frame f = evalFrame(u);
            const int ring = emitRectRing(mesh, f.pos, f.n, f.w, SheetHalfThick, SheetHalfWidth, f.atomIndex,
                                          SecondaryStructure::Sheet);
            if (s == 0)
                startFrame = f;
            if (prevRing >= 0)
                connectRectRings(mesh, prevRing, ring);
            prevRing = ring;
        }
        emitRectCap(mesh, startFrame.pos, startFrame.t, startFrame.n, startFrame.w, SheetHalfThick,
                    SheetHalfWidth, false, startFrame.atomIndex, SecondaryStructure::Sheet);

        // Arrowhead shoulder + tapered tip [uHead, uEnd]
        const Frame shoulderFrame = evalFrame(uHead);
        emitArrowShoulders(mesh, shoulderFrame.pos, shoulderFrame.t, shoulderFrame.n, shoulderFrame.w,
                           SheetHalfThick, SheetHalfWidth, ArrowHalfWidth, shoulderFrame.atomIndex,
                           SecondaryStructure::Sheet);

        const int headSteps = std::max(2, int(std::ceil(headLen * SubSteps)));
        prevRing = -1;
        Frame tipFrame;
        for (int s = 0; s <= headSteps; ++s) {
            const double frac = double(s) / headSteps;
            const double u = uHead + headLen * frac;
            const Frame f = evalFrame(u);
            const double hw = ArrowHalfWidth + (ArrowTipHalfWidth - ArrowHalfWidth) * frac;
            const double ht = SheetHalfThick + (ArrowTipHalfThick - SheetHalfThick) * frac;
            const int ring =
                emitRectRing(mesh, f.pos, f.n, f.w, ht, hw, f.atomIndex, SecondaryStructure::Sheet);
            if (s == headSteps)
                tipFrame = f;
            if (prevRing >= 0)
                connectRectRings(mesh, prevRing, ring);
            prevRing = ring;
        }
        emitRectCap(mesh, tipFrame.pos, tipFrame.t, tipFrame.n, tipFrame.w, ArrowTipHalfThick,
                    ArrowTipHalfWidth, true, tipFrame.atomIndex, SecondaryStructure::Sheet);
    }
}

// --- Nucleic Acid Segment Builder (Phosphate Backbone Tube + Base Ladder Rungs) ---

struct NucleicGuide {
    Vec pos;
    int atomIndex = -1;
};

struct NucleicBase {
    int startAtomIndex = -1; // C1' (backbone half of rung)
    int tipAtomIndex = -1;   // N1 (purine) or N3 (pyrimidine)
    Vec tipPos = Vec::Zero();
    bool hasRung = false;
};

int nucleicGuideAtom(const Document &d, const Residue &r) {
    for (const auto *name : {"P", "O5'", "C5'", "C4'", "C3'"})
        if (const int idx = d.indexOf(r.atoms.value(name)); idx >= 0)
            return idx;
    return -1;
}

NucleicBase nucleicBaseRung(const Document &d, const Residue &r, int fallbackGuide) {
    NucleicBase out;
    out.startAtomIndex = d.indexOf(r.atoms.value("C1'"));
    if (out.startAtomIndex < 0)
        out.startAtomIndex = d.indexOf(r.atoms.value("C3'"));
    if (out.startAtomIndex < 0)
        out.startAtomIndex = fallbackGuide;

    int tip = -1;
    if (r.atoms.contains("N9")) {
        // Purine (DA, DG, A, G, ...): Watson-Crick pairing tip is N1.
        for (const auto *name : {"N1", "C6", "C2", "N9"})
            if (const int idx = d.indexOf(r.atoms.value(name)); idx >= 0) {
                tip = idx;
                break;
            }
    } else if (r.atoms.contains("N1")) {
        // Pyrimidine (DT, DC, DU, T, C, U, ...): Watson-Crick pairing tip is N3.
        for (const auto *name : {"N3", "C4", "C2", "N1"})
            if (const int idx = d.indexOf(r.atoms.value(name)); idx >= 0) {
                tip = idx;
                break;
            }
    } else {
        // Fallback for non-standard nucleotide: farthest heavy base atom from C1'.
        static const QSet<QString> sugarBackbone{"P",   "OP1", "OP2", "OP3", "O5'", "C5'", "C4'",
                                                 "O4'", "C3'", "O3'", "C2'", "O2'", "C1'"};
        const Vec origin = out.startAtomIndex >= 0 ? d.atomAt(out.startAtomIndex).position : Vec::Zero();
        double bestDist2 = -1.0;
        for (auto it = r.atoms.cbegin(); it != r.atoms.cend(); ++it) {
            if (sugarBackbone.contains(it.key()))
                continue;
            const int idx = d.indexOf(it.value());
            if (idx < 0 || d.atomAt(idx).element == "H")
                continue;
            const double dist2 = (d.atomAt(idx).position - origin).squaredNorm();
            if (dist2 > bestDist2) {
                bestDist2 = dist2;
                tip = idx;
            }
        }
    }
    if (tip >= 0) {
        out.tipAtomIndex = tip;
        out.tipPos = d.atomAt(tip).position;
        out.hasRung = true;
    }
    return out;
}

void emitBaseRung(CartoonMesh &mesh, const Vec &anchor, const Vec &tip, int startAtom, int tipAtom) {
    const Vec delta = tip - anchor;
    const double length = delta.norm();
    if (!std::isfinite(length) || length < 0.5 || length > 15.0)
        return;
    const Vec tAxis = delta / length;
    const Vec nAxis = arbitraryPerp(tAxis);
    const Vec wAxis = safeNormalized(tAxis.cross(nAxis));

    constexpr double RungRadius = 0.27;
    constexpr int RingSize = 8;
    // Split at 0.44..0.56 so the rung smoothly blends from C1' (backbone half) to N1/N3 (tip half).
    const double stops[4] = {0.0, 0.44, 0.56, 1.0};
    const int stopAtoms[4] = {startAtom, startAtom, tipAtom, tipAtom};
    int prevRing = -1;
    for (int s = 0; s < 4; ++s) {
        const Vec center = anchor + delta * stops[s];
        const int ring = emitEllipseRing(mesh, center, nAxis, wAxis, RungRadius, RungRadius, RingSize,
                                         stopAtoms[s], SecondaryStructure::Coil, true);
        if (prevRing >= 0)
            connectRings(mesh, prevRing, ring, RingSize);
        prevRing = ring;
    }
    emitEllipsoidCap(mesh, tip, tAxis, nAxis, wAxis, RungRadius, RungRadius, RingSize, prevRing, true,
                     tipAtom, SecondaryStructure::Coil, true);
}

void buildNucleicSegment(CartoonMesh &mesh, const QVector<NucleicGuide> &guides,
                         const QVector<NucleicBase> &bases) {
    const int gCount = int(guides.size());
    if (gCount < 2) {
        if (gCount == 1 && !bases.isEmpty() && bases[0].hasRung)
            emitBaseRung(mesh, guides[0].pos, bases[0].tipPos, bases[0].startAtomIndex,
                         bases[0].tipAtomIndex);
        return;
    }

    // Gentle smoothing pass on interior phosphate guide points removes crystallographic BI/BII wobble.
    QVector<Vec> smoothPos(gCount);
    for (int i = 0; i < gCount; ++i)
        smoothPos[i] = guides[i].pos;
    for (int i = 1; i + 1 < gCount; ++i)
        smoothPos[i] = 0.18 * guides[i - 1].pos + 0.64 * guides[i].pos + 0.18 * guides[i + 1].pos;

    QVector<Vec> tangents(gCount);
    for (int i = 0; i < gCount; ++i) {
        const Vec prev = i > 0 ? smoothPos[i - 1] : (2.0 * smoothPos[0] - smoothPos[1]);
        const Vec next =
            i + 1 < gCount ? smoothPos[i + 1] : (2.0 * smoothPos[gCount - 1] - smoothPos[gCount - 2]);
        tangents[i] = 0.5 * (next - prev);
    }

    constexpr double TubeRadius = 0.68;
    constexpr int RingSize = 10;
    constexpr int SubSteps = 6;

    int prevRing = -1;
    int firstRing = -1;
    Vec prevT = Vec::UnitZ();
    Vec currN = Vec::UnitX();
    Vec firstT = Vec::UnitZ(), firstN = Vec::UnitX(), firstW = Vec::UnitY();
    Vec lastT = Vec::UnitZ(), lastN = Vec::UnitX(), lastW = Vec::UnitY();

    for (int seg = 0; seg + 1 < gCount; ++seg) {
        const int firstStep = seg == 0 ? 0 : 1;
        for (int s = firstStep; s <= SubSteps; ++s) {
            const double t = double(s) / SubSteps;
            const auto h =
                evalHermite(smoothPos[seg], tangents[seg], smoothPos[seg + 1], tangents[seg + 1], t);
            if (prevRing < 0) {
                currN = arbitraryPerp(h.tangent);
            } else {
                currN = parallelTransport(currN, prevT, h.tangent);
            }
            const Vec currW = safeNormalized(h.tangent.cross(currN), arbitraryPerp(h.tangent));
            currN = safeNormalized(currW.cross(h.tangent), currN);
            prevT = h.tangent;

            const int atomIdx = t < 0.5 ? guides[seg].atomIndex : guides[seg + 1].atomIndex;
            const int ring = emitEllipseRing(mesh, h.position, currN, currW, TubeRadius, TubeRadius, RingSize,
                                             atomIdx, SecondaryStructure::Coil, true);
            if (firstRing < 0) {
                firstRing = ring;
                firstT = h.tangent;
                firstN = currN;
                firstW = currW;
            }
            lastT = h.tangent;
            lastN = currN;
            lastW = currW;
            if (prevRing >= 0)
                connectRings(mesh, prevRing, ring, RingSize);
            prevRing = ring;
        }
    }

    if (firstRing >= 0)
        emitEllipsoidCap(mesh, smoothPos.first(), firstT, firstN, firstW, TubeRadius, TubeRadius, RingSize,
                         firstRing, false, guides.first().atomIndex, SecondaryStructure::Coil, true);
    if (prevRing >= 0)
        emitEllipsoidCap(mesh, smoothPos.last(), lastT, lastN, lastW, TubeRadius, TubeRadius, RingSize,
                         prevRing, true, guides.last().atomIndex, SecondaryStructure::Coil, true);

    // Emit each nucleotide's base ladder rung anchored directly on the smooth backbone spline.
    for (int i = 0; i < bases.size(); ++i) {
        if (!bases[i].hasRung)
            continue;
        Vec anchor = smoothPos[std::min(i, gCount - 1)];
        if (i + 1 < gCount)
            anchor = evalHermite(smoothPos[i], tangents[i], smoothPos[i + 1], tangents[i + 1], 0.35).position;
        emitBaseRung(mesh, anchor, bases[i].tipPos, bases[i].startAtomIndex, bases[i].tipAtomIndex);
    }
}

} // namespace

QHash<ResidueId, SecondaryStructure> resolveSecondaryStructure(const Document &d) {
    QHash<ResidueId, SecondaryStructure> result;
    QSet<ChainId> unannotatedChains;
    for (const auto &chain : d.chains()) {
        bool hasAmino = false;
        bool hasAnnotation = false;
        for (ResidueId rid : chain.residues) {
            const auto *r = d.findResidue(rid);
            if (!r || !aminoResidue(*r))
                continue;
            hasAmino = true;
            if (r->secondaryStructure != SecondaryStructure::Unknown)
                hasAnnotation = true;
        }
        if (!hasAmino)
            continue;
        if (hasAnnotation) {
            for (ResidueId rid : chain.residues) {
                const auto *r = d.findResidue(rid);
                if (!r || !aminoResidue(*r))
                    continue;
                result.insert(rid, r->secondaryStructure == SecondaryStructure::Unknown
                                       ? SecondaryStructure::Coil
                                       : r->secondaryStructure);
            }
        } else {
            unannotatedChains.insert(chain.id);
        }
    }
    if (!unannotatedChains.isEmpty())
        detectUnannotatedSecondaryStructure(d, unannotatedChains, result);
    return result;
}

CartoonMesh buildCartoon(const Document &d, const QSet<AtomId> &hidden) {
    CartoonMesh mesh;
    mesh.nodes.fill(false, d.atomCount());
    if (d.residues().isEmpty())
        return mesh;

    const auto secondary = resolveSecondaryStructure(d);
    QSet<ResidueId> cartoonResidues;

    for (const auto &chain : d.chains()) {
        QVector<ProteinNode> protSeg;
        QVector<ResidueId> protResIds;
        QVector<NucleicGuide> nucGuides;
        QVector<NucleicBase> nucBases;
        QVector<ResidueId> nucResIds;
        const Residue *lastNucRes = nullptr;

        const auto flushProtein = [&] {
            if (protSeg.size() >= 2) {
                buildProteinSegment(mesh, protSeg);
                for (ResidueId rid : protResIds)
                    cartoonResidues.insert(rid);
            }
            protSeg.clear();
            protResIds.clear();
        };
        const auto flushNucleic = [&] {
            if (nucGuides.size() >= 2 ||
                (nucGuides.size() == 1 && !nucBases.isEmpty() && nucBases[0].hasRung)) {
                // Extend 3' terminal nucleotide smoothly to its O3' atom (matching PyMOL).
                if (lastNucRes) {
                    const int o3 = d.indexOf(lastNucRes->atoms.value("O3'"));
                    if (o3 >= 0 && o3 != nucGuides.last().atomIndex && !hidden.contains(d.atomAt(o3).id)) {
                        const Vec o3Pos = d.atomAt(o3).position;
                        if ((o3Pos - nucGuides.last().pos).norm() < 9.0)
                            nucGuides.append({o3Pos, o3});
                    }
                }
                buildNucleicSegment(mesh, nucGuides, nucBases);
                for (ResidueId rid : nucResIds)
                    cartoonResidues.insert(rid);
            }
            nucGuides.clear();
            nucBases.clear();
            nucResIds.clear();
            lastNucRes = nullptr;
        };

        for (ResidueId rid : chain.residues) {
            const auto *r = d.findResidue(rid);
            if (!r || !polymerResidue(*r)) {
                flushProtein();
                flushNucleic();
                continue;
            }
            if (aminoResidue(*r)) {
                flushNucleic();
                const int caIdx = d.indexOf(r->atoms.value("CA"));
                if (caIdx < 0 || hidden.contains(d.atomAt(caIdx).id)) {
                    flushProtein();
                    continue;
                }
                const Vec caPos = d.atomAt(caIdx).position;
                if (!protSeg.isEmpty() && (caPos - protSeg.last().ca).norm() > 4.5)
                    flushProtein();
                ProteinNode node;
                node.ca = caPos;
                node.caIndex = caIdx;
                node.ss = secondary.value(rid, SecondaryStructure::Coil);
                const int cIdx = d.indexOf(r->atoms.value("C"));
                const int oIdx = d.indexOf(r->atoms.value("O"));
                if (cIdx >= 0 && oIdx >= 0) {
                    node.cPos = d.atomAt(cIdx).position;
                    node.oPos = d.atomAt(oIdx).position;
                    node.hasCO = true;
                }
                protSeg.append(node);
                protResIds.append(rid);
            } else if (nucleicResidue(*r)) {
                flushProtein();
                const int guideIdx = nucleicGuideAtom(d, *r);
                if (guideIdx < 0 || hidden.contains(d.atomAt(guideIdx).id)) {
                    flushNucleic();
                    continue;
                }
                const Vec guidePos = d.atomAt(guideIdx).position;
                if (!nucGuides.isEmpty() && (guidePos - nucGuides.last().pos).norm() > 9.0)
                    flushNucleic();
                nucGuides.append({guidePos, guideIdx});
                nucBases.append(nucleicBaseRung(d, *r, guideIdx));
                nucResIds.append(rid);
                lastNucRes = r;
            }
        }
        flushProtein();
        flushNucleic();
    }

    if (cartoonResidues.isEmpty())
        return mesh;

    mesh.hasPolymer = true;
    for (const auto &r : d.residues()) {
        if (cartoonResidues.contains(r.id)) {
            const int guide = aminoResidue(r) ? d.indexOf(r.atoms.value("CA")) : nucleicGuideAtom(d, r);
            if (guide >= 0)
                mesh.nodes[guide] = true;
            for (AtomId id : r.atoms)
                if (d.indexOf(id) != guide)
                    mesh.covered.insert(id);
        } else if (!polymerResidue(r) && waterResidue(r.code)) {
            // In macromolecule cartoon view, hide solvent (water) residues so the structure stays clean.
            for (AtomId id : r.atoms)
                mesh.covered.insert(id);
        }
    }

    return mesh;
}

} // namespace mf
