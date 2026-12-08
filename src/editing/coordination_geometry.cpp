// SPDX-License-Identifier: GPL-2.0-or-later
#include "editing/coordination_geometry.h"
#include "foundation/i18n.h"
#include <Eigen/SVD>
#include <QMap>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace mf {
namespace {
LigandFitResult solveFitted(const Vec &origin, const QString &centerElement,
                            const QVector<TargetSiteSpec> &targetSites, const LigandGeometryInput &ligand,
                            double twist, bool preserveSiteOrder) {
    QVector<Vec> points = ligand.positions;
    QVector<Vec> anchors;
    anchors.reserve(ligand.anchorCount());
    for (int idx : ligand.donors) {
        if (idx < 0 || idx >= points.size())
            fail(tr("部品の原子参照が不正です。"));
        anchors << points[idx];
    }
    for (const auto &members : ligand.hapto) {
        Vec sum = Vec::Zero();
        if (members.size() < 2)
            fail(tr("η配位の原子群には2原子以上が必要です。"));
        for (int m : members) {
            if (m < 0 || m >= points.size())
                fail(tr("部品の原子参照が不正です。"));
            sum += points[m];
        }
        anchors << sum / members.size();
    }
    QVector<Vec> sites;
    sites.reserve(targetSites.size());
    for (const auto &s : targetSites)
        sites << unit(s.direction);

    Mat r = Mat::Identity();
    Vec shift = Vec::Zero();
    QVector<int> order(targetSites.size());
    std::iota(order.begin(), order.end(), 0);

    if (ligand.metalCenter) {
        const Vec metal = *ligand.metalCenter;
        QVector<Vec> directions;
        directions.reserve(anchors.size());
        for (const auto &a : anchors) {
            if ((a - metal).norm() < 1e-6)
                fail(tr("部品の供与原子が配位中心の位置にあります。"));
            directions << unit(a - metal);
        }
        if (anchors.size() == 1) {
            // One donor or one eta group: along its site, turned about it by the twist.
            r = rotation(sites[0], twist) * alignVectors(directions[0], sites[0]);
        } else {
            double best = std::numeric_limits<double>::infinity();
            QVector<int> trial = order;
            do {
                Eigen::Matrix3d h = Eigen::Matrix3d::Zero();
                for (int k = 0; k < directions.size(); ++k)
                    h += directions[k] * sites[trial[k]].transpose();
                Eigen::JacobiSVD<Eigen::Matrix3d> svd(h, Eigen::ComputeFullU | Eigen::ComputeFullV);
                Mat turn = svd.matrixV() * svd.matrixU().transpose();
                if (turn.determinant() < 0) {
                    Mat v = svd.matrixV();
                    v.col(2) *= -1;
                    turn = v * svd.matrixU().transpose();
                }
                double error = 0;
                for (int k = 0; k < directions.size(); ++k)
                    error += (turn * directions[k] - sites[trial[k]]).squaredNorm();
                if (error < best - 1e-12) {
                    best = error;
                    r = turn;
                    order = trial;
                }
            } while (!preserveSiteOrder && std::next_permutation(trial.begin(), trial.end()));
        }
        // The donors may sit off their sites (bite angles) by a little, not by a site.
        double worst = 0;
        for (int k = 0; k < directions.size(); ++k)
            worst =
                std::max(worst, std::acos(std::clamp((r * directions[k]).dot(sites[order[k]]), -1.0, 1.0)));
        if (worst * 180 / M_PI > 25)
            fail(tr("選んだサイトの配置がこの配位子に合いません（供与原子の向きが最大 %1° ずれます）。"
                    "隣り合うサイト（fac・merなど配位子の形に合う組）を選んでください。")
                     .arg(qRound(worst * 180 / M_PI)));
        shift = origin - r * metal;
    } else {
        // A part without its metal's place: the anchors onto the points of the sites.
        if (anchors.size() < 3 || !ligand.hapto.isEmpty())
            fail(tr("この部品には配位中心の位置がないため、η配位・2座以下の当てはめに使えません。"));
        QVector<Vec> targets;
        targets.reserve(anchors.size());
        for (int k = 0; k < anchors.size(); ++k)
            targets << origin + targetSites[k].direction * targetSites[k].distance;
        const auto fit = fitPoints(anchors, targets);
        r = fit.first;
        shift = fit.second;
        double worst = 0;
        for (int k = 0; k < anchors.size(); ++k)
            worst = std::max(worst, (r * anchors[k] + shift - targets[k]).norm());
        if (worst > .45)
            fail(tr("供与原子の配置とサイトの配置が合いません。サイト・配位距離を変更してください。"));
    }

    for (auto &p : points)
        p = r * p + shift;

    // Nothing but the donors and the eta groups comes close to the metal.
    QSet<int> bound(ligand.donors.begin(), ligand.donors.end());
    for (const auto &g : ligand.hapto)
        for (int m : g)
            bound.insert(m);
    const double metalRadius = element(centerElement).radius;
    for (int i = 0; i < points.size(); ++i)
        if (!bound.contains(i) &&
            (points[i] - origin).norm() < .8 * (metalRadius + element(ligand.elements[i]).radius))
            fail(tr("供与原子以外の原子が配位中心に近すぎます。サイト・距離・回転角を変更してください。"));

    return {std::move(points), std::move(order), true};
}
} // namespace

