// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "mcp/policy.h"
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QModelIndex>
#include <QObject>
#include <QSet>
#include <QStringList>
class QAbstractItemView;
class QWidget;
namespace mf {
// Bidirectional O(1) registry of opaque UI handles with QObject::destroyed tombstones
// so destroyed targets remain distinguished from unknown handles without O(N) scans.
class McpWidgetRegistry : public QObject {
    Q_OBJECT
  public:
    explicit McpWidgetRegistry(QObject *parent = nullptr) : QObject(parent) {}
    QString handle(QObject *object);
    QList<QObject *> discover(QWidget &window, bool hidden) const;
    // When allowProtectedReason is false (introspection/screenshots), mcpProtected subtrees are
    // completely invisible; when true (ui_* mutations), targeting one fails with the protected reason.
    QObject *resolve(QWidget &window, const QString &target, bool allowProtectedReason = false) const;

  private:
    QHash<QString, QObject *> byHandle;
    QHash<const QObject *, QString> byObject;
    QSet<QString> destroyedHandles;
    QStringList destroyedOrder;
    quint64 nextHandle = 0;
};

QString mcpObjectText(QObject *object);
QModelIndex mcpModelParent(QAbstractItemView *view, const QJsonObject &args);
QJsonObject describeUiObject(McpWidgetRegistry &registry, QObject *object, const McpPolicy &policy);
QJsonObject getUiResponse(McpWidgetRegistry &registry, QWidget &window, const QJsonObject &args,
                          const McpPolicy &policy);
QJsonObject getUiItemResponse(McpWidgetRegistry &registry, QWidget &window, const QJsonObject &args,
                              const McpPolicy &policy);
QJsonObject captureScreenshotResponse(McpWidgetRegistry &registry, QWidget &window, const QJsonObject &args);

QJsonObject getUiOutputSchema();
QJsonObject getUiItemOutputSchema();
QJsonObject captureScreenshotOutputSchema();
} // namespace mf
