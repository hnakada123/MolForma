// SPDX-License-Identifier: GPL-2.0-or-later
#include "foundation/files.h"
#include "foundation/error.h"
#include "foundation/i18n.h"
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
namespace mf {
QByteArray readFile(const QString &p) {
    QFile f(p);
    if (!f.open(QIODevice::ReadOnly))
        fail(f.errorString());
    const auto bytes = f.readAll();
    if (f.error() != QFile::NoError)
        fail(f.errorString());
    return bytes;
}
QByteArray readFile(const QString &p, qint64 limit) {
    QFile f(p);
    if (!f.open(QIODevice::ReadOnly))
        fail(f.errorString());
    const auto name = QFileInfo(p).fileName();
    const auto tooLarge = [&] {
        fail(limit >= (1LL << 20)
                 ? tr("%1 は %2 MiB を超えるため読み込めません。").arg(name).arg(limit >> 20)
                 : tr("%1 は読込上限（%2 バイト）を超えるため読み込めません。").arg(name).arg(limit));
    };
    if (f.size() > limit)
        tooLarge();
    const auto bytes = f.read(limit + 1);
    if (f.error() != QFile::NoError)
        fail(f.errorString());
    if (bytes.size() > limit)
        tooLarge();
    return bytes;
}
void writeFile(const QString &p, const QByteArray &bytes) {
    QSaveFile f(p);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.commit())
        fail(f.errorString());
}
QJsonObject parseJson(const QByteArray &b) {
    QJsonParseError error;
    auto d = QJsonDocument::fromJson(b, &error);
    if (error.error != QJsonParseError::NoError || !d.isObject())
        fail(tr("JSONを読めません: %1").arg(error.errorString()));
    return d.object();
}
} // namespace mf
