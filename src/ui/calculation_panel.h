// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "nwchem/nwchem.h"
#include "ui/editor_context.h"
#include <QHash>
#include <QMap>
#include <QWidget>
#include <optional>
class QCheckBox;
class QComboBox;
class QFormLayout;
class QFrame;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QTableWidget;
class QTreeWidget;
namespace mf {
class CalculationDetailsView;
class CalculationNebController;
class CalculationPresetMenu;
class CalculationSummary;
class ChoiceButtons;
class DiagnosticsList;
class NavList;
class SettingsCard;
class StatusCard;
// "計算条件": the sections of the form in a list at the left, the form as cards in the middle, and
// at the right the calculation in brief, the checks of the input, the detail chosen last and the
// settings changed from the defaults (each with its own reset). Composes CalculationPresetMenu,
// CalculationNebController, CalculationDetailsView and askPastedBasis.
class CalculationPanel : public QWidget {
    Q_OBJECT
  public:
    CalculationPanel(EditorContext &editorContext, UiServices &uiContext, WorkspaceActions &workspace,
                     QWidget *parent = nullptr);
    void refresh();
    // Shows this panel's field ("advanced:<key>" for details). Use WorkspaceActions::showSetting for routing.
    void showField(const QString &key);
    // Shows a detailed option (opening its section's details), or the details of a group ("dft").
    void showDetail(const QString &key);
    void showDetailGroup(const QString &group);
    // The title of the section that holds a setting ("基本設定"), or empty.
    QString sectionTitle(const QString &key) const;
    // Stop focus-out callbacks before the owner's document and undo stack are destroyed.
    void stopEditing();
    void applyChromeStyle();
    // The end of an NEB path ("neb_end"): forwarded to CalculationNebController.
    void setNebEndFromFile(const QString &path);
    void setNebEndFromResult();
    void setNebEndFromResultStructure(const Document &structure);
    void setNebEndFromCurrent();
    void swapNebEnds();
    bool loadingNebEnd() const;
    void cancelNebEndLoad();

  signals:
    void nebEndLoaded();
    void nebEndLoadFailed(QString message);
    // "結果ビューアの構造": answered by WorkspaceController with setNebEndFromResultStructure, or fails.
    void resultStructureRequested();

  protected:
    void resizeEvent(QResizeEvent *event) override;

  private:
    struct Section {
        QString key, title;
        SettingsCard *card;
        QFormLayout *form;
        QStringList keys;
        QLabel *note;
        QPushButton *reset;
        std::optional<NwchemSection> conditional;
    };
    EditorContext &editorContext;
    UiServices &uiContext;
    WorkspaceActions &workspace;
    bool busy = false, scrolling = false;
    CalculationPresetMenu *presetMenuController = nullptr;
    CalculationNebController *nebController = nullptr;
    CalculationDetailsView *detailsView = nullptr;
    QWidget *formWidget = nullptr, *navColumn = nullptr;
    QMap<QString, QWidget *> fields;
    QMap<QString, QWidget *> rows;
    QMap<QString, QLabel *> fieldLabels;
    QMap<QString, QString> sectionOf;
    QHash<QWidget *, QString> rowKeys;
    QVector<Section> sections;
    QList<ChoiceButtons *> choices;
    NavList *nav = nullptr;
    QPushButton *resetAll = nullptr;
    QComboBox *changeFilter = nullptr;
    ChoiceButtons *changeFilters = nullptr;
    QFrame *banner = nullptr, *restartBanner = nullptr;
    CalculationSummary *summaryCard = nullptr;
    StatusCard *validationCard = nullptr;
    QLabel *message = nullptr, *restartMessage = nullptr, *changeCount = nullptr, *noChanges = nullptr,
           *reference = nullptr, *passed = nullptr;
    DiagnosticsList *validation = nullptr;
    QTreeWidget *changes = nullptr;
    QPushButton *formalCharge = nullptr;
    QLineEdit *search = nullptr;
    QScrollArea *scroll = nullptr;
    QMap<QString, QString> labels;
    QStringList fieldOrder;
    QTableWidget *elementBases = nullptr;
    QTableWidget *constraints = nullptr;
    QTableWidget *fragments = nullptr;
    QLabel *scanCoordinate = nullptr, *scanCoordinate2 = nullptr, *monomers = nullptr, *pastedBasis = nullptr;
    QLabel *memoryState = nullptr;
    QPlainTextEdit *extraInput = nullptr, *extraTasks = nullptr;
    QString appliedExtra[2];

    QFormLayout *group(const QString &key, const QString &title);
    QFormLayout *group(NwchemSection section, const QString &title);
    void addRow(QFormLayout *form, const QString &key, const QString &label, QWidget *field);
    void choice(QFormLayout *form, const QString &label, const QString &key);
    void buttons(QFormLayout *form, const QString &label, const QString &key, bool chips,
                 const QStringList &texts = {});
    void integer(QFormLayout *form, const QString &label, const QString &key);
    void real(QFormLayout *form, const QString &label, const QString &key);
    void flag(QFormLayout *form, const QString &label, const QString &key);
    void help(QFormLayout *form, const QString &text);
    void change(const QString &key, const QJsonValue &value);
    void changeDetail(const QString &key, const QJsonValue &value);
    void pasteBasis();
    void addFragment(bool rest);
    void addConstraint();
    void setScanCoordinate(bool second = false);
    void refreshElementBases(const QJsonObject &settings);
    void refreshConstraintTable(const Document &d, const QJsonObject &settings);
    void refreshScanLabels(const Document &d, const QJsonObject &settings);
    void refreshFragments(const Document &d, const QJsonObject &settings);
    void refreshPastedBasisLabel(const QJsonObject &settings);
    void refreshMonomers(const Document &d);
    void refreshChanges(const QJsonObject &settings);
    void filterRows();
    QStringList changedKeys(const QJsonObject &settings) const;
    void reset(const QStringList &keys, const QString &name = {}, const QStringList &groups = {});
    void addDetails(const QString &section, const QStringList &groups, bool open);
    void openDetails(const QString &section, bool unused);
    bool changedOnly() const;
    QWidget *readOnlyRow(QLabel *value, QPushButton *link);
    void showSection(const QString &key);
    void followScroll();
    void applyFix(const QString &code, const QString &setting);
    QString valueText(const QString &key, const QJsonValue &value) const;
    void searchSettings(const QString &text);
};
} // namespace mf
