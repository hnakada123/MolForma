// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/calculation_neb_controller.h"
#include "foundation/error.h"
#include "foundation/i18n.h"
#include "io/structure_io.h"
#include "model/document.h"
#include "nwchem/nwchem.h"
#include "nwchem/nwchem_paths.h"
#include "results/results.h"
#include "ui/editor_context.h"
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace mf {
CalculationNebController::CalculationNebController(EditorContext &editorServices, UiServices &uiServices,
                                                   const bool &busyFlag, QWidget *parent)
    : QWidget(parent), editorContext(editorServices), uiContext(uiServices), busy(busyFlag) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    endLabel = new QLabel;
    endLabel->setObjectName("calculationNebEnd");
    endLabel->setWordWrap(true);
    layout->addWidget(endLabel);
    auto *loadingRow = new QHBoxLayout;
    loadStatus = new QLabel;
    loadStatus->setObjectName("calculationNebLoadStatus");
    loadStatus->setTextFormat(Qt::PlainText);
    loadStatus->setWordWrap(true);
    cancelButton = new QPushButton(tr("読込を中止"));
    cancelButton->setObjectName("calculationNebCancel");
    cancelButton->hide();
    loadingRow->addWidget(loadStatus, 1);
    loadingRow->addWidget(cancelButton);
    layout->addLayout(loadingRow);
    connect(cancelButton, &QPushButton::clicked, this, &CalculationNebController::cancelLoad);
    connect(&loader, &ResultLoader::failed, this, &CalculationNebController::handleLoadFailed);
    connect(&loader, &ResultLoader::loaded, this, [this](const ResultData &result) {
        cancelButton->hide();
        try {
            if (editorContext.revision() != loadRevision)
                fail(tr("読込中に分子・計算条件が変更されたため、NEBの終点を適用しませんでした。"));
            applyEnd(nebEndFromLog(result), true, tr("NEBの終点をファイルから設定"));
            emit loaded();
        } catch (const std::exception &e) {
            handleLoadFailed(QString::fromUtf8(e.what()));
        }
    });
    auto *buttons = new QHBoxLayout;
    buttons->setContentsMargins(0, 0, 0, 0);
    auto *fromFile = new QPushButton(tr("ファイルから…"));
    fromFile->setObjectName("calculationNebEndFile");
    fromFile->setToolTip(tr("構造ファイル（XYZ・MOL・SDF・PDB・MolFormaプロジェクトなど）またはNWChemの出力の"
                            "最後の構造を終点にします。原子の数と順番が同じ構造に使えます。"));
    buttons->addWidget(fromFile);
    connect(fromFile, &QPushButton::clicked, this, [this] {
        uiContext.safe([this] {
            const auto file =
                QFileDialog::getOpenFileName(this, tr("NEBの終点の構造"), {},
                                             tr("構造・NWChem出力 (*.xyz *.mol *.sdf *.mol2 *.cml *.pdb "
                                                "*.cif *.molforma.json *.out *.log);;"
                                                "すべてのファイル (*)"));
            if (!file.isEmpty())
                setFromFile(file);
        });
    });
    const auto addButton = [&](const QString &text, const char *name, const QString &tip, auto slot) {
        auto *b = new QPushButton(text);
        b->setObjectName(name);
        b->setToolTip(tip);
        buttons->addWidget(b);
        connect(b, &QPushButton::clicked, this, [this, slot] { uiContext.safe([&] { (this->*slot)(); }); });
        return b;
    };
    addButton(tr("結果ビューアの構造"), "calculationNebEndResult",
              tr("「結果ビューア」で表示中の構造（最適化した生成物など）を終点にします。"),
              &CalculationNebController::setFromResult);
    addButton(tr("今の構造を終点に"), "calculationNebEndCurrent",
              tr("「1 分子」の今の構造を終点として記録します。そのあと始点の構造へ編集し直します。"),
              &CalculationNebController::setFromCurrent);
    addButton(
        tr("始点と終点を入れ替え"), "calculationNebSwap",
        tr("「1 分子」の構造と終点を入れ替えます。終点を「1 分子」で確認・編集し、もう一度押すと戻ります。"),
        &CalculationNebController::swapEnds);
    buttons->addStretch();
    layout->addLayout(buttons);
}

