// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/queue_dialog.h"
#include "foundation/i18n.h"
#include <QtWidgets>

namespace mf {
CalculationQueueDialog::CalculationQueueDialog(NwchemQueue &q, NwchemRun &r, UiServices &uiServices,
                                               QWidget *parent)
    : QDialog(parent), queue(q), run(r), uiContext(uiServices) {
    setAttribute(Qt::WA_DeleteOnClose);
    setObjectName("calculationQueueDialog");
    setWindowTitle(tr("計算キュー"));
    resize(820, 420);
    auto *layout = new QVBoxLayout(this);
    auto *hint = new QLabel(tr("登録時の分子・条件で1件ずつ実行します。一時停止は次の計算から有効です。"
                               "アプリ終了後は自動再開せず、待機分の入力一式は履歴に残ります。"));
    hint->setWordWrap(true);
    layout->addWidget(hint);
    table = new QTableWidget(0, 5);
    table->setObjectName("calculationQueueTable");
    table->setHorizontalHeaderLabels({tr("計算名"), tr("状態"), tr("構造"), tr("保存先"), tr("詳細")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setStretchLastSection(true);
    layout->addWidget(table, 1);
    auto *controls = new QHBoxLayout;
    layout->addLayout(controls);
    resume = new QPushButton(tr("キューを開始・再開"));
    resume->setObjectName("calculationQueueResume");
    pause = new QPushButton(tr("キューを一時停止"));
    pause->setObjectName("calculationQueuePause");
    auto *up = new QPushButton(tr("上へ"));
    auto *down = new QPushButton(tr("下へ"));
    auto *cancel = new QPushButton(tr("登録を取消"));
    stop = new QPushButton(tr("実行中を停止"));
    auto *chain = new QPushButton(tr("前の計算から続けて登録…"));
    chain->setObjectName("calculationQueueChain");
    chain->setToolTip(tr("キューの計算の最終構造・経路の最高点・IRCの端から、遷移状態探索・IRC・最適化などを"
                         "続けて実行するように登録します。"));
    for (auto *button : {resume, pause, up, down, cancel, stop, chain})
        controls->addWidget(button);
    connect(chain, &QPushButton::clicked, this, &CalculationQueueDialog::chainRequested);
    stopOnFailure = new QCheckBox(tr("失敗・停止・時間切れでキューを一時停止"));
    stopOnFailure->setObjectName("calculationQueueStopOnFailure");
    layout->addWidget(stopOnFailure);

    connect(&queue, &NwchemQueue::changed, this, &CalculationQueueDialog::refresh);
    connect(&run, &NwchemRun::changed, this, [this] { stop->setEnabled(run.active()); });
    connect(resume, &QPushButton::clicked, this, [this] { queue.resume(); });
    connect(pause, &QPushButton::clicked, this, [this] { queue.pause(); });
    connect(stopOnFailure, &QCheckBox::toggled, &queue, &NwchemQueue::setStopOnFailure);
    connect(cancel, &QPushButton::clicked, this,
            [this] { uiContext.safe([this] { queue.cancel(selectedId()); }); });
    connect(up, &QPushButton::clicked, this, [this] { moveSelected(-1); });
    connect(down, &QPushButton::clicked, this, [this] { moveSelected(1); });
    connect(stop, &QPushButton::clicked, this, &CalculationQueueDialog::stopRequested);
    refresh();
}

QString CalculationQueueDialog::selectedId() const {
    auto *item = table->item(table->currentRow(), 0);
    return item ? item->data(Qt::UserRole).toString() : QString();
}

void CalculationQueueDialog::refresh() {
    const auto id = selectedId();
    table->setRowCount(queue.entries().size());
    int row = 0;
    for (const auto &entry : queue.entries()) {
        QString structure = tr("登録時の分子");
        if (entry.chain.active()) {
            QString from = tr("前の計算");
            for (const auto &other : queue.entries())
                if (other.id == entry.chain.from)
                    from = other.name;
            structure = tr("%1の%2").arg(from, queueChainStructureName(entry.chain.structure));
        }
        const QStringList values{
            entry.name, entry.state == RunState::Prepared ? tr("待機中") : runStateName(entry.state),
            structure,
            entry.plan.directory.isEmpty() && entry.chain.active() ? tr("（前の計算の終了後に保存）")
                                                                   : entry.plan.directory,
            entry.error};
        for (int column = 0; column < values.size(); ++column) {
            auto *cell = new QTableWidgetItem(values[column]);
            cell->setToolTip(values[column]);
            table->setItem(row, column, cell);
        }
        table->item(row, 0)->setData(Qt::UserRole, entry.id);
        if (entry.id == id)
            table->selectRow(row);
        ++row;
    }
    resume->setEnabled(queue.paused() && queue.pending());
    pause->setEnabled(!queue.paused());
    stop->setEnabled(run.active());
    const QSignalBlocker blocker(stopOnFailure);
    stopOnFailure->setChecked(queue.stopOnFailure());
}

void CalculationQueueDialog::moveSelected(int direction) {
    uiContext.safe([this, direction] {
        for (int row = table->currentRow() + direction; row >= 0 && row < queue.entries().size();
             row += direction)
            if (queue.entries()[row].state == RunState::Prepared) {
                queue.move(selectedId(), row);
                break;
            }
    });
}
} // namespace mf
