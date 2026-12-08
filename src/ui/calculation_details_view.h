// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "nwchem/nwchem.h"
#include "nwchem/nwchem_advanced.h"
#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QMap>
#include <QObject>
#include <QSet>
#include <QStringList>

class QLabel;
class QPalette;
class QPlainTextEdit;
class QPushButton;
class QToolButton;
class QVBoxLayout;
class QWidget;

namespace mf {
class Disclosure;
class Document;
class EditorContext;
class SettingsCard;

// Owns the per-section advanced NWChem detail disclosures, option rows, right-rail inspector card,
// and live input snippet preview, with O(1) focus tracking guarded by panel visibility.
class CalculationDetailsView : public QObject {
    Q_OBJECT
  public:
    CalculationDetailsView(EditorContext &editorContext, QWidget *hostWidget, const bool &busyFlag,
                           QObject *parent = nullptr);
    SettingsCard *inspectorCard() const {
        return detailCard;
    }
    void addSectionDetails(const QString &sectionKey, QVBoxLayout *cardBody, const QStringList &groups,
                           bool open);
    void refresh(const Document &d, bool canEdit, const QPalette &palette);
    void updateOutputFiles(const Document &d, const NwchemValidation &check);
    QSet<QString> filterRows(const Document &d, bool changedOnly);
    void openSection(const QString &sectionKey, bool showUnused);
    void selectDetail(const QString &key);
    void describeSelected();

    bool hasDetail(const QString &key) const {
        return details.contains(key);
    }
    const QString &selectedKey() const {
        return selectedDetail;
    }
    QString sectionOf(const QString &detailKey) const;
    QString optionLabel(const QString &detailKey) const;
    QWidget *rowWidget(const QString &detailKey) const;
    QWidget *editorWidget(const QString &detailKey) const;
    const AdvancedOption *option(const QString &detailKey) const;
    QStringList groupsInSection(const QString &sectionKey) const;
    int changedCountInSection(const QString &sectionKey, const QJsonObject &advanced) const;
    QLabel *groupHeading(const QString &group) const {
        return groupHeadings.value(group, nullptr);
    }
    QString sectionOfGroup(const QString &group) const;
    static QString valueText(const AdvancedOption &option, const QJsonValue &value);

  signals:
    void detailChangeRequested(QString key, QJsonValue value);
    void filterRefreshRequested();
    void showInputLineRequested(int line);

  protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

  private:
    struct Detail {
        const AdvancedOption *option = nullptr;
        QString section;
        QWidget *row = nullptr, *editor = nullptr;
        QLabel *name = nullptr, *state = nullptr;
        QPushButton *reset = nullptr;
    };
    struct DetailBox {
        Disclosure *disclosure = nullptr;
        QToolButton *toggle = nullptr;
        QWidget *body = nullptr;
        QPushButton *unused = nullptr;
        QLabel *empty = nullptr;
        QLabel *outputs = nullptr;
        QStringList groups;
        bool showUnused = false;
    };
    EditorContext &editorContext;
    QWidget *hostWidget;
    const bool &busy;
    QMap<QString, Detail> details;
    QMap<QString, DetailBox> detailBoxes;
    QMap<QString, QLabel *> groupHeadings;
    QHash<const QWidget *, QString> editorKeys;
    QString selectedDetail;
    SettingsCard *detailCard = nullptr;
    QLabel *detailTitle = nullptr, *detailKeyword = nullptr, *detailState = nullptr, *detailHelp = nullptr,
           *detailDefault = nullptr, *detailCurrent = nullptr, *detailScope = nullptr, *snippetNote = nullptr;
    QPlainTextEdit *snippet = nullptr;
    QPushButton *detailReset = nullptr, *showInInput = nullptr;

    void showSnippet(const AdvancedOption &option);
};
} // namespace mf
