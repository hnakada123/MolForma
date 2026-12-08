// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/calculation_details_view.h"
#include "foundation/i18n.h"
#include "nwchem/nwchem_output.h"
#include "ui/chrome_layouts.h"
#include "ui/editor_context.h"
#include "ui/input_highlighter.h"
#include "ui/line_icons.h"
#include "ui/settings_widgets.h"
#include "ui/theme.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStyle>
#include <QTextBlock>
#include <QTextCursor>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace mf {
namespace {
QString markedLabel(const QString &text, bool changed, const QColor &accent) {
    return QString("<span style=\"color:%1\">●</span>&nbsp;%2")
        .arg(changed ? accent.name() : QString("transparent"), text.toHtmlEscaped());
}
} // namespace

CalculationDetailsView::CalculationDetailsView(EditorContext &editorServices, QWidget *host,
                                               const bool &busyFlag, QObject *parent)
    : QObject(parent), editorContext(editorServices), hostWidget(host), busy(busyFlag) {
    detailCard = new SettingsCard(tr("選んだ詳細設定"));
    detailCard->setObjectName("calculationDetailCard");
    auto *closeDetail = new QToolButton;
    closeDetail->setObjectName("calculationDetailClose");
    closeDetail->setIcon(lineIcon("close"));
    closeDetail->setProperty("flat", true);
    closeDetail->setToolTip(tr("閉じる"));
    detailCard->header()->addWidget(closeDetail);
    connect(closeDetail, &QToolButton::clicked, this, [this] { selectDetail({}); });
    detailTitle = new QLabel;
    detailTitle->setObjectName("calculationDetailTitle");
    detailTitle->setProperty("cardTitle", true);
    detailTitle->setWordWrap(true);
    detailCard->body()->addWidget(detailTitle);
    auto *keywordRow = new QHBoxLayout;
    detailKeyword = new QLabel;
    detailKeyword->setObjectName("calculationDetailKeyword");
    detailKeyword->setProperty("mono", true);
    detailKeyword->setProperty("muted", true);
    detailKeyword->setTextInteractionFlags(Qt::TextSelectableByMouse);
    keywordRow->addWidget(detailKeyword, 1);
    detailState = new QLabel;
    detailState->setObjectName("calculationDetailState");
    keywordRow->addWidget(detailState);
    detailCard->body()->addLayout(keywordRow);
    detailHelp = new QLabel;
    detailHelp->setObjectName("calculationDetailHelp");
    detailHelp->setTextFormat(Qt::PlainText);
    detailHelp->setWordWrap(true);
    detailCard->body()->addWidget(detailHelp);
    auto *facts = new FormLayout;
    facts->setHorizontalSpacing(14);
    facts->setVerticalSpacing(3);
    for (const auto &[name, label, objectName] :
         {std::tuple{QT_TR_NOOP("既定"), &detailDefault, "calculationDetailDefault"},
          {QT_TR_NOOP("現在"), &detailCurrent, "calculationDetailCurrent"},
          {QT_TR_NOOP("使う計算"), &detailScope, "calculationDetailScope"}}) {
        *label = new QLabel;
        (*label)->setObjectName(objectName);
        (*label)->setWordWrap(true);
        auto *term = new QLabel(tr(name));
        term->setProperty("muted", true);
        facts->addRow(term, *label);
    }
    detailCard->body()->addLayout(facts);
    snippet = new QPlainTextEdit;
    snippet->setObjectName("calculationSnippet");
    snippet->setReadOnly(true);
    snippet->setLineWrapMode(QPlainTextEdit::NoWrap);
    snippet->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    snippet->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    snippet->setProperty("log", true);
    highlightInput(snippet->document());
    detailCard->body()->addWidget(snippet);
    snippetNote = new QLabel;
    snippetNote->setObjectName("calculationSnippetNote");
    snippetNote->setProperty("muted", true);
    snippetNote->setWordWrap(true);
    detailCard->body()->addWidget(snippetNote);
    auto *detailActions = new QHBoxLayout;
    detailReset = new QPushButton(tr("既定に戻す"));
    detailReset->setObjectName("calculationDetailReset");
    detailReset->setIcon(lineIcon("reset"));
    showInInput = new QPushButton(tr("入力で見る"));
    showInInput->setObjectName("calculationShowInInput");
    showInInput->setIcon(lineIcon("document"));
    showInInput->setToolTip(tr("「入力プレビュー」でこの項目の行を表示します。"));
    detailActions->addWidget(detailReset);
    detailActions->addWidget(showInInput);
    detailActions->addStretch();
    detailCard->body()->addLayout(detailActions);
    connect(detailReset, &QPushButton::clicked, this,
            [this] { emit detailChangeRequested(selectedDetail, QJsonValue::Undefined); });
    connect(showInInput, &QPushButton::clicked, this, [this] {
        if (const auto line = showInInput->property("line").toInt(); line >= 0)
            emit showInputLineRequested(line);
    });
    detailCard->hide();

    // Working in the editor of a detail chooses it, so the card at the right follows the keyboard.
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget *, QWidget *now) {
        if (!now || !hostWidget || !hostWidget->isVisible())
            return;
        for (const QWidget *w = now; w && w != hostWidget; w = w->parentWidget()) {
            if (const auto it = editorKeys.constFind(w); it != editorKeys.constEnd()) {
                if (selectedDetail != *it)
                    selectDetail(*it);
                return;
            }
        }
    });
}

