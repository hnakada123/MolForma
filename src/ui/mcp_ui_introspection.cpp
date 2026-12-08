// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/mcp_ui_introspection.h"
#include "foundation/error.h"
#include "mcp/json_schema.h"
#include "mcp/tools.h"
#include "ui/mcp_ui_guard.h"
#include "ui/molecule_view.h"
#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractSlider>
#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QShortcut>
#include <QSpinBox>
#include <QTabWidget>
#include <QTextEdit>
#include <algorithm>
#include <cmath>
#include <functional>

namespace mf {
using namespace mcp_detail;
namespace {
constexpr int MaxDestroyedHandles = 4096;

int checkIndex(int n, int size) {
    if (n < 0 || n >= size)
        fail("Index is outside the available range (indices are zero-based).");
    return n;
}

QString sliceTextWithinBytes(const QString &text, int offset, int maxChars, qsizetype maxBytes) {
    if (offset < 0 || offset >= text.size() || maxChars <= 0)
        return {};
    int count = std::min<int>(maxChars, int(text.size()) - offset);
    QString slice = text.mid(offset, count);
    while (slice.size() > 1 && slice.toUtf8().size() > maxBytes) {
        count = std::max(1, int(slice.size() * maxBytes / std::max<qsizetype>(1, slice.toUtf8().size())));
        if (count >= slice.size())
            count = slice.size() - 1;
        slice = text.mid(offset, count);
    }
    return slice;
}

bool containsProtectedObjectNamed(QWidget &window, const QString &name) {
    if (name.isEmpty())
        return false;
    QSet<QObject *> seen;
    bool found = false;
    std::function<void(QObject *, bool)> visit = [&](QObject *o, bool underProtected) {
        if (!o || found || seen.contains(o))
            return;
        seen.insert(o);
        const bool prot = underProtected || o->property("mcpProtected").toBool();
        if (prot && o->objectName() == name) {
            found = true;
            return;
        }
        if (auto *w = qobject_cast<QWidget *>(o))
            for (auto *a : w->actions())
                visit(a, prot);
        for (auto *c : o->children())
            visit(c, prot);
    };
    visit(&window, false);
    for (auto *w : QApplication::topLevelWidgets())
        if (belongsTo(w, &window))
            visit(w, false);
    return found;
}
} // namespace

QString McpWidgetRegistry::handle(QObject *object) {
    if (!object)
        return {};
    if (const auto it = byObject.constFind(object); it != byObject.constEnd())
        return *it;
    const auto id = "ui-" + QString::number(++nextHandle);
    byHandle.insert(id, object);
    byObject.insert(object, id);
    connect(object, &QObject::destroyed, this, [this, id](QObject *dead) {
        byHandle.remove(id);
        byObject.remove(dead);
        if (!destroyedHandles.contains(id)) {
            destroyedHandles.insert(id);
            destroyedOrder.append(id);
            while (destroyedOrder.size() > MaxDestroyedHandles)
                destroyedHandles.remove(destroyedOrder.takeFirst());
        }
    });
    return id;
}

QList<QObject *> McpWidgetRegistry::discover(QWidget &window, bool hidden) const {
    QList<QObject *> result;
    QSet<QObject *> seen;
    std::function<void(QObject *)> visit = [&](QObject *o) {
        if (!o || seen.contains(o))
            return;
        seen.insert(o);
        // Never expose mcpProtected dialogs or any of their child controls to discovery.
        if (isProtectedObject(o))
            return;
        if (auto *w = qobject_cast<QWidget *>(o)) {
            if (hidden || w->isVisible())
                result.append(o);
            for (auto *a : w->actions())
                visit(a);
        } else if (qobject_cast<QAction *>(o) || qobject_cast<QShortcut *>(o))
            result.append(o);
        for (auto *c : o->children())
            visit(c);
    };
    visit(&window);
    for (auto *w : QApplication::topLevelWidgets())
        if (belongsTo(w, &window))
            visit(w);
    return result;
}

QObject *McpWidgetRegistry::resolve(QWidget &window, const QString &target, bool allowProtectedReason) const {
    if (target.isEmpty() || target == "mainWindow")
        return &window;
    if (const auto it = byHandle.constFind(target); it != byHandle.constEnd()) {
        if (isProtectedObject(*it))
            fail(allowProtectedReason
                     ? QString("This dialog must be answered by the user in MolForma; MCP cannot operate it.")
                     : QString("Unknown UI target; discover it with get_ui."));
        return *it;
    }
    if (destroyedHandles.contains(target))
        fail("This UI target was destroyed; refresh get_ui.");
    QObject *found = nullptr;
    for (auto *o : discover(window, true)) {
        if (o->objectName() != target)
            continue;
        if (found)
            fail("Ambiguous objectName; use the opaque target from get_ui.");
        found = o;
    }
    if (!found) {
        if (allowProtectedReason && containsProtectedObjectNamed(window, target))
            fail("This dialog must be answered by the user in MolForma; MCP cannot operate it.");
        fail("Unknown UI target; discover it with get_ui.");
    }
    return found;
}

QString mcpObjectText(QObject *object) {
    if (auto *a = qobject_cast<QAction *>(object))
        return a->text();
    if (auto *b = qobject_cast<QAbstractButton *>(object))
        return b->text();
    if (auto *l = qobject_cast<QLabel *>(object))
        return l->text();
    if (auto *l = qobject_cast<QLineEdit *>(object))
        return l->echoMode() == QLineEdit::Normal ? l->text() : QString();
    if (auto *e = qobject_cast<QPlainTextEdit *>(object))
        return e->toPlainText();
    if (auto *e = qobject_cast<QTextEdit *>(object))
        return e->toPlainText();
    if (auto *g = qobject_cast<QGroupBox *>(object))
        return g->title();
    if (auto *w = qobject_cast<QWidget *>(object))
        return w->windowTitle();
    return {};
}

QModelIndex mcpModelParent(QAbstractItemView *view, const QJsonObject &args) {
    auto parent = view->rootIndex();
    auto *model = view->model();
    for (const auto &row : args["parentRows"].toArray()) {
        const int r = checkIndex(row.toInt(), model->rowCount(parent));
        parent = model->index(r, 0, parent);
        if (!parent.isValid())
            fail("Invalid parentRows path in item model.");
    }
    return parent;
}

QJsonObject describeUiObject(McpWidgetRegistry &registry, QObject *o, const McpPolicy &policy) {
    QJsonObject item{{"target", registry.handle(o)},
                     {"objectName", o->objectName()},
                     {"class", o->metaObject()->className()},
                     {"parent", registry.handle(o->parent())},
                     {"text", mcpObjectText(o).left(4096)}};
    // A file dialog itself is answered with ui_file_dialog.
    if (const auto reason = blockedReason(o, qobject_cast<QFileDialog *>(o) ? "ui_file_dialog" : "", policy);
        !reason.isEmpty())
        item["blocked"] = reason;
    if (auto *w = qobject_cast<QWidget *>(o)) {
        item["visible"] = w->isVisible();
        item["enabled"] = w->isEnabled();
        item["accessibleName"] = w->accessibleName();
        item["tooltip"] = w->toolTip().left(4096);
        item["geometry"] = QJsonArray{w->x(), w->y(), w->width(), w->height()};
        item["window"] = registry.handle(w->window());
        if (auto *p = w->parentWidget())
            if (auto *f = qobject_cast<QFormLayout *>(p->layout()))
                if (auto *label = f->labelForField(w))
                    item["label"] = mcpObjectText(label);
    }
    if (auto *a = qobject_cast<QAction *>(o)) {
        item["enabled"] = a->isEnabled();
        item["visible"] = a->isVisible();
        item["checkable"] = a->isCheckable();
        item["value"] = a->isChecked();
        item["shortcut"] = a->shortcut().toString(QKeySequence::PortableText);
    }
    if (auto *s = qobject_cast<QShortcut *>(o)) {
        item["enabled"] = s->isEnabled();
        item["shortcut"] = s->key().toString(QKeySequence::PortableText);
    }
    if (auto *b = qobject_cast<QAbstractButton *>(o)) {
        item["checkable"] = b->isCheckable();
        item["value"] = b->isChecked();
    }
    if (auto *g = qobject_cast<QGroupBox *>(o)) {
        item["checkable"] = g->isCheckable();
        item["value"] = g->isChecked();
    }
    if (auto *s = qobject_cast<QAbstractSlider *>(o)) {
        item["value"] = s->value();
        item["minimum"] = s->minimum();
        item["maximum"] = s->maximum();
    }
    if (auto *s = qobject_cast<QSpinBox *>(o)) {
        item["value"] = s->value();
        item["minimum"] = s->minimum();
        item["maximum"] = s->maximum();
    }
    if (auto *s = qobject_cast<QDoubleSpinBox *>(o)) {
        item["value"] = s->value();
        item["minimum"] = s->minimum();
        item["maximum"] = s->maximum();
    }
    if (auto *l = qobject_cast<QLineEdit *>(o))
        item["readOnly"] = l->isReadOnly();
    if (auto *e = qobject_cast<QPlainTextEdit *>(o))
        item["readOnly"] = e->isReadOnly();
    if (auto *e = qobject_cast<QTextEdit *>(o))
        item["readOnly"] = e->isReadOnly();
    if (auto *c = qobject_cast<QComboBox *>(o)) {
        item["count"] = c->count();
        item["index"] = c->currentIndex();
        item["value"] = c->currentText();
    }
    if (auto *t = qobject_cast<QTabWidget *>(o)) {
        item["index"] = t->currentIndex();
        QJsonArray tabs;
        for (int i = 0; i < t->count(); ++i)
            tabs.append(QJsonObject{{"index", i},
                                    {"text", t->tabText(i)},
                                    {"enabled", t->isTabEnabled(i)},
                                    {"target", registry.handle(t->widget(i))}});
        item["tabs"] = tabs;
    }
    if (auto *v = qobject_cast<QAbstractItemView *>(o); v && v->model()) {
        item["rows"] = v->model()->rowCount(v->rootIndex());
        item["columns"] = v->model()->columnCount(v->rootIndex());
        item["currentRow"] = v->currentIndex().row();
        item["currentColumn"] = v->currentIndex().column();
    }
    if (auto *d = qobject_cast<QDialog *>(o))
        item["modal"] = d->isModal();
    if (auto *f = qobject_cast<QFileDialog *>(o)) {
        item["directory"] = f->directory().absolutePath();
        item["files"] = QJsonArray::fromStringList(f->selectedFiles());
        item["filters"] = QJsonArray::fromStringList(f->nameFilters());
        item["save"] = f->acceptMode() == QFileDialog::AcceptSave;
    }
    return item;
}

QJsonObject getUiResponse(McpWidgetRegistry &registry, QWidget &window, const QJsonObject &args,
                          const McpPolicy &policy) {
    QJsonArray items;
    int total = 0;
    qsizetype bytes = 0;
    bool full = false;
    const auto query = args["query"].toString();
    const int offset = args["offset"].toInt(), limit = args["limit"].toInt(200);
    for (auto *o : registry.discover(window, args["includeHidden"].toBool())) {
        if (!query.isEmpty() &&
            !(o->objectName() + ' ' + o->metaObject()->className() + ' ' + mcpObjectText(o))
                 .contains(query, Qt::CaseInsensitive))
            continue;
        if (!full && total >= offset && items.size() < limit)
            full = !appendPage(items, describeUiObject(registry, o, policy), bytes);
        ++total;
    }
    auto *modal = QApplication::activeModalWidget();
    auto *popup = QApplication::activePopupWidget();
    const QString modalHandle =
        modal && belongsTo(modal, &window) && !isProtectedObject(modal) ? registry.handle(modal) : QString();
    const QString popupHandle =
        popup && belongsTo(popup, &window) && !isProtectedObject(popup) ? registry.handle(popup) : QString();
    return {{"items", items},
            {"total", total},
            {"offset", offset},
            {"nextOffset", offset + items.size()},
            {"activeModal", modalHandle},
            {"activePopup", popupHandle}};
}

QJsonObject getUiItemResponse(McpWidgetRegistry &registry, QWidget &window, const QJsonObject &args,
                              const McpPolicy &policy) {
    auto *o = registry.resolve(window, args["target"].toString(), false);
    auto out = describeUiObject(registry, o, policy);
    const int offset = args["offset"].toInt(), limit = args["limit"].toInt(100);
    const auto text = mcpObjectText(o);
    const QString textSlice = sliceTextWithinBytes(text, offset, args["limit"].toInt(4096), McpPageBytes);
    out["text"] = textSlice;
    out["textLength"] = text.size();
    const int textNext = std::min<int>(int(text.size()), offset + int(textSlice.size()));
    out["textNextOffset"] = textNext;

    QJsonArray items;
    qsizetype bytes = 0;
    bool hasCollection = false;
    if (auto *c = qobject_cast<QComboBox *>(o)) {
        hasCollection = true;
        for (int i = offset; i < std::min(c->count(), offset + std::min(limit, 1000)); ++i)
            if (!appendPage(items,
                            QJsonObject{{"index", i},
                                        {"text", c->itemText(i)},
                                        {"data", QJsonValue::fromVariant(c->itemData(i))}},
                            bytes))
                break;
    }
    if (auto *v = qobject_cast<QAbstractItemView *>(o); v && v->model()) {
        hasCollection = true;
        const auto parent = mcpModelParent(v, args);
        auto *m = v->model();
        auto *selModel = v->selectionModel();
        out["rows"] = m->rowCount(parent);
        for (int row = offset; row < std::min(m->rowCount(parent), offset + std::min(limit, 200)); ++row) {
            QJsonArray cells;
            for (int col = 0; col < std::min(m->columnCount(parent), 64); ++col) {
                const auto i = m->index(row, col, parent);
                const auto check = i.data(Qt::CheckStateRole);
                const auto rect = v->visualRect(i);
                cells.append(
                    QJsonObject{{"column", col},
                                {"text", i.data().toString().left(4096)},
                                {"data", QJsonValue::fromVariant(i.data(Qt::UserRole))},
                                {"editable", bool(i.flags() & Qt::ItemIsEditable)},
                                {"enabled", bool(i.flags() & Qt::ItemIsEnabled)},
                                {"checkState", check.isValid() ? QJsonValue(check.toInt()) : QJsonValue()},
                                {"selected", selModel ? selModel->isSelected(i) : false},
                                {"children", m->rowCount(i)},
                                {"geometry", QJsonArray{rect.x(), rect.y(), rect.width(), rect.height()}}});
            }
            if (!appendPage(items, QJsonObject{{"row", row}, {"cells", cells}}, bytes))
                break;
        }
        out["viewport"] = registry.handle(v->viewport());
    }
    // The 3D views list their atoms with the widget positions ui_input clicks on, plus the
    // coordination-site and terminus markers.
    if (auto *view = qobject_cast<MoleculeView *>(o)) {
        hasCollection = true;
        const auto &doc = view->documentRef();
        const auto &atoms = doc.atoms();
        out["rows"] = int(atoms.size());
        for (int i = offset; i < std::min(int(atoms.size()), offset + std::min(limit, 1000)); ++i) {
            const auto p = view->atomScreenPosition(atoms[i].id);
            if (!appendPage(items,
                            QJsonObject{{"row", i},
                                        {"id", doc.externalId(atoms[i].id)},
                                        {"label", atoms[i].element + QString::number(i + 1)},
                                        {"x", std::round(p.x() * 10) / 10},
                                        {"y", std::round(p.y() * 10) / 10},
                                        {"visible", view->rect().contains(p.toPoint()) &&
                                                        !view->hiddenAtoms().contains(atoms[i].id)}},
                            bytes))
                break;
        }
        QJsonArray markers;
        qsizetype markerBytes = 0;
        const auto allMarkers = view->markerList();
        for (const auto &m : allMarkers) {
            if (!appendPage(markers,
                            QJsonObject{{"x", std::round(m.point.x() * 10) / 10},
                                        {"y", std::round(m.point.y() * 10) / 10},
                                        {m.site >= 0 ? "center" : "residue",
                                         m.site >= 0 ? doc.externalId(m.center) : doc.externalId(m.residue)},
                                        {m.site >= 0 ? "site" : "terminus",
                                         m.site >= 0 ? QJsonValue(m.site + 1) : QJsonValue(m.n ? "N" : "C")}},
                            markerBytes))
                break;
        }
        out["markers"] = markers;
        out["markersTotal"] = int(allMarkers.size());
    }
    out["items"] = items;
    out["offset"] = offset;
    out["nextOffset"] = hasCollection ? offset + items.size() : textNext;
    return out;
}

QJsonObject captureScreenshotResponse(McpWidgetRegistry &registry, QWidget &window, const QJsonObject &args) {
    auto *w = qobject_cast<QWidget *>(registry.resolve(window, args["target"].toString("mainWindow"), false));
    if (!w || !w->isVisible())
        fail("Screenshot target must be a visible MolForma widget.");
    auto pixmap = w->grab();
    const int max = args["maxWidth"].toInt(1600);
    if (pixmap.width() > max || pixmap.height() > 4096)
        pixmap = pixmap.scaled(max, 4096, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    if (!pixmap.save(&buffer, "PNG") || bytes.size() > 8 * 1024 * 1024)
        fail("Screenshot is empty or exceeds 8 MiB.");
    if (args.contains("path"))
        writeGuiOutput(args["path"].toString(), bytes, args["overwrite"].toBool());
    return {{"width", pixmap.width()},
            {"height", pixmap.height()},
            {"path", args["path"]},
            {"_mcpImage", QJsonObject{{"type", "image"},
                                      {"mimeType", "image/png"},
                                      {"data", QString::fromLatin1(bytes.toBase64())}}}};
}

QJsonObject getUiOutputSchema() {
    return object({{"items", type("array")},
                   {"total", type("integer")},
                   {"offset", type("integer")},
                   {"nextOffset", type("integer")},
                   {"activeModal", type("string")},
                   {"activePopup", type("string")}},
                  {"items", "total", "offset", "nextOffset", "activeModal", "activePopup"});
}

QJsonObject getUiItemOutputSchema() {
    return object({{"target", type("string")},
                   {"objectName", type("string")},
                   {"class", type("string")},
                   {"text", type("string")},
                   {"textLength", type("integer")},
                   {"items", type("array")},
                   {"offset", type("integer")},
                   {"nextOffset", type("integer")}},
                  {"target", "class", "text", "textLength", "items", "offset", "nextOffset"});
}

QJsonObject captureScreenshotOutputSchema() {
    return object({{"width", type("integer")}, {"height", type("integer")}}, {"width", "height"});
}
} // namespace mf
