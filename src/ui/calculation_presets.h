// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QMap>
#include <QObject>
#include <QStringList>
#include <functional>

class QMenu;
class QPushButton;
class QWidget;

namespace mf {
class EditorContext;
class UiServices;

// Owns the built-in and user-saved NWChem preset menu, diff tooltips, and preset storage dialog.
class CalculationPresetMenu : public QObject {
    Q_OBJECT
  public:
    using FormatValue = std::function<QString(const QString &key, const QJsonValue &value)>;
    CalculationPresetMenu(QPushButton *presetButton, QPushButton *storeButton, EditorContext &editorContext,
                          UiServices &uiContext, QWidget *dialogParent, const QStringList &fieldOrder,
                          const QMap<QString, QString> &labels, FormatValue formatValue,
                          const bool &busyFlag);
    void setEnabled(bool enabled);

  private:
    QPushButton *presetButton;
    QPushButton *storeButton;
    QMenu *menu;
    EditorContext &editorContext;
    UiServices &uiContext;
    QWidget *dialogParent;
    const QStringList &fieldOrder;
    const QMap<QString, QString> &labels;
    FormatValue formatValue;
    const bool &busy;
    QJsonArray userPresets;

    void reload();
    QString describe(const QJsonObject &preset) const;
    void apply(const QString &name, const QJsonObject &preset);
    void store();
};
} // namespace mf