void CalculationDetailsView::addSectionDetails(const QString &key, QVBoxLayout *cardBody,
                                               const QStringList &groups, bool open) {
    DetailBox box;
    box.groups = groups;
    box.disclosure = new Disclosure(tr("詳細設定"), open);
    box.toggle = box.disclosure->button();
    box.toggle->setObjectName("calculationDetails_" + key);
    box.toggle->setToolTip(tr("NWChemの各ブロックへ直接指定する項目です。空欄の項目は既定値を使います。"));
    cardBody->addWidget(box.disclosure, 0, Qt::AlignLeft);
    box.body = new QWidget;
    box.body->setObjectName("calculationDetailBody_" + key);
    auto *layout = new QVBoxLayout(box.body);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(1);
    cardBody->addWidget(box.body);
    for (const auto &group : groups) {
        QString title = group;
        for (const auto &g : nwchemAdvancedGroups())
            if (g.value == group)
                title = g.value == "visualization" ? tr("CUBE / MOLDEN 出力") : g.label;
        auto *heading = new QLabel(title);
        heading->setObjectName("calculationDetailGroup_" + group);
        heading->setProperty("detailGroup", true);
        layout->addWidget(heading);
        groupHeadings[group] = heading;
        for (const auto &o : nwchemAdvancedOptions()) {
            if (o.group != group)
                continue;
            Detail detail;
            detail.option = &o;
            detail.section = key;
            // Name and keyword, editor, state and reset, in columns of the same width in every row.
            detail.row = new QWidget;
            detail.row->setObjectName("calculationDetailRow_" + o.key);
            detail.row->setProperty("detailRow", true);
            detail.row->setProperty("detailKey", o.key);
            detail.row->setAttribute(Qt::WA_StyledBackground);
            detail.row->setAttribute(Qt::WA_Hover);
            detail.row->installEventFilter(this);
            auto *row = new QHBoxLayout(detail.row);
            row->setContentsMargins(8, 4, 4, 4);
            row->setSpacing(10);
            auto *names = new QVBoxLayout;
            names->setSpacing(0);
            detail.name = new QLabel;
            detail.name->setTextFormat(Qt::RichText);
            detail.name->setWordWrap(true);
            names->addWidget(detail.name);
            auto *keyword = new QLabel(o.keyword);
            keyword->setProperty("caption", true);
            keyword->setProperty("mono", true);
            names->addWidget(keyword);
            row->addLayout(names, 1);
            const auto tip = tr("%1\nNWChem: %2\n未指定: %3").arg(o.help, o.keyword, o.defaultText);
            detail.row->setToolTip(tip);
            if (o.kind == AdvancedKind::Flag) {
                auto *check = new QCheckBox(tr("オン"));
                detail.editor = check;
                connect(check, &QCheckBox::toggled, this, [this, optKey = o.key](bool value) {
                    emit detailChangeRequested(optKey, value ? QJsonValue(true) : QJsonValue::Undefined);
                });
            } else if (o.kind == AdvancedKind::Choice) {
                auto *choices = new QComboBox;
                choices->addItem(QString(), "");
                for (const auto &c : o.choices)
                    choices->addItem(c.label, c.value);
                detail.editor = choices;
                connect(choices, &QComboBox::currentIndexChanged, this, [this, choices, optKey = o.key] {
                    const auto value = choices->currentData().toString();
                    emit detailChangeRequested(optKey,
                                               value.isEmpty() ? QJsonValue::Undefined : QJsonValue(value));
                });
            } else {
                auto *edit = new QLineEdit;
                edit->setClearButtonEnabled(true);
                detail.editor = edit;
                connect(edit, &QLineEdit::editingFinished, this, [this, edit, &o] {
                    if (!busy && edit->isModified())
                        emit detailChangeRequested(o.key, parseNwchemAdvanced(o, edit->text()));
                    edit->setModified(false);
                });
            }
            detail.editor->setObjectName("advanced_" + o.key);
            detail.editor->setToolTip(tip);
            detail.editor->setFixedWidth(230);
            editorKeys.insert(detail.editor, o.key);
            row->addWidget(detail.editor);
            detail.state = new QLabel;
            detail.state->setObjectName("calculationDetailState_" + o.key);
            detail.state->setAlignment(Qt::AlignCenter);
            detail.state->setFixedWidth(52);
            row->addWidget(detail.state);
            detail.reset = new QPushButton;
            detail.reset->setObjectName("advancedResetField_" + o.key);
            detail.reset->setIcon(lineIcon("reset"));
            detail.reset->setProperty("flat", true);
            detail.reset->setToolTip(
                tr("この項目を既定に戻します（明示指定を解除）。「元に戻す」で戻せます。"));
            auto policy = detail.reset->sizePolicy();
            policy.setRetainSizeWhenHidden(true);
            detail.reset->setSizePolicy(policy);
            row->addWidget(detail.reset);
            connect(detail.reset, &QPushButton::clicked, this, [this, optKey = o.key] {
                // Later: the click may not hide its own button while it is still being handled.
                QTimer::singleShot(
                    0, this, [this, optKey] { emit detailChangeRequested(optKey, QJsonValue::Undefined); });
            });
            layout->addWidget(detail.row);
            details[o.key] = detail;
        }
    }
    box.empty = captionLabel(tr("この計算で使う詳細設定はありません。"));
    box.empty->setWordWrap(true);
    box.empty->setContentsMargins(8, 2, 0, 2);
    layout->addWidget(box.empty);
    box.unused = new QPushButton;
    box.unused->setObjectName("calculationDetailUnused_" + key);
    box.unused->setProperty("link", true);
    box.unused->setCursor(Qt::PointingHandCursor);
    box.unused->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    box.unused->setToolTip(tr("今の計算では入力に入らない項目です。値は保存され、対応する計算に切り替えると"
                              "使います（保留）。"));
    layout->addWidget(box.unused, 0, Qt::AlignLeft);
    if (groups.contains("visualization")) {
        box.outputs = new QLabel;
        box.outputs->setObjectName("calculationOutputFiles");
        box.outputs->setProperty("muted", true);
        box.outputs->setTextFormat(Qt::PlainText);
        box.outputs->setWordWrap(true);
        box.outputs->setTextInteractionFlags(Qt::TextSelectableByMouse);
        box.outputs->setContentsMargins(8, 6, 0, 0);
        box.outputs->setToolTip(
            tr("保存先は「永続ファイルのディレクトリ」に従います。この出力設定はプリセットの"
               "切替後も保持します。"));
        layout->addWidget(box.outputs);
    }
    box.body->setVisible(open);
    connect(box.toggle, &QToolButton::toggled, this, [this] { emit filterRefreshRequested(); });
    connect(box.unused, &QPushButton::clicked, this, [this, key] {
        detailBoxes[key].showUnused = !detailBoxes[key].showUnused;
        emit filterRefreshRequested();
    });
    detailBoxes[key] = box;
}

