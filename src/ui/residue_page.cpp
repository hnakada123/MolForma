// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/residue_page.h"
#include "editing/peptide.h"
#include "editing/site.h"
#include "editing/stereochemistry.h"
#include "foundation/files.h"
#include "foundation/i18n.h"
#include "nwchem/nwchem.h"
#include "ui/molecule_dialogs.h"
#include <QtWidgets>
#include <algorithm>

namespace mf {
namespace {
QString value(QComboBox *b) {
    return b->currentData().toString();
}
} // namespace

ResiduePage::ResiduePage(EditorContext &editorServices, UiServices &uiServices,
                         std::function<Template()> templateProvider, QWidget *parent)
    : PropertyPage(editorServices, uiServices, parent), currentTemplate(std::move(templateProvider)) {
    auto *f = form();
    section(f, QT_TR_NOOP("PDB・残基の認識"));
    button(f, tr("PDBを読み込む…"), [this] { emit openRequested(); });
    button(f, tr("PDBからダウンロード…"), [this] { emit downloadRequested(); }, "downloadPdb");
    button(f, tr("PDBの診断・修復…"), [this] { preparePdb(this, editorContext, uiContext); }, "preparePdb");
    button(f, tr("構造を検査…"), [this] { emit reportRequested(); });
    button(f, tr("結合グラフから残基を認識"), [this] {
        editorContext.edit(tr("残基を認識"), [](Document &d) { recognizeResidues(d); }, true);
    })->setEnabled(hasStereochemistryBackend());
    button(f, tr("選択残基の欠損原子を補完"), [this] {
        const auto rid = selectedResidue();
        editorContext.edit(tr("欠損側鎖・水素を補完"), [=](Document &d) { repairResidue(d, rid); }, true);
    });

    // A cluster model for quantum chemistry: the atoms around a ligand or residues, selected, then cut out.
    section(f, QT_TR_NOOP("活性部位の切り出し"));
    auto *radius = number(f, tr("半径 / Å"), 5, 1, 30);
    radius->setObjectName("siteRadius");
    radius->setDecimals(1);
    radius->setSingleStep(0.5);
    radius->setToolTip(tr("選択した原子からこの距離以内にある原子を選びます。"));
    auto *wholeResidues = new QCheckBox(tr("残基ごとに含める"));
    wholeResidues->setObjectName("siteWholeResidues");
    wholeResidues->setChecked(true);
    wholeResidues->setToolTip(
        tr("半径内に原子がある残基を丸ごと含めます。残基に登録されていない原子は、その分子ごと含めます。"));
    f->addRow(wholeResidues);
    auto *waters = new QCheckBox(tr("水分子を含める"));
    waters->setObjectName("siteWaters");
    waters->setChecked(true);
    f->addRow(waters);
    button(
        f, tr("周囲を選択"),
        [this, radius, wholeResidues, waters] {
            const SiteOptions options{radius->value(), wholeResidues->isChecked(), waters->isChecked()};
            const auto ids = siteAtoms(editorContext.displayDocument(), requireSelection(), options);
            editorContext.setSelection(ids);
            uiContext.showMessage(
                tr("周囲の%n原子を選択しました（半径 %1 Å）。", nullptr, ids.size()).arg(options.radius),
                5000);
        },
        "selectSite")
        ->setToolTip(tr("選択した配位子や残基を中心に、その周りの原子を選択します。"));
    auto *fixCuts = new QCheckBox(tr("切断した原子を固定"));
    fixCuts->setObjectName("siteFixCuts");
    fixCuts->setChecked(true);
    fixCuts->setToolTip(tr("水素で終端した原子を固定し、構造最適化でも全体の中での位置を保ちます。"));
    f->addRow(fixCuts);
    auto *hydrogens = new QCheckBox(tr("水素を付ける（pH 7）"));
    hydrogens->setObjectName("siteHydrogens");
    hydrogens->setChecked(true);
    hydrogens->setToolTip(tr(
        "PDBの構造にない水素を、pH 7の状態で付けます。Asp・Glu −1、Lys・Arg +1、鎖の末端は荷電、Hisは金属に"
        "配位していない窒素に水素（どちらも配位していなければHIE）、金属に配位したCys −1、イオンと硫酸は"
        "その電荷にし、金属との結合は配位結合にします。そのほかの配位子は原子価に合わせて水素を付けます。"));
    f->addRow(hydrogens);
    auto *charges = new QCheckBox(tr("周りの電荷を点電荷として残す"));
    charges->setObjectName("siteCharges");
    charges->setToolTip(
        tr("削除する原子のうち、電荷を持つ基（Asp・Glu・Lys・Arg、鎖の末端、イオン、硫酸など）を点電荷として"
           "残し、計算条件で外部点電荷を含めます。水と中性の基は残しません。"));
    f->addRow(charges);
    auto *chargeRadius = number(f, tr("点電荷の範囲 / Å"), 15, 1, 100);
    chargeRadius->setObjectName("siteChargeRadius");
    chargeRadius->setDecimals(1);
    chargeRadius->setToolTip(tr("切り出す原子からこの距離以内の電荷を点電荷として残します。"));
    chargeRadius->setEnabled(false);
    connect(charges, &QCheckBox::toggled, chargeRadius, &QWidget::setEnabled);
    auto *cut = button(
        f, tr("選択範囲を切り出す"),
        [this, fixCuts, hydrogens, charges, chargeRadius] {
            const auto ids = requireSelection();
            const SiteCutOptions options{fixCuts->isChecked(), hydrogens->isChecked(), charges->isChecked(),
                                         chargeRadius->value()};
            editorContext.edit(
                tr("活性部位を切り出す"), [=](Document &d) { cutOutNwchemSite(d, ids, options); }, true);
            emit fitRequested();
        },
        "cutOutSite");
    cut->setProperty("primary", true);
    cut->setToolTip(tr("選択していない原子を削除し、切った結合を水素で終端します（候補として表示）。"));

    section(f, QT_TR_NOOP("配列から構築"));
    sequenceInput = new QLineEdit;
    sequenceInput->setObjectName("sequenceInput");
    sequenceInput->setPlaceholderText("AGS / ALA-GLY-SER");
    f->addRow(tr("N → C 配列"), sequenceInput);
    chiralityBox = choices(f, tr("立体"), {"L", "D"});
    chiralityBox->setObjectName("peptideChirality");
    // The states of the charged side chains; the others have only their default.
    aminoState =
        choices(f, tr("側鎖状態"), {tr("既定（中性pH）"), tr("中性"), tr("陰イオン"), "HID", "HIE", "HIP"},
                {"default", "neutral", "anion", "HID", "HIE", "HIP"});
    aminoState->setObjectName("peptideSideChain");
    aminoState->setToolTip(
        tr("既定: Asp・Glu −1、Lys・Arg +1、His は HIE。中性: Asp・Glu・Lys・Arg の電荷を外します。"
           "陰イオン: Cys・Tyr を −1 にします。HID・HIE・HIP（+1）は His のプロトン化状態です。"));
    nTerm = choices(f, tr("N末端"), {tr("プロトン化"), tr("非荷電"), "ACE"}, {"charged", "neutral", "ACE"});
    nTerm->setObjectName("peptideNTerminus");
    cTerm = choices(f, tr("C末端"), {"COO−", "COOH", "NME"}, {"charged", "neutral", "NME"});
    cTerm->setObjectName("peptideCTerminus");
    auto *replace = new QCheckBox(tr("既存の分子を置き換える"));
    f->addRow(replace);
    button(
        f, tr("配列から構築"),
        [this, replace] {
            const auto codes = parseSequence(sequenceInput->text());
            const auto n = value(nTerm), c = value(cTerm), ch = value(chiralityBox),
                       state = value(aminoState);
            const bool clear = replace->isChecked();
            editorContext.edit(
                tr("配列から構築"), [=](Document &d) { buildSequence(d, codes, n, c, ch, state, clear); },
                true);
            emit moved();
        },
        "buildSequence")
        ->setProperty("primary", true);

    section(f, QT_TR_NOOP("残基の編集（パレットのアミノ酸を使用）"));
    button(f, tr("選択C末端へ残基を追加"), [this] { emit addTerminalRequested(selectedResidue(), false); });
    button(f, tr("選択N末端へ残基を追加"), [this] { emit addTerminalRequested(selectedResidue(), true); });
    button(f, tr("選択残基を置換"), [this] {
        const auto rid = selectedResidue();
        const auto t = currentTemplate();
        if (t.category != TemplateCategory::Amino)
            fail(tr("アミノ酸を選択してください。"));
        // The state of the amino acid chosen in the palette (HIP, neutral Glu, ...), as when adding it at an
        // end; the total charge follows as there.
        const QString code = t.code, state = t.state.isEmpty() ? QStringLiteral("default") : t.state,
                      ch = value(chiralityBox);
        editorContext.edit(
            tr("残基を置換"), [=](Document &d) { mutateResidue(d, rid, code, state, ch); }, true);
    });
    button(f, tr("選択した鎖の両末端へ適用"), [this] {
        const auto rid = selectedResidue();
        const QString n = value(nTerm), c = value(cTerm);
        editorContext.edit(tr("末端状態を変更"), [=](Document &d) { setChainTerminals(d, rid, n, c); }, true);
    });
    button(f, tr("残基を削除（鎖を分割）"), [this] {
        const auto rid = selectedResidue();
        editorContext.edit(tr("残基を削除"), [=](Document &d) { deleteResidue(d, rid); }, true);
    });
    button(f, tr("選択した2末端を再連結"), [this] {
        ResidueIds residues;
        for (AtomId id : requireSelection()) {
            const ResidueId rid = residueForAtom(editorContext.displayDocument(), id);
            if (rid.valid() && !residues.contains(rid))
                residues << rid;
        }
        if (residues.size() != 2)
            fail(tr("C末端側、N末端側の順に2残基を選択してください。"));
        editorContext.edit(
            tr("鎖を再連結"), [=](Document &d) { reconnectResidues(d, residues[0], residues[1]); }, true);
    });

    section(f, QT_TR_NOOP("主鎖・側鎖の二面角"));
    auto *torsion = choices(f, tr("二面角"), {"phi", "psi", "omega", "chi1", "chi2", "chi3", "chi4", "chi5"});
    torsion->setObjectName("residueTorsion");
    auto *angle = number(f, tr("角度 / °"), 180, -360, 360);
    angle->setObjectName("residueTorsionAngle");
    button(
        f, tr("二面角を適用"),
        [this, torsion, angle] {
            const ResidueId rid = selectedResidue();
            const QString kind = value(torsion);
            const double a = angle->value();
            editorContext.edit(tr("残基二面角を変更"),
                               [=](Document &d) { setResidueTorsion(d, rid, kind, a); });
        },
        "applyResidueTorsion");

    section(f, QT_TR_NOOP("残基の一覧"));
    residueList = new QListWidget;
    residueList->setMaximumHeight(200);
    residueList->setObjectName("residueList");
    f->addRow(residueList);
    connect(residueList, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        uiContext.safe([this, item] {
            editorContext.setSelection(
                residue(editorContext.displayDocument(), item->data(Qt::UserRole + 1).value<ResidueId>())
                    .atoms.values());
        });
    });
    button(f, tr("未登録の原子を選択"), [this] {
        AtomIds ids;
        const auto &shown = editorContext.displayDocument();
        for (const auto &a : shown.atoms())
            if (!shown.residueOf(a.id).valid())
                ids << a.id;
        editorContext.setSelection(ids);
    });
    button(f, tr("選択原子を残基に登録…"), [this] {
        const auto ids = requireSelection();
        bool ok;
        const QString code =
            QInputDialog::getText(this, tr("残基を登録"), tr("3文字コード"), QLineEdit::Normal, "UNK", &ok);
        if (ok)
            editorContext.edit(tr("残基を登録"),
                               [=](Document &d) { registerResidue(d, ids, code.toUpper()); });
    });
    button(f, tr("原子対応表をCSVで書き出す…"), [this] {
        if (!editorContext.resolveCandidate())
            return;
        QString p = QFileDialog::getSaveFileName(this, tr("対応表を保存"), "atoms.csv", "CSV (*.csv)");
        if (p.isEmpty())
            return;
        if (!p.endsWith(".csv", Qt::CaseInsensitive))
            p += ".csv";
        uiContext.checkMcpPath(p);
        QString csv = "index,element,atom_name,residue\n";
        const auto quote = [](QString s) {
            s.replace('"', "\"\"");
            return '"' + s + '"';
        };
        const auto &d = editorContext.document();
        for (int i = 0; i < d.atomCount(); ++i) {
            const auto &a = d.atomAt(i);
            const auto *r = d.findResidue(d.residueOf(a.id));
            const QString name = r ? r->code : QString();
            csv += QString("%1,%2,%3,%4\n").arg(i + 1).arg(quote(a.element), quote(a.name), quote(name));
        }
        writeFile(p, csv.toUtf8());
    });
}

