// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/mcp_ui_driver.h"
#include "foundation/error.h"
#include "nwchem/nwchem_execution.h"
#include "ui/mcp_ui_guard.h"
#include "ui/mcp_ui_introspection.h"
#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDir>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QGroupBox>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPersistentModelIndex>
#include <QPlainTextEdit>
#include <QPointer>
#include <QShortcut>
#include <QSpinBox>
#include <QTabWidget>
#include <QTextEdit>
#include <QTreeView>
#include <QValidator>
#include <QVector>
#include <QWheelEvent>
#include <cmath>
#include <type_traits>

namespace mf {
namespace {
int checkIndex(int n, int size) {
    if (n < 0 || n >= size)
        fail("Index is outside the available range (indices are zero-based).");
    return n;
}

Qt::KeyboardModifiers parseModifiers(const QJsonObject &args) {
    Qt::KeyboardModifiers result;
    for (const auto &v : args["modifiers"].toArray()) {
        const auto name = v.toString();
        if (name == "shift")
            result |= Qt::ShiftModifier;
        if (name == "ctrl")
            result |= Qt::ControlModifier;
        if (name == "alt")
            result |= Qt::AltModifier;
        if (name == "meta")
            result |= Qt::MetaModifier;
    }
    return result;
}
} // namespace

bool executeUiAction(QWidget &window, QObject *object, const QString &name, const QJsonObject &args,
                     const McpPolicy &policy) {
    auto *widget = qobject_cast<QWidget *>(object);
    if (name == "ui_activate") {
        if (auto *b = qobject_cast<QAbstractButton *>(object))
            b->click();
        else if (auto *a = qobject_cast<QAction *>(object)) {
            if (!a->isEnabled() || a->isSeparator())
                fail("This action is disabled.");
            QMenu *visibleMenu = nullptr;
            for (auto *owner : a->associatedObjects())
                if (auto *menu = qobject_cast<QMenu *>(owner);
                    menu && menu->isVisible() && belongsTo(menu, &window) && !isProtectedObject(menu))
                    visibleMenu = menu;
            if (visibleMenu) {
                // Native activation closes a popup/exec() loop as well as triggering its action.
                visibleMenu->setActiveAction(a);
                QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                QApplication::sendEvent(visibleMenu, &enter);
            } else if (a->menu())
                a->menu()->popup(window.mapToGlobal(QPoint(20, 60)));
            else
                a->trigger();
        } else if (auto *s = qobject_cast<QShortcut *>(object)) {
            auto *parent = qobject_cast<QWidget *>(s->parent());
            if (!s->isEnabled() || (parent && !parent->isEnabled()))
                fail("This shortcut is disabled.");
            QMetaObject::invokeMethod(s, "activated", Qt::DirectConnection);
        } else
            fail("Target is not a button or action.");
        return true;
    }
    if (name == "ui_set_value") {
        QPointer<QObject> guard(object);
        const auto value = args["value"];
        const auto numeric = [&](double lo, double hi, bool integral = false) {
            if (!value.isDouble() || !std::isfinite(value.toDouble()) || value.toDouble() < lo ||
                value.toDouble() > hi || (integral && std::floor(value.toDouble()) != value.toDouble()))
                fail("Numeric value is outside the control's range/type.");
            return value.toDouble();
        };
        if (auto *s = qobject_cast<QDoubleSpinBox *>(object))
            s->setValue(numeric(s->minimum(), s->maximum()));
        else if (auto *s = qobject_cast<QSpinBox *>(object))
            s->setValue(int(numeric(s->minimum(), s->maximum(), true)));
        else if (auto *s = qobject_cast<QAbstractSlider *>(object))
            s->setValue(int(numeric(s->minimum(), s->maximum(), true)));
        else if (auto *l = qobject_cast<QLineEdit *>(object)) {
            if (l->isReadOnly() || !value.isString())
                fail("Target requires editable text.");
            if (value.toString().size() > l->maxLength())
                fail("Text exceeds the control's maximum length.");
            if (l->validator()) {
                auto text = value.toString();
                int pos = int(text.size());
                if (l->validator()->validate(text, pos) != QValidator::Acceptable)
                    fail("Text rejected by the control's validator.");
            }
            l->setText(value.toString());
            if (!guard)
                return true;
            l->setModified(true); // As typed: fields that apply only changed text see the edit.
            if (args["commit"].toBool(true))
                QMetaObject::invokeMethod(l, "editingFinished", Qt::DirectConnection);
        } else if (auto *e = qobject_cast<QPlainTextEdit *>(object)) {
            if (e->isReadOnly() || !value.isString())
                fail("Target requires editable text.");
            e->setPlainText(value.toString());
        } else if (auto *e = qobject_cast<QTextEdit *>(object)) {
            if (e->isReadOnly() || !value.isString())
                fail("Target requires editable text.");
            e->setPlainText(value.toString());
        } else if (auto *b = qobject_cast<QAbstractButton *>(object)) {
            if (!b->isCheckable() || !value.isBool())
                fail("Target requires a checkable boolean.");
            if (b->isChecked() != value.toBool())
                b->click();
        } else if (auto *g = qobject_cast<QGroupBox *>(object)) {
            if (!g->isCheckable() || !value.isBool())
                fail("Target requires a checkable boolean.");
            g->setChecked(value.toBool());
        } else if (auto *a = qobject_cast<QAction *>(object)) {
            if (!a->isEnabled() || !a->isCheckable() || !value.isBool())
                fail("Target requires an enabled checkable action.");
            if (a->isChecked() != value.toBool())
                a->trigger();
        } else
            fail("Unsupported value control; use ui_select or ui_edit_cell.");
        if (guard && qobject_cast<QAbstractSpinBox *>(guard.data()) && args["commit"].toBool(true))
            QMetaObject::invokeMethod(guard, "editingFinished", Qt::DirectConnection);
        return true;
    }
    if (name == "ui_select") {
        QPointer<QObject> guard(object);
        const int n = args["index"].toInt(-1);
        if (auto *c = qobject_cast<QComboBox *>(object)) {
            checkIndex(n, c->count());
            if (c->model() &&
                !(c->model()->flags(c->model()->index(n, c->modelColumn(), c->rootModelIndex())) &
                  Qt::ItemIsEnabled))
                fail("This choice is disabled.");
            c->setCurrentIndex(n);
            if (guard)
                QMetaObject::invokeMethod(c, "activated", Qt::DirectConnection, Q_ARG(int, n));
        } else if (auto *t = qobject_cast<QTabWidget *>(object)) {
            checkIndex(n, t->count());
            if (!t->isTabEnabled(n))
                fail("This tab is disabled.");
            t->setCurrentIndex(n);
        } else if (auto *v = qobject_cast<QAbstractItemView *>(object); v && v->model()) {
            if (!v->selectionModel())
                fail("Target view has no selection model.");
            const auto parent = mcpModelParent(v, args);
            auto rows = args["rows"].toArray();
            if (rows.isEmpty() && n >= 0)
                rows.append(n);
            const int col = checkIndex(args["column"].toInt(), v->model()->columnCount(parent));
            QVector<QPersistentModelIndex> indices;
            indices.reserve(rows.size());
            for (const auto &row : rows) {
                const auto i =
                    v->model()->index(checkIndex(row.toInt(), v->model()->rowCount(parent)), col, parent);
                if (!(i.flags() & Qt::ItemIsEnabled) || !(i.flags() & Qt::ItemIsSelectable))
                    fail("This item cannot be selected.");
                indices.append(QPersistentModelIndex(i));
            }
            if (indices.size() > 1 && v->selectionMode() == QAbstractItemView::SingleSelection)
                fail("This view only supports one selection.");
            v->selectionModel()->clearSelection();
            for (const auto &p : indices) {
                if (!guard || !v->selectionModel())
                    break;
                if (!p.isValid())
                    continue;
                QItemSelectionModel::SelectionFlags flags = QItemSelectionModel::Select;
                if (v->selectionBehavior() == QAbstractItemView::SelectRows)
                    flags |= QItemSelectionModel::Rows;
                v->selectionModel()->select(p, flags);
                if (!guard || !v->selectionModel() || !p.isValid())
                    continue;
                v->selectionModel()->setCurrentIndex(p, QItemSelectionModel::NoUpdate);
                if (!guard || !p.isValid())
                    continue;
                v->scrollTo(p);
                if (auto *tree = qobject_cast<QTreeView *>(v);
                    guard && tree && p.isValid() && args.contains("expand"))
                    tree->setExpanded(p, args["expand"].toBool());
            }
        } else
            fail("Target is not a selectable control.");
        return true;
    }
    if (name == "ui_edit_cell") {
        auto *v = qobject_cast<QAbstractItemView *>(object);
        if (!v || !v->model())
            fail("Target has no item model.");
        const auto parent = mcpModelParent(v, args);
        auto *m = v->model();
        const auto i = m->index(checkIndex(args["row"].toInt(), m->rowCount(parent)),
                                checkIndex(args["column"].toInt(), m->columnCount(parent)), parent);
        const auto value = args["value"];
        const int role = value.isBool() ? Qt::CheckStateRole : Qt::EditRole;
        if (!(i.flags() & Qt::ItemIsEnabled) ||
            !(i.flags() & (value.isBool() ? Qt::ItemIsUserCheckable : Qt::ItemIsEditable)))
            fail("This cell is not editable.");
        if (!m->setData(i,
                        value.isBool() ? QVariant(value.toBool() ? Qt::Checked : Qt::Unchecked)
                                       : value.toVariant(),
                        role))
            fail("Cell edit was rejected.");
        return true;
    }
    if (name == "ui_file_dialog") {
        auto *d = qobject_cast<QFileDialog *>(object);
        if (!d)
            fail("Target is not a file dialog.");
        if (!args["accept"].toBool()) {
            d->reject();
            return true;
        }
        if (args.contains("filter")) {
            if (!d->nameFilters().contains(args["filter"].toString()))
                fail("Unknown file filter.");
            d->selectNameFilter(args["filter"].toString());
        }
        if (args.contains("path")) {
            const QString resolved = absolutePath(args["path"].toString(), QDir::currentPath());
            if (policy.restricted())
                policy.checkPath(resolved);
            const QFileInfo file(resolved);
            d->setDirectory(file.absolutePath());
            d->selectFile(file.absoluteFilePath());
            // The visible QFileSystemModel may still be fetching the new directory.
            // Fill the native Qt filename field too, just as a typed absolute path.
            if (auto *filename = d->findChild<QLineEdit *>("fileNameEdit"))
                filename->setText(file.absoluteFilePath());
        }
        if (policy.restricted()) {
            auto files = d->selectedFiles();
            if (files.isEmpty())
                files << d->directory().absolutePath();
            for (const auto &file : files)
                policy.checkPath(file);
        }
        QMetaObject::invokeMethod(d, "accept", Qt::DirectConnection);
        return true;
    }
    if (name == "ui_input") {
        if (!widget || !widget->isVisible())
            fail("Input target must be a visible widget.");
        const auto action = args["action"].toString();
        auto mods = parseModifiers(args);
        QPointer<QWidget> receiver(widget);
        const double x = args["x"].toDouble(widget->width() / 2.);
        const double y = args["y"].toDouble(widget->height() / 2.);
        if (!std::isfinite(x) || !std::isfinite(y))
            fail("Input coordinates must be finite numbers.");
        QPointF pos(x, y);
        if (!widget->rect().contains(pos.toPoint()))
            fail("Input position is outside this widget.");
        const auto button = args["button"] == "right"    ? Qt::RightButton
                            : args["button"] == "middle" ? Qt::MiddleButton
                                                         : Qt::LeftButton;
        const auto mouse = [&](QEvent::Type kind, QPointF point, Qt::MouseButtons buttons) {
            if (!receiver)
                return;
            QMouseEvent event(kind, point, receiver->mapToGlobal(point.toPoint()),
                              kind == QEvent::MouseMove ? Qt::NoButton : button, buttons, mods);
            QApplication::sendEvent(receiver, &event);
        };
        if (action == "key") {
            widget->setFocus();
            if (!receiver)
                return true;
            int key = 0;
            if (args.contains("key")) {
                const auto seq = QKeySequence::fromString(args["key"].toString(), QKeySequence::PortableText);
                if (seq.count() != 1 || seq[0].key() == Qt::Key_unknown)
                    fail("Expected one portable key combination.");
                key = seq[0].key();
                mods |= seq[0].keyboardModifiers();
            }
            if (!key && args["text"].toString().isEmpty())
                fail("Specify key or text.");
            QKeyEvent press(QEvent::KeyPress, key, mods, args["text"].toString()),
                release(QEvent::KeyRelease, key, mods, args["text"].toString());
            QApplication::sendEvent(receiver, &press);
            if (receiver)
                QApplication::sendEvent(receiver, &release);
        } else if (action == "wheel") {
            QWheelEvent event(pos, widget->mapToGlobal(pos.toPoint()), {}, QPoint(0, args["delta"].toInt()),
                              Qt::NoButton, mods, Qt::NoScrollPhase, false);
            QApplication::sendEvent(receiver, &event);
        } else if (action == "context") {
            QContextMenuEvent event(QContextMenuEvent::Mouse, pos.toPoint(),
                                    widget->mapToGlobal(pos.toPoint()), mods);
            QApplication::sendEvent(receiver, &event);
        } else if (action == "drop_template") {
            if (args["templateId"].toString().isEmpty())
                fail("Specify templateId.");
            QMimeData mime;
            mime.setData("application/x-molforma-template", args["templateId"].toString().toUtf8());
            // Older Qt6 versions only accept integer positions for drag-enter events.
            using DragPosition = std::conditional_t<
                std::is_constructible_v<QDragEnterEvent, QPointF, Qt::DropActions, const QMimeData *,
                                        Qt::MouseButtons, Qt::KeyboardModifiers>,
                QPointF, QPoint>;
            QDragEnterEvent enter(DragPosition(pos.toPoint()), Qt::CopyAction, &mime, button, mods);
            QApplication::sendEvent(receiver, &enter);
            QDropEvent drop(pos, Qt::CopyAction, &mime, button, mods);
            if (receiver)
                QApplication::sendEvent(receiver, &drop);
        } else {
            const double endX = args["endX"].toDouble(pos.x());
            const double endY = args["endY"].toDouble(pos.y());
            if (!std::isfinite(endX) || !std::isfinite(endY))
                fail("Drag coordinates must be finite numbers.");
            const QPointF end(endX, endY);
            if (action == "drag" && !widget->rect().contains(end.toPoint()))
                fail("Drag endpoint is outside this widget.");
            mouse(QEvent::MouseButtonPress, pos, button);
            if (action == "drag") {
                for (int i = 1; i <= 8; ++i)
                    mouse(QEvent::MouseMove, pos + (end - pos) * (i / 8.), button);
                pos = end;
            }
            mouse(QEvent::MouseButtonRelease, pos, Qt::NoButton);
            if (action == "double_click") {
                mouse(QEvent::MouseButtonDblClick, pos, button);
                mouse(QEvent::MouseButtonRelease, pos, Qt::NoButton);
            }
        }
        return true;
    }
    return false;
}
} // namespace mf