void CalculationDetailsView::refresh(const Document &d, bool canEdit, const QPalette &pal) {
    const auto a = nwchemAdvanced(d);
    const ChromeColors colors(pal);
    QMap<QString, int> totals, changedCounts;
    for (auto &detail : details) {
        const auto &o = *detail.option;
        const auto v = a.value(o.key);
        const bool used = nwchemAdvancedApplies(o, d), changed = !v.isUndefined();
        const auto blank = nwchemAdvancedDefault(o, d);
        {
            const QSignalBlocker blocker(detail.editor);
            if (auto *line = qobject_cast<QLineEdit *>(detail.editor)) {
                const auto value = changed ? nwchemAdvancedText(v) : QString();
                if (line->text() != value)
                    line->setText(value);
                line->setPlaceholderText(blank);
            } else if (auto *check = qobject_cast<QCheckBox *>(detail.editor)) {
                check->setChecked(v.toBool());
                check->setText(v.toBool() ? tr("オン") : tr("オフ"));
            } else if (auto *combo = qobject_cast<QComboBox *>(detail.editor)) {
                while (combo->count() > o.choices.size() + 1)
                    combo->removeItem(combo->count() - 1);
                combo->setItemText(0, tr("既定（%1）").arg(blank));
                int index = changed ? combo->findData(v.toString()) : 0;
                if (index < 0) {
                    combo->addItem(tr("未対応: %1").arg(nwchemAdvancedText(v)), v.toString());
                    index = combo->count() - 1;
                }
                combo->setCurrentIndex(index);
            }
        }
        detail.editor->setEnabled(canEdit && used);
        detail.reset->setVisible(changed);
        detail.reset->setEnabled(canEdit && changed);
        const auto text = markedLabel(o.label, changed, colors.accent);
        if (detail.name->text() != text)
            detail.name->setText(text);
        setStyledProperty(detail.name, "muted", !used);
        const auto error = nwchemAdvancedError(o, v);
        const QString kind = !changed           ? QString("none")
                             : !error.isEmpty() ? "error"
                             : used             ? "applied"
                                                : "pending";
        detail.state->setText(kind == "error"     ? tr("エラー")
                              : kind == "applied" ? tr("適用")
                              : kind == "pending" ? tr("保留")
                                                  : QString());
        detail.state->setToolTip(!error.isEmpty()    ? tr("エラー: %1").arg(error)
                                 : kind == "applied" ? tr("入力へ反映します。")
                                 : kind == "pending" ? tr("保留: 今の計算では使いません。")
                                                     : QString());
        setStyledProperty(detail.state, "pill", kind);
        ++totals[detail.section];
        changedCounts[detail.section] += changed;
    }
    for (auto it = detailBoxes.begin(); it != detailBoxes.end(); ++it) {
        const int changed = changedCounts.value(it.key());
        it->disclosure->setDetail(changed
                                      ? tr("%n 項目 · 変更 %1", nullptr, totals.value(it.key())).arg(changed)
                                      : tr("%n 項目", nullptr, totals.value(it.key())));
    }
}

