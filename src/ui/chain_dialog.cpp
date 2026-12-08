// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/chain_dialog.h"
#include "foundation/i18n.h"
#include "nwchem/nwchem.h"
#include "nwchem/nwchem_config.h"
#include <QtWidgets>

namespace mf {
CalculationChainDialog::CalculationChainDialog(EditorContext &editorContext, UiServices &uiContext,
                                               NwchemQueue &q, EnqueueCallback enqueueChain, QWidget *parent)
    : QDialog(parent), queue(q) {
    setAttribute(Qt::WA_DeleteOnClose);
    setObjectName("calculationChainDialog");
    setWindowTitle(tr("前の計算から続けて登録"));
    auto *layout = new QVBoxLayout(this);
    auto *hint = new QLabel(
        tr("キューの計算が正常に終わったら、その構造から次の計算を始めます。次の計算は「2 計算条件」"
           "の今の条件（手法・基底など）を使い、連鎖では計算目的と計算名だけを変えます。"
           "入力一式は前の計算が終わった時点で保存します。"));
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto *form = new QFormLayout;
    layout->addLayout(form);
    source = new QComboBox;
    source->setObjectName("calculationChainSource");
    form->addRow(tr("引継ぎ元"), source);
    structure = new QComboBox;
    structure->setObjectName("calculationChainStructure");
    for (const auto &key : queueChainStructures())
        structure->addItem(queueChainStructureName(key), key);
    form->addRow(tr("引き継ぐ構造"), structure);

    connect(source, &QComboBox::currentIndexChanged, this, &CalculationChainDialog::suggestStructure);
    connect(&queue, &NwchemQueue::changed, this, &CalculationChainDialog::refreshSources);
    refreshSources();

    auto *single = new QRadioButton;
    single->setObjectName("calculationChainCurrent");
    QString task;
    const QString currentTask = nwchemTaskKey(nwchemConfig(editorContext.document()).task);
    for (const auto &c : nwchemChoices("task"))
        if (c.value == currentTask)
            task = c.label;
    single->setText(tr("「2 計算条件」の今の条件で1件（%1）").arg(task));
    auto *recipe = new QRadioButton(tr("反応経路の連鎖"));
    recipe->setObjectName("calculationChainRecipe");
    recipe->setChecked(true);
    layout->addWidget(single);
    layout->addWidget(recipe);
    auto *steps = new QWidget;
    auto *stepLayout = new QVBoxLayout(steps);
    stepLayout->setContentsMargins(24, 0, 0, 0);
    auto *saddle = new QCheckBox(tr("遷移状態探索 → 振動数"));
    saddle->setObjectName("calculationChainSaddle");
    auto *irc = new QCheckBox(tr("IRC（両方向）"));
    irc->setObjectName("calculationChainIrc");
    auto *ends = new QCheckBox(tr("IRCの両端の構造最適化"));
    ends->setObjectName("calculationChainEnds");
    auto *endFrequencies = new QCheckBox(tr("両端の振動数も計算（熱補正・反応エネルギー図用）"));
    endFrequencies->setObjectName("calculationChainEndFrequencies");
    for (auto *box : {saddle, irc, ends, endFrequencies}) {
        box->setChecked(true);
        stepLayout->addWidget(box);
    }
    layout->addWidget(steps);
    connect(recipe, &QRadioButton::toggled, steps, &QWidget::setEnabled);
    connect(ends, &QCheckBox::toggled, endFrequencies, &QWidget::setEnabled);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    auto *add = buttons->addButton(tr("キューに登録"), QDialogButtonBox::AcceptRole);
    add->setObjectName("calculationChainAdd");
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);
    connect(
        add, &QPushButton::clicked, this,
        [this, &uiContext, enqueueChain = std::move(enqueueChain), single, saddle, irc, ends,
         endFrequencies] {
            uiContext.safe([&] {
                if (source->currentIndex() < 0)
                    fail(tr("キューに引継ぎ元の計算を登録してください。"));
                QStringList chosen;
                if (single->isChecked())
                    chosen << "current";
                else
                    for (const auto &[box, key] : {std::pair{saddle, "saddle"}, {irc, "irc"}, {ends, "ends"}})
                        if (box->isChecked())
                            chosen << key;
                const auto ids =
                    enqueueChain(source->currentData().toString(), structure->currentData().toString(),
                                 chosen, endFrequencies->isChecked());
                if (!ids.isEmpty()) {
                    close();
                    uiContext.showMessage(tr("%n件の計算をキューに登録しました。", nullptr, int(ids.size())),
                                          8000);
                    emit queueRequested();
                }
            });
        });
}

void CalculationChainDialog::refreshSources() {
    const QString previous = source->currentData().toString();
    const QSignalBlocker blocker(source);
    source->clear();
    for (const auto &entry : queue.entries())
        if (entry.state == RunState::Prepared || runStateActive(entry.state) ||
            entry.state == RunState::Finished) {
            QString task;
            const QString entryTask = nwchemTaskKey(nwchemConfig(entry.document).task);
            for (const auto &c : nwchemChoices("task"))
                if (c.value == entryTask)
                    task = c.label;
            source->addItem(
                tr("%1（%2・%3）")
                    .arg(entry.name, task,
                         entry.state == RunState::Prepared ? tr("待機中") : runStateName(entry.state)),
                entry.id);
        }
    const int restored = previous.isEmpty() ? -1 : source->findData(previous);
    source->setCurrentIndex(restored >= 0 ? restored : source->count() - 1);
    suggestStructure();
}

void CalculationChainDialog::suggestStructure() {
    // The highest point for paths, the final structure otherwise.
    for (const auto &entry : queue.entries())
        if (entry.id == source->currentData().toString()) {
            const NwchemCalculation calc(nwchemSettings(entry.document));
            structure->setCurrentIndex(structure->findData(calc.path() ? "highest" : "final"));
            break;
        }
}
} // namespace mf