void ResiduePage::refresh() {
    const auto &d = editorContext.displayDocument();
    residueList->clear();
    // N → C by chain and number: caps added after the chain was built (ACE 0, NME n+1) take their place.
    auto residues = d.residues();
    QHash<ChainId, int> chainRank;
    for (const auto &r : std::as_const(residues))
        if (!chainRank.contains(r.chain))
            chainRank.insert(r.chain, int(chainRank.size()));
    std::stable_sort(residues.begin(), residues.end(), [&](const Residue &a, const Residue &b) {
        const int ca = chainRank.value(a.chain), cb = chainRank.value(b.chain);
        return ca != cb ? ca < cb : a.number < b.number;
    });
    for (const auto &r : std::as_const(residues)) {
        const QString label = r.code + " " + QString::number(r.number);
        // The free ends of the chain, in the words of the "N末端" and "C末端" choices of this page.
        QStringList ends;
        const auto n = r.nTerminal, c = r.cTerminal;
        if (n == TerminalState::Charged || n == TerminalState::Neutral || n == TerminalState::Ace)
            ends << tr("N末端 %1")
                        .arg(n == TerminalState::Charged   ? tr("プロトン化")
                             : n == TerminalState::Neutral ? tr("非荷電")
                                                           : terminalStateName(n));
        if (c == TerminalState::Charged || c == TerminalState::Neutral || c == TerminalState::Nme)
            ends << tr("C末端 %1")
                        .arg(c == TerminalState::Charged   ? QString("COO−")
                             : c == TerminalState::Neutral ? QString("COOH")
                                                           : terminalStateName(c));
        auto *item =
            new QListWidgetItem(ends.isEmpty() ? label : label + " · " + ends.join(" · "), residueList);
        item->setData(Qt::UserRole, d.externalId(r.id));
        item->setData(Qt::UserRole + 1, QVariant::fromValue(r.id));
    }
}

QString ResiduePage::chirality() const {
    return value(chiralityBox);
}

QString ResiduePage::nTerminus() const {
    return value(nTerm);
}

QString ResiduePage::cTerminus() const {
    return value(cTerm);
}

ResidueId ResiduePage::selectedResidue() const {
    for (AtomId id : editorContext.selection()) {
        const ResidueId rid = residueForAtom(editorContext.displayDocument(), id);
        if (rid.valid())
            return rid;
    }
    if (residueList->currentItem())
        return residueList->currentItem()->data(Qt::UserRole + 1).value<ResidueId>();
    fail(tr("対象の残基を選択してください。"));
}
} // namespace mf