void CalculationDetailsView::updateOutputFiles(const Document &d, const NwchemValidation &check) {
    if (auto *outputs = detailBoxes.value("orbitals").outputs) {
        const auto files = nwchemOutputFiles(d, check);
        outputs->setText(files.isEmpty() ? tr("CUBE・MOLDENの出力はオフです。")
                                         : tr("計算後に出力するファイル:\n%1").arg(files.join('\n')));
    }
}

QSet<QString> CalculationDetailsView::filterRows(const Document &d, bool changedOnly) {
    const auto a = nwchemAdvanced(d);
    QSet<QString> changedSections;
    for (auto it = detailBoxes.begin(); it != detailBoxes.end(); ++it) {
        auto &box = it.value();
        int shown = 0, unused = 0;
        bool changedHere = false;
        QSet<QString> shownGroups;
        for (const auto &detail : std::as_const(details)) {
            if (detail.section != it.key())
                continue;
            const bool mine = a.contains(detail.option->key), used = nwchemAdvancedApplies(*detail.option, d);
            const bool show = changedOnly ? mine : used || mine || box.showUnused;
            changedHere |= mine;
            unused += !used && !mine;
            shown += show;
            if (show)
                shownGroups.insert(detail.option->group);
            detail.row->setVisible(show);
        }
        if (changedHere)
            changedSections.insert(it.key());
        for (const auto &group : std::as_const(box.groups))
            groupHeadings[group]->setVisible(shownGroups.contains(group));
        box.disclosure->setVisible(!changedOnly || changedHere);
        box.body->setVisible(box.toggle->isChecked() || (changedOnly && changedHere));
        box.empty->setVisible(!shown);
        box.unused->setVisible(!changedOnly && unused);
        box.unused->setText(box.showUnused ? tr("この計算で使わない項目を隠す")
                                           : tr("この計算で使わない項目も表示（%1）").arg(unused));
        if (box.outputs)
            box.outputs->setVisible(!changedOnly);
    }
    return changedSections;
}