LigandFitResult solveLigandPlacement(const Vec &origin, const QString &centerElement,
                                     const QVector<TargetSiteSpec> &targetSites,
                                     const LigandGeometryInput &ligand, double twist,
                                     bool preserveSiteOrder) {
    const int needed = ligand.anchorCount();
    if (needed < 1 || targetSites.size() != needed)
        fail(tr("配位子の供与原子数（η配位は1つ）に合う %n サイトを選択してください。", nullptr,
                std::max(needed, 1)));
    if (ligand.metalCenter || !ligand.hapto.isEmpty() || needed > 2)
        return solveFitted(origin, centerElement, targetSites, ligand, twist, preserveSiteOrder);

    QVector<Vec> targets;
    targets.reserve(targetSites.size());
    for (const auto &s : targetSites)
        targets << origin + s.direction * s.distance;

    QVector<Vec> points = ligand.positions;
    QVector<Vec> anchors;
    anchors.reserve(ligand.donors.size());
    for (int idx : ligand.donors)
        anchors << points[idx];

    Mat r;
    Vec shift;
    if (targetSites.size() == 1) {
        Vec average = Vec::Zero();
        for (const auto &p : points)
            average += p;
        average /= points.size();
        Vec away = average - anchors[0];
        if (away.norm() < 1e-8)
            away = Vec::UnitX();
        const Vec dir = unit(targets[0] - origin);
        r = rotation(dir, twist) * alignVectors(away, dir);
        shift = targets[0] - r * anchors[0];
    } else {
        if (unit(targets[0] - origin).dot(unit(targets[1] - origin)) < -.9)
            fail(tr("二座配位子には隣接するシスサイトを指定してください。"));
        if (std::abs((anchors[1] - anchors[0]).norm() - (targets[1] - targets[0]).norm()) > .18)
            fail(tr("供与原子間隔とサイト間隔が合いません。配位距離を調整してください。"));
        const auto rt = fitPoints(anchors, targets);
        r = rt.first;
        shift = rt.second;
        Vec average = Vec::Zero();
        for (const auto &p : points)
            average += r * p + shift;
        average /= points.size();
        const Vec mid = (targets[0] + targets[1]) * .5, axis = unit(targets[1] - targets[0]);
        Vec tail = average - mid, away = mid - origin;
        tail -= tail.dot(axis) * axis;
        away -= away.dot(axis) * axis;
        if (tail.norm() > 1e-8 && away.norm() > 1e-8) {
            const double angle =
                std::atan2(axis.dot(unit(tail).cross(unit(away))), unit(tail).dot(unit(away))) * 180 / M_PI;
            const Mat turn = rotation(axis, angle + twist);
            shift = mid + turn * (shift - mid);
            r = turn * r;
        }
    }

    for (auto &p : points)
        p = r * p + shift;

    QMap<int, QList<int>> neighbors;
    for (const auto &[a, b] : ligand.bonds) {
        neighbors[a] << b;
        neighbors[b] << a;
    }
    const QSet<int> donors(ligand.donors.begin(), ligand.donors.end());
    for (int donor : donors) {
        QList<int> heavy, hydrogens;
        for (int n : neighbors[donor]) {
            if (ligand.elements[n] != "H")
                heavy << n;
            else if (neighbors[n].size() == 1)
                hydrogens << n;
        }
        if (heavy.size() != 1 || hydrogens.isEmpty())
            continue;
        const Vec axis = unit(points[heavy[0]] - points[donor]);
        Vec lone = Vec::Zero();
        for (int h : hydrogens)
            lone -= unit(points[h] - points[donor]);
        lone -= lone.dot(axis) * axis;
        Vec target = origin - points[donor];
        target -= target.dot(axis) * axis;
        if (lone.norm() < 1e-8 || target.norm() < 1e-8)
            continue;
        const double angle =
            std::atan2(axis.dot(unit(lone).cross(unit(target))), unit(lone).dot(unit(target))) * 180 / M_PI;
        const Mat turn = rotation(axis, angle);
        for (int h : hydrogens)
            points[h] = points[donor] + turn * (points[h] - points[donor]);
    }

    const double metalRadius = element(centerElement).radius;
    for (int i = 0; i < points.size(); ++i)
        if (!donors.contains(i) &&
            (points[i] - origin).norm() < metalRadius + element(ligand.elements[i]).radius)
            fail(tr("供与原子以外の原子が配位中心に近すぎます。サイト・距離・回転角を変更してください。"));

    QVector<int> order(targetSites.size());
    std::iota(order.begin(), order.end(), 0);
    return {std::move(points), std::move(order), false};
}
} // namespace mf
