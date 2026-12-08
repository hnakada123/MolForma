// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/calculation_basis_dialog.h"
#include "foundation/i18n.h"
#include "nwchem/nwchem_catalog.h"
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace mf {
std::optional<std::pair<QString, QString>> askPastedBasis(QWidget *parent, const QString &currentBasis,
                                                          const QString &currentEcp) {
    QDialog dialog(parent);
    dialog.setObjectName("pasteBasisDialog");
    dialog.setWindowTitle(tr("基底・ECPを貼り付け"));
    dialog.resize(640, 560);
    auto *layout = new QVBoxLayout(&dialog);
    auto *intro = new QLabel(
        tr("ライブラリにない基底関数・ECPを、NWChemの形式で貼り付けます（Basis Set Exchange"
           "（basissetexchange.org）で形式「NWChem」を選んだもの）。貼り付けた元素は、共通・元素別の基底の"
           "代わりにこの基底を使います。基底を貼り付けた元素には、ECPを貼り付けない限りECPを使いません。"
           "空にすると解除します。"));
    intro->setWordWrap(true);
    layout->addWidget(intro);
    QPlainTextEdit *edits[2];
    const QString initial[2]{currentBasis, currentEcp};
    for (int i = 0; i < 2; ++i) {
        layout->addWidget(new QLabel(i ? tr("ECP（例: Pt nelec 60 / Pt ul …）") : tr("基底（例: Pt S …）")));
        auto *edit = edits[i] = new QPlainTextEdit;
        edit->setObjectName(i ? "pasteEcpText" : "pasteBasisText");
        edit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        edit->setLineWrapMode(QPlainTextEdit::NoWrap);
        edit->setPlainText(initial[i]);
        layout->addWidget(edit, 1);
    }
    auto *state = new QLabel;
    state->setObjectName("pasteBasisState");
    state->setWordWrap(true);
    state->setTextFormat(Qt::PlainText);
    layout->addWidget(state);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    const auto check = [&] {
        const auto basis = nwchemPastedBasis(edits[0]->toPlainText(), false),
                   ecp = nwchemPastedBasis(edits[1]->toPlainText(), true);
        QStringList lines;
        for (const auto &read : {basis, ecp})
            if (!read.error.isEmpty())
                lines << read.error;
        if (lines.isEmpty()) {
            if (!basis.elements.isEmpty())
                lines << tr("基底: %1").arg(basis.elements.join(", "));
            if (!ecp.elements.isEmpty()) {
                QStringList cores;
                for (const auto &symbol : ecp.elements)
                    cores << tr("%1（内殻電子 %2）").arg(symbol).arg(ecp.cores[symbol]);
                lines << tr("ECP: %1").arg(cores.join(", "));
            }
        }
        state->setText(lines.join('\n'));
        buttons->button(QDialogButtonBox::Ok)->setEnabled(basis.error.isEmpty() && ecp.error.isEmpty());
    };
    for (auto *edit : edits)
        QObject::connect(edit, &QPlainTextEdit::textChanged, &dialog, check);
    check();
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return std::nullopt;
    const auto basis = edits[0]->toPlainText().trimmed().isEmpty() ? QString() : edits[0]->toPlainText(),
               ecp = edits[1]->toPlainText().trimmed().isEmpty() ? QString() : edits[1]->toPlainText();
    return std::pair{basis, ecp};
}
} // namespace mf