void CalculationDetailsView::openSection(const QString &sectionKey, bool showUnused) {
    if (!detailBoxes.contains(sectionKey))
        return;
    auto &box = detailBoxes[sectionKey];
    box.showUnused |= showUnused;
    if (box.disclosure->isOpen())
        emit filterRefreshRequested();
    else
        box.disclosure->setOpen(true);
}

void CalculationDetailsView::selectDetail(const QString &key) {
    for (const auto &name : {selectedDetail, key})
        if (auto *row = details.value(name).row)
            setStyledProperty(row, "selected", name == key);
    selectedDetail = details.contains(key) ? key : QString();
    detailCard->setVisible(!selectedDetail.isEmpty());
    if (!selectedDetail.isEmpty())
        describeSelected();
}

void CalculationDetailsView::describeSelected() {
    if (!details.contains(selectedDetail))
        return;
    const auto &detail = details[selectedDetail];
    const auto &o = *detail.option;
    const auto &d = editorContext.displayDocument();
    const auto a = nwchemAdvanced(d);
    detailTitle->setText(o.label);
    detailKeyword->setText(nwchemAdvancedBlock(o, d) == o.keyword || o.group == "files"
                               ? o.keyword
                               : nwchemAdvancedBlock(o, d) + " › " + o.keyword);
    detailState->setText(detail.state->text());
    detailState->setProperty("pill", detail.state->property("pill"));
    detailState->setVisible(!detail.state->text().isEmpty());
    repolish(detailState);
    const auto error = nwchemAdvancedError(o, a.value(o.key));
    detailHelp->setText(error.isEmpty() ? o.help : tr("%1\nエラー: %2").arg(o.help, error));
    detailDefault->setText(nwchemAdvancedDefault(o, d));
    detailCurrent->setText(a.contains(o.key) ? valueText(o, a[o.key]) : tr("空欄（既定）"));
    detailScope->setText(nwchemAdvancedApplies(o, d)
                             ? nwchemAdvancedScope(o)
                             : tr("%1（今の計算では使いません）").arg(nwchemAdvancedScope(o)));
    showSnippet(o);
    snippetNote->setVisible(!snippetNote->text().isEmpty());
    detailReset->setEnabled(a.contains(o.key) && editorContext.editable());
    showInInput->setEnabled(showInInput->property("line").toInt() >= 0);
}

