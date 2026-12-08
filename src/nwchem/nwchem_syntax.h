// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QVector>

namespace mf {
struct NwchemToken {
    QString text;
    bool quoted = false;
    bool operator==(const NwchemToken &) const = default;
};

struct NwchemStatement {
    int startLine = 0; // 1-based physical line.
    int endLine = 0;
    QVector<NwchemToken> tokens;
    QString raw;

    QString keyword() const;        // Lowercased tokens[0].text, or empty.
    QStringList words() const;      // Token texts in order.
    QStringList lowerWords() const; // Lowercased token texts in order.
};

struct NwchemBlock {
    int startLine = 0, endLine = 0;
    QString keyword; // Lowercased block keyword.
    NwchemStatement header;
    QVector<NwchemStatement> body;
    QVector<NwchemBlock> children; // Nested sub-blocks (e.g., zmatrix/zcoord/system/grad).
};

struct NwchemParsedInput {
    struct Node {
        bool isBlock = false;
        NwchemStatement statement;
        NwchemBlock block;
    };
    QVector<Node> nodes;
};

// Known top-level NWChem input block keywords (all lowercased).
const QStringList &nwchemBlockKeywords();
bool isNwchemBlockKeyword(QStringView word);

// Returns true if text contains any ASCII control character other than '\r', '\n', '\t'.
bool hasIllegalNwchemControlChar(QStringView text);

// Normalizes CRLF/CR, strips '#' comments outside quotes, joins trailing '\' continuations
// (ignoring comment-only/blank lines inside a continuation), splits ';' outside quotes, and
// tokenizes with NWChem quote concatenation (e.g., sh"ell" -> "shell").
QVector<NwchemStatement> parseNwchemStatements(QStringView text);

// Builds a block..end AST over recognized NWChem block keywords with nested sub-block depth.
NwchemParsedInput parseNwchemInput(QStringView text);
} // namespace mf
