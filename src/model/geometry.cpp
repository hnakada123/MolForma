// SPDX-License-Identifier: GPL-2.0-or-later
#include "model/geometry.h"
#include "foundation/i18n.h"
#include <Eigen/Eigenvalues>
#include <Eigen/SVD>
#include <QHash>
#include <cmath>
#include <numbers>
#include <numeric>
namespace mf {
static constexpr double rad = 3.14159265358979323846 / 180;
Vec unit(const Vec &v) {
    if (v.norm() < 1e-10)
        fail(tr("方向を決められません（重なった原子または直線配置）。"));
    return v.normalized();
}
Mat rotation(const Vec &a, double d) {
    return Eigen::AngleAxisd(d * rad, unit(a)).toRotationMatrix();
}
Mat alignVectors(const Vec &a, const Vec &b) {
    return Eigen::Quaterniond::FromTwoVectors(unit(a), unit(b)).toRotationMatrix();
}
std::pair<Mat, Vec> fitPoints(const QVector<Vec> &p, const QVector<Vec> &q) {
    if (p.isEmpty() || p.size() != q.size())
        fail(tr("対応する接続点が必要です。"));
    Vec cp = Vec::Zero(), cq = Vec::Zero();
    for (int i = 0; i < p.size(); ++i) {
        cp += p[i];
        cq += q[i];
    }
    cp /= p.size();
    cq /= q.size();
    Mat r = Mat::Identity();
    if (p.size() == 2)
        r = alignVectors(p[1] - p[0], q[1] - q[0]);
    else if (p.size() > 2) {
        Mat h = Mat::Zero();
        for (int i = 0; i < p.size(); ++i)
            h += (p[i] - cp) * (q[i] - cq).transpose();
        Eigen::JacobiSVD<Mat> svd(h, Eigen::ComputeFullU | Eigen::ComputeFullV);
        Mat sign = Mat::Identity();
        sign(2, 2) = (svd.matrixV() * svd.matrixU().transpose()).determinant() < 0 ? -1 : 1;
        r = svd.matrixV() * sign * svd.matrixU().transpose();
    }
    return {r, cq - r * cp};
}
void transform(Document &d, const AtomIds &ids, const Mat &r, const Vec &shift, const Vec &origin) {
    const auto atoms = d.indicesOf(ids);
    for (int i : atoms) {
        const auto &a = d.atomAt(i);
        const Vec p = origin + r * (a.position - origin) + shift;
        if (a.fixed && (p - a.position).norm() > 1e-7)
            fail(tr("固定原子を動かす操作です。固定を解除してください。"));
    }
    for (int i : atoms) {
        const Vec p = origin + r * (d.atomAt(i).position - origin) + shift;
        d.setAtomPositionAt(i, p);
    }
}
UniformGrid uniformGrid(const Vec &low, const Vec &high, int divisions) {
    const Vec extent = (high - low).cwiseMax(Vec::Constant(1e-6));
    UniformGrid grid;
    grid.spacing = extent.maxCoeff() / std::max(1, divisions);
    for (int axis = 0; axis < 3; ++axis) {
        grid.divisions[axis] = std::max(1, int(std::ceil(extent[axis] / grid.spacing - 1e-9)));
        grid.origin[axis] = (low[axis] + high[axis] - grid.divisions[axis] * grid.spacing) / 2;
    }
    return grid;
}
Vec centroid(const Document &d, const AtomIds &ids) {
    if (ids.isEmpty())
        fail(tr("原子を選択してください。"));
    Vec sum = Vec::Zero();
    for (AtomId id : ids)
        sum += d.atom(id).position;
    return sum / ids.size();
}
bool isThreeDimensional(const Document &d) {
    if (d.atomCount() < 4)
        return false;
    Vec mean = Vec::Zero();
    for (const auto &a : d.atoms())
        mean += a.position;
    mean /= d.atomCount();
    Mat spread = Mat::Zero();
    for (const auto &a : d.atoms()) {
        const Vec delta = a.position - mean;
        spread += delta * delta.transpose();
    }
    return Eigen::SelfAdjointEigenSolver<Mat>(spread / d.atomCount()).eigenvalues()(0) > 0.1;
}
QVector<std::pair<AtomId, AtomId>> hydrogenBonds(const Document &d) {
    QVector<std::pair<AtomId, AtomId>> found;
    const int n = d.atomCount();
    if (n > 5000)
        return found;
    const auto polar = [](const QString &e) { return e == "N" || e == "O" || e == "F"; };
    const auto &atoms = d.atoms();
    const auto &bonds = d.bonds();
    QVector<int> acceptors;
    for (int i = 0; i < n; ++i)
        if (!atoms[i].ghost && polar(atoms[i].element))
            acceptors << i;
    // The donor of each hydrogen: the other end of its only bond (dative bonds left out).
    for (int k = 0; k < n; ++k) {
        const auto &h = atoms[k];
        if (h.element != "H" || h.ghost)
            continue;
        int deg = 0, partner = -1;
        for (int bIdx : d.bondIndicesAt(k)) {
            const auto &b = bonds[bIdx];
            if (b.kind == BondKind::Dative)
                continue;
            ++deg;
            partner = d.indexOf(b.a == h.id ? b.b : b.a);
        }
        if (deg != 1 || partner < 0 || !polar(atoms[partner].element))
            continue;
        const Vec donor = atoms[partner].position;
        for (int i : std::as_const(acceptors)) {
            const auto &a = atoms[i];
            if (i == partner)
                continue;
            const double distance = (a.position - h.position).norm();
            if (distance < 1.5 || distance > 2.6)
                continue;
            const double cosine =
                (donor - h.position).normalized().dot((a.position - h.position).normalized());
            if (cosine <= std::cos(120 * std::numbers::pi / 180))
                found.append({h.id, a.id});
        }
    }
    return found;
}
double measure(const Document &d, const AtomIds &ids) {
    QVector<Vec> p;
    p.reserve(ids.size());
    for (AtomId id : ids)
        p << d.atom(id).position;
    return measure(p);
}
double measure(const QVector<Vec> &p) {
    if (p.size() == 2)
        return (p[1] - p[0]).norm();
    if (p.size() == 3)
        return std::acos(std::clamp(unit(p[0] - p[1]).dot(unit(p[2] - p[1])), -1., 1.)) / rad;
    if (p.size() == 4) {
        Vec axis = unit(p[2] - p[1]), a = p[0] - p[1], b = p[3] - p[2];
        a -= a.dot(axis) * axis;
        b -= b.dot(axis) * axis;
        unit(a);
        unit(b);
        double angle = std::atan2(axis.cross(a).dot(b), a.dot(b)) / rad;
        return angle <= -180 + 1e-9 ? 180 : angle;
    }
    fail(tr("2〜4原子を順番に選択してください。"));
}
// Atoms that move when a measurement changes at `moving`: the far side of the bond, or for
// atoms that are not bonded, the whole molecule containing `moving` (e.g. the second monomer
// of a dimer), so hydrogen-bond and intermolecular distances can be set.
static AtomIds movingSide(const Document &d, AtomId fixed, AtomId moving) {
    if (d.bond(fixed, moving))
        return d.bondSide(fixed, moving);
    auto side = d.component(moving);
    if (side.contains(fixed))
        fail(tr(
            "同じ分子内で結合していない原子間の寸法は変更できません。結合した原子か、別々の分子の原子を選択"
            "してください。"));
    return side;
}
void setDimension(Document &d, const AtomIds &ids, double value) {
    if (!std::isfinite(value))
        fail(tr("寸法は有限値を指定してください。"));
    double current = measure(d, ids);
    if (ids.size() == 2) {
        if (value <= 0)
            fail(tr("距離は正の値にしてください。"));
        transform(d, movingSide(d, ids[0], ids[1]), Mat::Identity(),
                  unit(d.atom(ids[1]).position - d.atom(ids[0]).position) * (value - current));
    } else if (ids.size() == 3) {
        if (value <= 0 || value >= 180)
            fail(tr("角度は0°より大きく180°未満にしてください。"));
        Vec o = d.atom(ids[1]).position;
        transform(d, movingSide(d, ids[1], ids[2]),
                  rotation((d.atom(ids[2]).position - o).cross(d.atom(ids[0]).position - o), current - value),
                  Vec::Zero(), o);
    } else {
        const auto side = movingSide(d, ids[1], ids[2]);
        if (!side.contains(ids[3]))
            fail(tr("4番目の原子が3番目の原子と同じ分子にないため、二面角を変更できません。"));
        Vec a = d.atom(ids[1]).position, b = d.atom(ids[2]).position;
        transform(d, side, rotation(b - a, value - current), Vec::Zero(), b);
    }
}
void orient(Document &d, const AtomIds &ids) {
    if (ids.isEmpty() || ids.size() > 3)
        fail(tr("原点・+X・XY面の順に1〜3原子を選択してください。"));
    Vec o = d.atom(ids[0]).position;
    Mat r = Mat::Identity();
    if (ids.size() > 1)
        r = alignVectors(d.atom(ids[1]).position - o, Vec::UnitX());
    if (ids.size() == 3) {
        Vec p = r * (d.atom(ids[2]).position - o);
        if (std::hypot(p.y(), p.z()) < 1e-9)
            fail(tr("3原子が直線上にあります。"));
        r = rotation(Vec::UnitX(), -std::atan2(p.z(), p.y()) / rad) * r;
    }
    transform(d, d.atomIds(), r, -r * o);
    for (int i = 0; i < d.pointCharges().size(); ++i)
        d.setPointChargePositionAt(i, r * (d.pointCharges()[i].position - o));
}
void centerMass(Document &d, const AtomIds &selection, bool principal) {
    auto ids = selection.isEmpty() ? d.atomIds() : selection;
    if (ids.isEmpty())
        fail(tr("分子が空です。"));
    const auto atoms = d.indicesOf(ids);
    Vec center = Vec::Zero();
    double total = 0;
    for (int i : atoms) {
        const auto &a = d.atomAt(i);
        double m = a.mass > 0 ? a.mass : a.isotope ? a.isotope : element(a.element).mass;
        center += m * a.position;
        total += m;
    }
    center /= total;
    Mat r = Mat::Identity();
    if (principal) {
        Mat inertia = Mat::Zero();
        for (int i : atoms) {
            const auto &a = d.atomAt(i);
            Vec p = a.position - center;
            double m = a.mass > 0 ? a.mass : a.isotope ? a.isotope : element(a.element).mass;
            inertia += m * (p.squaredNorm() * Mat::Identity() - p * p.transpose());
        }
        Eigen::SelfAdjointEigenSolver<Mat> e(inertia);
        if (e.info() != Eigen::Success)
            fail(tr("慣性軸を計算できません。"));
        r = e.eigenvectors().transpose();
        if (r.determinant() < 0)
            r.row(2) *= -1;
    }
    transform(d, ids, r, -r * center);
    // Moving the whole structure moves its frame: the point charges go along, as with orient.
    if (QSet<AtomId>(ids.begin(), ids.end()).size() == d.atomCount())
        for (int i = 0; i < d.pointCharges().size(); ++i)
            d.setPointChargePositionAt(i, r * (d.pointCharges()[i].position - center));
}
Vec internalPoint(const Vec &a, const Vec &b, const Vec &c, double length, double angle, double dihedral) {
    Vec bc = unit(c - b), normal = unit((b - a).cross(bc)), tangent = normal.cross(bc);
    return c + length * (-std::cos(angle * rad) * bc +
                         std::sin(angle * rad) *
                             (std::cos(dihedral * rad) * tangent + std::sin(dihedral * rad) * normal));
}
int rotationalSymmetryNumber(const Document &d) {
    Document real;
    for (const auto &a : d.atoms())
        if (!a.ghost)
            real.addAtom(a);
    if (real.atomCount() < 2)
        return 0;
    const auto group = pointGroup(real);
    if (group.name.isEmpty())
        return 0;
    if (group.name.contains("∞")) // Linear: 2 with a center of inversion (D∞h), otherwise 1 (C∞v).
        return group.name == "D∞h" ? 2 : 1;
    return int(std::count_if(group.operations.begin(), group.operations.end(),
                             [](const SymmetryOperation &op) { return op.matrix.determinant() > 0; }));
}
Superposition superpose(const Document &moving, const Document &reference) {
    if (moving.atomCount() != reference.atomCount() || moving.isEmpty())
        fail(tr("原子数が異なります（%1 / %2）。同じ原子を同じ順番で含む構造を比較してください。")
                 .arg(moving.atomCount())
                 .arg(reference.atomCount()));
    QVector<Vec> from, to;
    for (int i = 0; i < moving.atomCount(); ++i) {
        if (moving.atomAt(i).element != reference.atomAt(i).element)
            fail(tr("原子%1の元素が異なります（%2 / %3）。原子の順番が同じ構造を比較してください。")
                     .arg(i + 1)
                     .arg(moving.atomAt(i).element, reference.atomAt(i).element));
        from << moving.atomAt(i).position;
        to << reference.atomAt(i).position;
    }
    Superposition s;
    std::tie(s.rotation, s.shift) = fitPoints(from, to);
    double raw = 0, all = 0, heavy = 0;
    int heavyCount = 0;
    for (int i = 0; i < from.size(); ++i) {
        raw += (from[i] - to[i]).squaredNorm();
        const double d = (s.rotation * from[i] + s.shift - to[i]).squaredNorm();
        all += d;
        s.maximum = std::max(s.maximum, std::sqrt(d));
        if (moving.atomAt(i).element != "H") {
            heavy += d;
            ++heavyCount;
        }
    }
    s.raw = std::sqrt(raw / from.size());
    s.rmsd = std::sqrt(all / from.size());
    s.heavyRmsd = heavyCount ? std::sqrt(heavy / heavyCount) : 0;
    return s;
}
namespace {
// Rotation axis and order of a proper operation, or the axis of an improper one (the eigenvector
// of eigenvalue -1 for mirrors and rotation-reflections).
std::pair<Vec, int> operationAxis(const Mat &m) {
    const bool proper = m.determinant() > 0;
    const Mat r = proper ? m : Mat(-m);
    Eigen::EigenSolver<Mat> solver(r);
    Vec axis = Vec::UnitZ();
    for (int k = 0; k < 3; ++k)
        if (std::abs(solver.eigenvalues()[k] - std::complex<double>(1, 0)) < 1e-6)
            axis = solver.eigenvectors().col(k).real().normalized();
    const double angle = std::acos(std::clamp((r.trace() - 1) / 2, -1., 1.));
    // For an improper operation -R is a rotation; S_n = σh·C_n has -S_n = C_{2}·... so use the
    // rotation part of m itself: m = σ(axis)·C(θ), with angle θ = π - angle of -m.
    const double theta = proper ? angle : std::numbers::pi - angle;
    const int order = theta < 1e-6 ? 1 : int(std::round(2 * std::numbers::pi / theta));
    return {axis, order};
}
QString groupName(const QVector<SymmetryOperation> &ops, Vec &principal) {
    struct Axis {
        Vec direction;
        int order = 1;
        bool improper = false; // An S_2n (not a mirror or inversion) about it.
    };
    QVector<Axis> axes;
    QVector<Vec> mirrors;
    bool inversion = false;
    const auto axisIndex = [&](const Vec &v) {
        for (int i = 0; i < axes.size(); ++i)
            if (std::abs(axes[i].direction.dot(v)) > 1 - 1e-4)
                return i;
        axes.append({v, 1, false});
        return int(axes.size()) - 1;
    };
    for (const auto &op : ops) {
        const Mat &m = op.matrix;
        if ((m - Mat::Identity()).norm() < 1e-6)
            continue;
        if ((m + Mat::Identity()).norm() < 1e-6) {
            inversion = true;
            continue;
        }
        const auto [axis, order] = operationAxis(m);
        if (m.determinant() > 0) {
            auto &a = axes[axisIndex(axis)];
            a.order = std::max(a.order, order);
        } else if (std::abs(m.trace() - 1) < 1e-6)
            mirrors << axis; // Normal of the mirror plane.
        else
            axes[axisIndex(axis)].improper = true;
    }
    int highest = 1, cubic = 0;
    for (const auto &a : axes) {
        highest = std::max(highest, a.order);
        cubic += a.order >= 3;
    }
    if (cubic > 1) {
        const bool five = std::any_of(axes.begin(), axes.end(), [](const auto &a) { return a.order == 5; });
        const bool four = std::any_of(axes.begin(), axes.end(), [](const auto &a) { return a.order == 4; });
        principal = axes.first().direction;
        if (five)
            return inversion ? "Ih" : "I";
        if (four)
            return inversion ? "Oh" : "O";
        return inversion ? "Th" : mirrors.isEmpty() ? "T" : "Td";
    }
    if (highest < 2) {
        principal = mirrors.isEmpty() ? Vec::UnitZ() : mirrors.first();
        return !mirrors.isEmpty() ? "Cs" : inversion ? "Ci" : "C1";
    }
    // The principal axis: highest order, preferring an S_2n axis, then the most mirrors through it.
    int main = -1, bestScore = -1;
    for (int i = 0; i < axes.size(); ++i) {
        if (axes[i].order != highest)
            continue;
        int score = axes[i].improper ? 1000 : 0;
        for (const auto &normal : mirrors)
            score += std::abs(normal.dot(axes[i].direction)) < 1e-3;
        if (score > bestScore) {
            bestScore = score;
            main = i;
        }
    }
    const Vec z = axes[main].direction;
    principal = z;
    int perpendicular = 0, vertical = 0;
    for (int i = 0; i < axes.size(); ++i)
        perpendicular += i != main && axes[i].order >= 2 && std::abs(axes[i].direction.dot(z)) < 1e-3;
    bool horizontal = false;
    for (const auto &normal : mirrors) {
        horizontal |= std::abs(normal.dot(z)) > 1 - 1e-3;
        vertical += std::abs(normal.dot(z)) < 1e-3;
    }
    const auto n = QString::number(highest);
    if (perpendicular >= highest)
        return "D" + n + (horizontal ? "h" : vertical >= highest ? "d" : "");
    if (horizontal)
        return "C" + n + "h";
    if (vertical >= highest)
        return "C" + n + "v";
    if (axes[main].improper)
        return "S" + QString::number(2 * highest);
    return "C" + n;
}
} // namespace
PointGroup pointGroup(const Document &d, double tolerance) {
    PointGroup group;
    const int n = d.atomCount();
    if (n == 0 || n > 200 || !(tolerance > 0))
        return group;
    QVector<QString> kind(n);
    QVector<Vec> p(n);
    for (int i = 0; i < n; ++i) {
        const auto &a = d.atomAt(i);
        kind[i] = QString("%1%2/%3/%4").arg(a.ghost ? "@" : "", a.element).arg(a.isotope).arg(a.mass);
        group.center += a.position;
    }
    group.center /= n;
    for (int i = 0; i < n; ++i)
        p[i] = d.atomAt(i).position - group.center;
    // The atom permutation of an operation, or empty if some atom has no partner within tolerance.
    const auto images = [&](const Mat &m, double &worst) {
        QVector<int> image(n, -1);
        worst = 0;
        for (int i = 0; i < n; ++i) {
            const Vec q = m * p[i];
            double best = tolerance;
            for (int j = 0; j < n; ++j)
                if (kind[j] == kind[i] && (p[j] - q).norm() <= best) {
                    best = (p[j] - q).norm();
                    image[i] = j;
                }
            if (image[i] < 0)
                return QVector<int>();
            worst = std::max(worst, best);
        }
        return image;
    };
    QVector<int> identity(n);
    std::iota(identity.begin(), identity.end(), 0);
    group.operations << SymmetryOperation{Mat::Identity(), identity};
    if (n == 1) {
        group.name = "Kh";
        return group;
    }
    double worst = 0;
    const auto add = [&](const Mat &m) {
        // Within tolerance, products of the found operations only approximate group elements;
        // distinct elements differ by far more (C8 steps: about 1.1 in this norm).
        for (const auto &op : group.operations)
            if ((op.matrix - m).norm() < .3)
                return true;
        double error;
        const auto image = images(m, error);
        if (image.isEmpty())
            return false;
        worst = std::max(worst, error);
        group.operations << SymmetryOperation{m, image};
        return true;
    };
    // Linear molecules: all atoms on one line through the centroid.
    Vec far = p[0];
    for (const auto &v : p)
        if (v.norm() > far.norm())
            far = v;
    bool linear = far.norm() > tolerance;
    for (const auto &v : p)
        linear = linear && v.cross(far.normalized()).norm() < tolerance;
    if (linear) {
        group.axis = far.normalized();
        group.name = add(-Mat::Identity()) ? "D∞h" : "C∞v";
        group.deviation = worst;
        return group;
    }
    // Candidate directions: through atoms, midpoints of equivalent pairs, normals of the planes
    // they span, their differences (mirror normals) and the principal axes of the positions.
    QVector<Vec> directions;
    const auto direction = [&](const Vec &v) {
        if (v.norm() < tolerance)
            return;
        const Vec u = v.normalized();
        for (const auto &a : directions)
            if (std::abs(a.dot(u)) > 1 - 1e-6)
                return;
        directions << u;
    };
    Mat spread = Mat::Zero();
    for (const auto &v : p)
        spread += v * v.transpose();
    Eigen::SelfAdjointEigenSolver<Mat> principal(spread);
    for (int k = 0; k < 3; ++k)
        direction(principal.eigenvectors().col(k));
    for (int i = 0; i < n; ++i) {
        direction(p[i]);
        for (int j = i + 1; j < n; ++j)
            if (kind[i] == kind[j] && std::abs(p[i].norm() - p[j].norm()) < 2 * tolerance) {
                direction(p[i] + p[j]);
                direction(p[i].cross(p[j]));
                direction(p[i] - p[j]);
            }
    }
    add(-Mat::Identity());
    for (const auto &u : directions) {
        add(Mat::Identity() - 2 * u * u.transpose());
        for (int order = 2; order <= 8; ++order) {
            const Mat c = Eigen::AngleAxisd(2 * std::numbers::pi / order, u).toRotationMatrix();
            if (!add(c))
                continue;
            for (int k = 2; k < order; ++k)
                add(Eigen::AngleAxisd(2 * std::numbers::pi * k / order, u).toRotationMatrix());
        }
        for (int order : {4, 6, 8, 10, 12})
            add((Mat::Identity() - 2 * u * u.transpose()) *
                Eigen::AngleAxisd(2 * std::numbers::pi / order, u).toRotationMatrix());
    }
    // Close under composition, so tolerance cannot leave a partial group (Ih has 120 operations).
    for (int a = 0; a < group.operations.size() && group.operations.size() <= 240; ++a)
        for (int b = 0; b < group.operations.size() && group.operations.size() <= 240; ++b)
            add(group.operations[a].matrix * group.operations[b].matrix);
    if (group.operations.size() > 240)
        return PointGroup{};
    group.deviation = worst;
    group.name = groupName(group.operations, group.axis);
    return group;
}
double symmetrize(Document &d, const PointGroup &group) {
    if (group.name.isEmpty() || group.operations.isEmpty())
        fail(tr("点群が決まっていません。"));
    const int n = d.atomCount();
    QVector<Vec> next(n, Vec::Zero());
    for (int i = 0; i < n; ++i) {
        for (const auto &op : group.operations) {
            if (op.image.size() != n)
                fail(tr("点群の判定後に分子が変わりました。もう一度判定してください。"));
            next[i] += op.matrix.transpose() * (d.atomAt(op.image[i]).position - group.center);
        }
        next[i] /= group.operations.size();
        if (group.name.contains("∞")) // Linear: onto the axis.
            next[i] = next[i].dot(group.axis) * group.axis;
        next[i] += group.center;
    }
    double moved = 0;
    for (int i = 0; i < n; ++i) {
        const double distance = (next[i] - d.atomAt(i).position).norm();
        if (d.atomAt(i).fixed && distance > 1e-7)
            fail(tr("固定原子%1が動くため対称化できません。固定を解除してください。").arg(i + 1));
        moved = std::max(moved, distance);
    }
    for (int i = 0; i < n; ++i)
        d.setAtomPositionAt(i, next[i]);
    return moved;
}
double symmetrizeToPointGroup(Document &d, double tolerance) {
    double moved = 0;
    auto current = pointGroup(d, tolerance);
    for (int pass = 0; pass < 5 && !current.name.isEmpty(); ++pass) {
        moved = std::max(moved, symmetrize(d, current));
        const auto next = pointGroup(d, tolerance);
        if (next.name != current.name || next.deviation < 1e-10)
            break;
        current = next;
    }
    return moved;
}
} // namespace mf