void CalculationNebController::refresh(const Document &d, const QJsonObject &settings) {
    if (const auto end = nwchemNebEnd(d); end.document) {
        double squares = 0, largest = 0;
        for (int i = 0; i < d.atomCount(); ++i) {
            const double moved = (end.document->atomAt(i).position - d.atomAt(i).position).norm();
            squares += moved * moved;
            largest = std::max(largest, moved);
        }
        endLabel->setText(tr("設定済み: 始点とのRMSD %1 Å、最大の移動 %2 Å")
                              .arg(std::sqrt(squares / std::max<qsizetype>(1, d.atomCount())), 0, 'f', 3)
                              .arg(largest, 0, 'f', 3));
    } else
        endLabel->setText(settings["neb_end"].toObject().isEmpty() ? tr("未設定") : end.problem);
}

void CalculationNebController::applyEnd(const Document &end, bool fit, const QString &name) {
    cancelLoad();
    if (busy || !editorContext.editable())
        fail(tr("候補を確定・取消し、整形の終了後に設定してください。"));
    const auto setting = nwchemNebEndSetting(editorContext.document(), end, fit);
    editorContext.edit(name, [&](Document &d) {
        setNwchemSetting(d, "neb_end", setting);
        setNwchemSetting(d, "task", "neb");
    });
}

void CalculationNebController::setFromFile(const QString &path) {
    cancelLoad();
    if (busy || !editorContext.editable())
        fail(tr("候補を確定・取消し、整形の終了後に設定してください。"));
    uiContext.checkMcpPath(path);
    // A log is read by a worker that can be cancelled; a structure file at once.
    if (nebEndFileIsLog(path)) {
        loadRevision = editorContext.revision();
        loadStatus->setText(tr("NEBの終点を読み込んでいます…"));
        cancelButton->show();
        try {
            loader.start({path});
        } catch (...) {
            cancelLoad();
            throw;
        }
        return;
    }
    applyEnd(nebEndFromFile(path), true, tr("NEBの終点をファイルから設定"));
}

void CalculationNebController::cancelLoad() {
    loader.cancel();
    cancelButton->hide();
    loadStatus->clear();
}

void CalculationNebController::handleLoadFailed(const QString &message) {
    cancelButton->hide();
    loadStatus->setText(message);
    emit loadFailed(message);
}

void CalculationNebController::setFromResult() {
    emit resultStructureRequested();
}

void CalculationNebController::setFromResultStructure(const Document &structure) {
    applyEnd(structure, true, tr("NEBの終点を結果の構造から設定"));
}

void CalculationNebController::setFromCurrent() {
    applyEnd(editorContext.document(), false, tr("今の構造をNEBの終点に設定"));
}

void CalculationNebController::swapEnds() {
    cancelLoad();
    if (busy || !editorContext.editable())
        fail(tr("候補を確定・取消し、整形の終了後に設定してください。"));
    const auto end = nwchemNebEnd(editorContext.document());
    if (!end.document)
        fail(end.problem);
    for (const auto &a : editorContext.document().atoms())
        if (a.fixed)
            fail(tr("固定原子を含む構造では始点と終点を入れ替えられません。"));
    editorContext.edit(tr("NEBの始点と終点を入れ替え"), [&](Document &d) {
        const auto start = nwchemNebEndSetting(d, d, false); // The molecule's positions, by atom ID.
        for (int i = 0; i < d.atomCount(); ++i)
            d.setAtomPositionAt(i, end.document->atomAt(i).position);
        setNwchemSetting(d, "neb_end", start);
    });
}
} // namespace mf
