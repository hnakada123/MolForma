// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/coordination_page.h"
#include "editing/coordination.h"
#include "foundation/i18n.h"
#include <QRegularExpression>
#include <QtWidgets>

namespace mf {
namespace {
QString value(QComboBox *b) {
    return b->currentData().toString();
}
QList<int> integers(const QString &s) {
    QList<int> result;
    for (const auto &part : s.split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts)) {
        bool ok;
        const int n = part.toInt(&ok);
        if (!ok)
            fail(tr("整数をカンマまたは空白で区切ってください。"));
        result << n;
    }
    return result;
}
} // namespace

CoordinationPage::CoordinationPage(EditorContext &editorServices, UiServices &uiServices,
                                   std::function<Template()> templateProvider,
                                   std::function<double()> twistProvider, QWidget *parent)
    : PropertyPage(editorServices, uiServices, parent), currentTemplate(std::move(templateProvider)),
      twistAngle(std::move(twistProvider)) {
    auto *f = form();
    // The notes in the cards, as on the other pages.
    section(f, QT_TR_NOOP("配位形状"));
    auto *intro = new QLabel(tr("配位中心またはその配位子を3D画面で選んでから操作します。"
                                "空いているサイトは紫の番号で表示します。"));
    intro->setWordWrap(true);
    intro->setProperty("caption", true);
    f->addRow(intro);
    geometryBox = choices(f, tr("配位形状"), geometryLabels(), geometryNames());
    geometryBox->setCurrentIndex(6);
    geometryBox->setObjectName("coordinationGeometry");
    distance = number(f, tr("中心–供与原子 / Å"), 2.1, .1, 20);
    distance->setObjectName("coordinationDistance");
    oxidation = new QSpinBox;
    oxidation->setObjectName("coordinationOxidation");
    oxidation->setRange(-8, 12);
    oxidation->setValue(2);
    oxidation->setToolTip(tr("構造準備の補助情報です。計算の全電荷・多重度は「2 計算条件」で設定します。"));
    f->addRow(tr("酸化数（補助）"), oxidation);
    auto *info =
        new QLabel(tr("酸化数は構造準備の補助情報です。計算の全電荷・多重度は「2 計算条件」で設定します。"));
    info->setWordWrap(true);
    info->setProperty("caption", true);
    f->addRow(info);
    button(f, tr("配位形状・距離を適用"), [this] {
        const AtomId id = selectedCenter();
        const QString g = value(geometryBox);
        const double dist = distance->value();
        const int ox = oxidation->value();
        editorContext.edit(
            tr("配位形状を変更"), [=](Document &d) { adjustCenter(d, id, g, dist, ox); }, true);
    });
    button(f, tr("酸化数だけを適用"), [this] {
        const AtomId id = selectedCenter();
        const int ox = oxidation->value();
        editorContext.edit(tr("酸化数を変更"), [=](Document &d) { setOxidation(d, id, ox); });
    });

    section(f, QT_TR_NOOP("配位子の配置"));
    siteInput = new QLineEdit("1");
    siteInput->setObjectName("ligandSites");
    siteInput->setPlaceholderText(tr("例: 1 または 1,2"));
    siteInput->setToolTip(tr("3D画面の紫の番号です。サイトをクリックしても入力されます。"
                             "多座配位子は供与原子の数（η配位は1つ）だけサイトをカンマで区切ります。"));
    f->addRow(tr("サイト番号"), siteInput);
    button(f, tr("配位子パレットを開く"), [this] { emit ligandPaletteRequested(); });
    button(f, tr("選択サイトへ配置（候補）"), [this] {
        const AtomId c = selectedCenter();
        const auto idx = sites();
        const auto t = currentTemplate();
        const double angle = twistAngle ? twistAngle() : 0.0;
        emit proposeLigandRequested(c, idx, t, angle);
    })->setProperty("primary", true);
    button(f, tr("配位子を交換"), [this] {
        const PartId p = selectedPart();
        const auto idx = sites();
        const auto t = currentTemplate();
        editorContext.edit(tr("配位子を交換"), [=](Document &d) { moveLigand(d, p, idx, t); }, true);
    })->setToolTip(tr("選択した配位子を、パレットで選んだ配位子に置き換えます。"));
    button(f, tr("配位子を指定サイトへ移動"), [this] {
        const PartId p = selectedPart();
        const auto idx = sites();
        editorContext.edit(tr("配位子を移動"), [=](Document &d) { moveLigand(d, p, idx); }, true);
    });
    button(f, tr("2サイトの配位子を交換"), [this] {
        const AtomId id = selectedCenter();
        const auto indices = sites();
        if (indices.size() != 2)
            fail(tr("2サイトを指定してください。"));
        editorContext.edit(
            tr("配位子のサイトを交換"), [=](Document &d) { swapLigands(d, id, indices[0], indices[1]); },
            true);
    })->setToolTip(tr("「サイト番号」に2つの番号（例: 1,3）を入れて、そのサイトの配位子を入れ替えます。"));

    section(f, QT_TR_NOOP("サイトの方向"), 0);
    auto *dx = number(f, tr("サイト方向 X"));
    auto *dy = number(f, tr("サイト方向 Y"));
    auto *dz = number(f, tr("サイト方向 Z"), 1);
    button(f, tr("個別サイトXYZ方向を適用"), [this, dx, dy, dz] {
        const AtomId id = selectedCenter();
        const auto indices = sites();
        const Vec dir(dx->value(), dy->value(), dz->value());
        const double dist = distance->value();
        editorContext.edit(
            tr("配位サイトの方向を変更"), [=](Document &d) { setSiteDirection(d, id, indices, dir, dist); },
            true);
    });
}

QString CoordinationPage::geometry() const {
    return value(geometryBox);
}

double CoordinationPage::bondDistance() const {
    return distance->value();
}

int CoordinationPage::oxidationState() const {
    return oxidation->value();
}

QList<int> CoordinationPage::sites() const {
    auto indices = integers(siteInput->text());
    for (auto &i : indices)
        --i;
    return indices;
}

void CoordinationPage::setSitesText(const QString &text) {
    siteInput->setText(text);
}

AtomId CoordinationPage::selectedCenter() const {
    const auto &d = editorContext.displayDocument();
    for (AtomId id : editorContext.selection()) {
        if (d.findCenter(id))
            return id;
        if (const PartId pid = d.partOf(id); pid.valid())
            if (const auto placed = d.ligandPlacement(pid))
                return placed->center;
    }
    fail(tr("配位中心または配位子を選択してください。"));
}

PartId CoordinationPage::selectedPart() const {
    const auto &d = editorContext.displayDocument();
    for (AtomId id : editorContext.selection())
        if (const PartId pid = d.partOf(id); pid.valid())
            return pid;
    fail(tr("部品を選択してください。"));
}
} // namespace mf
