// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/calculation_presets.h"
#include "foundation/i18n.h"
#include "model/settings.h"
#include "nwchem/nwchem.h"
#include "ui/editor_context.h"
#include "ui/line_icons.h"
#include <QInputDialog>
#include <QJsonDocument>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>

namespace mf {
CalculationPresetMenu::CalculationPresetMenu(QPushButton *presetBtn, QPushButton *storeBtn,
                                             EditorContext &editorServices, UiServices &uiServices,
                                             QWidget *parentWidget, const QStringList &order,
                                             const QMap<QString, QString> &labelMap, FormatValue format,
                                             const bool &busyFlag)
    : QObject(parentWidget), presetButton(presetBtn), storeButton(storeBtn), editorContext(editorServices),
      uiContext(uiServices), dialogParent(parentWidget), fieldOrder(order), labels(labelMap),
      formatValue(std::move(format)), busy(busyFlag) {
    menu = new QMenu(presetButton);
    menu->setObjectName("calculationPresetMenu");
    menu->setToolTipsVisible(true);
    presetButton->setMenu(menu);
    userPresets =
        QJsonDocument::fromJson(uiContext.preference(Preference::nwchemPresets).toByteArray()).array();
    reload();
    connect(storeButton, &QPushButton::clicked, this, &CalculationPresetMenu::store);
    connect(menu, &QMenu::aboutToShow, this, [this] {
        // What each preset would change, against the current settings.
        for (auto *action : menu->actions())
            if (action->data().isValid())
                action->setToolTip(describe(action->data().toJsonObject()));
    });
}

void CalculationPresetMenu::setEnabled(bool enabled) {
    presetButton->setEnabled(enabled);
    storeButton->setEnabled(enabled);
}

void CalculationPresetMenu::reload() {
    menu->clear();
    const auto presets = nwchemPresets();
    for (int i = 0; i < presets.size(); ++i) {
        auto *action = menu->addAction(presets[i].name);
        action->setObjectName(QString("calculationPreset%1").arg(i));
        action->setData(presets[i].settings);
        connect(action, &QAction::triggered, this,
                [this, name = presets[i].name, settings = presets[i].settings] { apply(name, settings); });
    }
    if (!userPresets.isEmpty())
        menu->addSection(tr("登録したプリセット"));
    for (int i = 0; i < userPresets.size(); ++i) {
        const auto object = userPresets[i].toObject();
        auto *action = menu->addAction(object["name"].toString());
        action->setObjectName(QString("calculationUserPreset%1").arg(i));
        action->setData(object["settings"].toObject());
        connect(action, &QAction::triggered, this,
                [this, name = object["name"].toString(), settings = object["settings"].toObject()] {
                    apply(name, settings);
                });
    }
    menu->addSeparator();
    auto *remove = menu->addMenu(lineIcon("delete"), tr("登録を解除"));
    remove->setObjectName("calculationRemovePresets");
    remove->setEnabled(!userPresets.isEmpty());
    for (int i = 0; i < userPresets.size(); ++i) {
        auto *action =
            remove->addAction(tr("「%1」を削除").arg(userPresets[i].toObject()["name"].toString()));
        action->setObjectName(QString("calculationRemovePreset%1").arg(i));
        connect(action, &QAction::triggered, this, [this, i] {
            if (i >= userPresets.size())
                return;
            userPresets.removeAt(i);
            uiContext.setPreference(Preference::nwchemPresets,
                                    QJsonDocument(userPresets).toJson(QJsonDocument::Compact));
            QTimer::singleShot(0, this, &CalculationPresetMenu::reload); // Not inside its own menu.
        });
    }
}

QString CalculationPresetMenu::describe(const QJsonObject &selected) const {
    const auto current = nwchemPresetSettings(nwchemSettings(editorContext.displayDocument()));
    QStringList changes;
    auto keys = fieldOrder; // In the order of the form.
    for (const auto &key : selected.keys())
        if (!keys.contains(key))
            keys << key;
    for (const auto &key : keys) {
        if (!selected.contains(key) || selected[key] == current[key])
            continue;
        if (key == "advanced") {
            changes << tr("詳細設定: %n項目", nullptr, selected[key].toObject().size());
            continue;
        }
        changes << labels.value(key, key) + ": " + formatValue(key, current[key]) + " → " +
                       formatValue(key, selected[key]);
    }
    if (changes.isEmpty())
        return tr("現在の条件と同じです。");
    auto shown = changes.mid(0, 12);
    if (changes.size() > 12)
        shown << "…";
    return tr("適用すると %n 項目が変わります（分子・電荷・多重度・計算名・メモリ・単位は保持）:\n・%1",
              nullptr, changes.size())
        .arg(shown.join(tr("\n・")));
}

void CalculationPresetMenu::apply(const QString &name, const QJsonObject &preset) {
    if (busy || !editorContext.editable())
        return;
    const auto before = nwchemSettings(editorContext.document());
    uiContext.safe([&] {
        editorContext.edit(tr("NWChemプリセットを適用"), [&](Document &d) { applyNwchemPreset(d, preset); });
    });
    if (nwchemSettings(editorContext.document()) != before)
        uiContext.showMessage(tr("プリセット「%1」を適用しました。「元に戻す」で戻せます。").arg(name), 8000);
}

void CalculationPresetMenu::store() {
    if (!editorContext.editable())
        return;
    const auto settings = nwchemPresetSettings(nwchemSettings(editorContext.document()));
    bool ok;
    auto name = QInputDialog::getText(dialogParent, tr("NWChemプリセットを登録"), tr("名前"),
                                      QLineEdit::Normal, {}, &ok)
                    .trimmed();
    if (!ok || name.isEmpty())
        return;
    for (const auto &entry : userPresets)
        if (entry.toObject()["name"].toString() == name) {
            QMessageBox::information(dialogParent, tr("登録名"),
                                     tr("同名のプリセットがあります。別の名前で登録してください。"));
            return;
        }
    userPresets << QJsonObject{{"name", name}, {"settings", settings}};
    uiContext.setPreference(Preference::nwchemPresets,
                            QJsonDocument(userPresets).toJson(QJsonDocument::Compact));
    reload();
    uiContext.showMessage(tr("プリセット「%1」を登録しました。").arg(name), 5000);
}
} // namespace mf