void CalculationDetailsView::showSnippet(const AdvancedOption &o) {
    // The block of the generated input that carries the option, its own lines marked.
    const auto &d = editorContext.displayDocument();
    snippet->clear();
    snippet->setExtraSelections({});
    showInInput->setProperty("line", -1);
    NwchemGeneratedInput generated;
    try {
        generated = generateNwchemInput(d);
    } catch (const std::exception &) {
    }
    const auto &input = generated.text;
    const bool active = nwchemAdvancedApplies(o, d), changed = nwchemAdvanced(d).contains(o.key);
    if (input.isEmpty()) {
        snippet->hide();
        snippetNote->setText(tr("入力を生成できません。上の検査結果を確認してください。"));
        return;
    }
    if (!active) {
        snippet->hide();
        snippetNote->setText(changed ? tr("今の計算では使わないため、入力に入りません（保留）。")
                                     : tr("今の計算では使いません。"));
        return;
    }
    const auto lines = input.split('\n');
    const auto &outline = generated.outline;
    const auto ownLines = outline.settings.value(o.key);
    const auto name = nwchemAdvancedBlock(o, d);
    const NwchemInputBlock *block = nullptr;
    for (const auto &b : outline.blocks) {
        const bool carries = std::any_of(ownLines.begin(), ownLines.end(),
                                         [&](int line) { return line >= b.line && line < b.line + b.lines; });
        if (carries) {
            block = &b;
            break;
        }
        if (!block && b.keyword == name)
            block = &b;
    }
    if (!block) {
        snippet->hide();
        snippetNote->setText(changed ? tr("この値を書き込む行はありません。")
                                     : tr("空欄のため指定しません（既定値を使います）。"));
        return;
    }
    QList<int> own;
    for (int i = block->line; i < block->line + block->lines; ++i)
        if (changed && ownLines.contains(i) && outline.advanced.contains(i))
            own << i;
    // The header, the option's lines with a neighbor each, and the end; "…" for what is left out.
    QList<int> shown{block->line};
    const int end = block->line + block->lines - 1;
    const auto add = [&](int i) {
        if (i > block->line && i <= end && !shown.contains(i))
            shown << i;
    };
    if (own.isEmpty())
        for (int i = block->line + 1; i <= std::min(end, block->line + 5); ++i)
            add(i);
    for (const int i : std::as_const(own))
        for (const int j : {i - 1, i, i + 1})
            add(j);
    add(end);
    std::sort(shown.begin(), shown.end());
    QStringList text;
    QList<int> marks;
    for (int k = 0; k < shown.size(); ++k) {
        if (k && shown[k] > shown[k - 1] + 1)
            text << "  …";
        if (own.contains(shown[k]))
            marks << text.size();
        text << lines[shown[k]];
    }
    snippet->setPlainText(text.join('\n'));
    QList<QTextEdit::ExtraSelection> selections;
    const ChromeColors colors(hostWidget ? hostWidget->palette() : QApplication::palette());
    for (const int mark : std::as_const(marks)) {
        QTextEdit::ExtraSelection selection;
        selection.cursor = QTextCursor(snippet->document()->findBlockByNumber(mark));
        selection.format.setBackground(colors.tint);
        selection.format.setProperty(QTextFormat::FullWidthSelection, true);
        selections << selection;
    }
    snippet->setExtraSelections(selections);
    // As tall as its lines, with room for the scroll bar of long lines.
    snippet->setFixedHeight(snippet->fontMetrics().lineSpacing() * int(text.size()) +
                            int(2 * snippet->document()->documentMargin()) + 2 * snippet->frameWidth() +
                            snippet->style()->pixelMetric(QStyle::PM_ScrollBarExtent) + 2);
    snippet->show();
    showInInput->setProperty("line", own.isEmpty() ? block->line : own.first());
    snippetNote->setText(changed ? QString() : tr("空欄のため、ここには指定しません（既定値を使います）。"));
}

QString CalculationDetailsView::sectionOf(const QString &detailKey) const {
    return details.value(detailKey).section;
}

QString CalculationDetailsView::optionLabel(const QString &detailKey) const {
    const auto *opt = details.value(detailKey).option;
    return opt ? opt->label : QString();
}

QWidget *CalculationDetailsView::rowWidget(const QString &detailKey) const {
    return details.value(detailKey).row;
}

QWidget *CalculationDetailsView::editorWidget(const QString &detailKey) const {
    return details.value(detailKey).editor;
}

const AdvancedOption *CalculationDetailsView::option(const QString &detailKey) const {
    return details.value(detailKey).option;
}

QStringList CalculationDetailsView::groupsInSection(const QString &sectionKey) const {
    return detailBoxes.value(sectionKey).groups;
}

int CalculationDetailsView::changedCountInSection(const QString &sectionKey,
                                                  const QJsonObject &advanced) const {
    int count = 0;
    for (const auto &detail : details)
        count += detail.section == sectionKey && advanced.contains(detail.option->key);
    return count;
}

QString CalculationDetailsView::sectionOfGroup(const QString &group) const {
    for (auto it = detailBoxes.cbegin(); it != detailBoxes.cend(); ++it)
        if (it->groups.contains(group))
            return it.key();
    return {};
}

QString CalculationDetailsView::valueText(const AdvancedOption &o, const QJsonValue &value) {
    if (o.kind == AdvancedKind::Flag)
        return value.toBool() ? tr("オン") : tr("オフ");
    for (const auto &c : o.choices)
        if (c.value == value.toString())
            return c.label;
    return nwchemAdvancedText(value);
}

bool CalculationDetailsView::eventFilter(QObject *watched, QEvent *event) {
    // A click anywhere in the row of a detail chooses it.
    if (event->type() == QEvent::MouseButtonPress)
        if (const auto key = watched->property("detailKey").toString(); !key.isEmpty())
            selectDetail(key);
    return QObject::eventFilter(watched, event);
}
} // namespace mf
