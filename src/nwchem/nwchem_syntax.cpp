// SPDX-License-Identifier: GPL-2.0-or-later
#include "nwchem/nwchem_syntax.h"
#include <QSet>

namespace mf {
namespace {
bool isSpace(QChar c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

QVector<NwchemToken> tokenize(QStringView text) {
    QVector<NwchemToken> out;
    qsizetype i = 0;
    const qsizetype n = text.size();
    while (i < n) {
        while (i < n && isSpace(text[i]))
            ++i;
        if (i >= n)
            break;
        QString token;
        bool quoted = false;
        bool inQuotes = false;
        while (i < n) {
            const QChar c = text[i];
            if (c == '"') {
                quoted = true;
                inQuotes = !inQuotes;
                ++i;
                continue;
            }
            if (!inQuotes && isSpace(c))
                break;
            token += c;
            ++i;
        }
        out.append(NwchemToken{std::move(token), quoted});
    }
    return out;
}

bool isNestedSubBlock(QStringView parent, QStringView child) {
    if (parent == u"geometry")
        return child == u"zmatrix" || child == u"zcoord" || child == u"system";
    if (parent == u"tddft")
        return child == u"grad";
    return false;
}

// Strips '#' comment outside quotes and appends ';' separated statement pieces from one physical line.
struct Segment {
    QString text;
    bool terminatedBySemicolon = false;
};

QVector<Segment> splitLineSegments(QStringView line) {
    QVector<Segment> segments;
    bool inQuotes = false;
    QString current;
    for (qsizetype i = 0; i < line.size(); ++i) {
        const QChar c = line[i];
        if (c == '"')
            inQuotes = !inQuotes;
        if (!inQuotes && c == '#')
            break;
        if (!inQuotes && c == ';') {
            segments.append(Segment{std::move(current), true});
            current.clear();
            continue;
        }
        current += c;
    }
    segments.append(Segment{std::move(current), false});
    return segments;
}

bool hasTrailingContinuation(QStringView text) {
    // Find last non-whitespace character and ensure we are not inside quotes at that point.
    bool inQuotes = false;
    qsizetype lastNonSpace = -1;
    bool lastInQuotes = false;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text[i];
        if (c == '"')
            inQuotes = !inQuotes;
        if (!isSpace(c)) {
            lastNonSpace = i;
            lastInQuotes = inQuotes;
        }
    }
    return lastNonSpace >= 0 && !lastInQuotes && text[lastNonSpace] == '\\';
}

QString stripTrailingBackslash(const QString &text) {
    qsizetype end = text.size();
    while (end > 0 && isSpace(text[end - 1]))
        --end;
    if (end > 0 && text[end - 1] == '\\')
        --end;
    return text.left(end);
}
} // namespace

QString NwchemStatement::keyword() const {
    return tokens.isEmpty() ? QString() : tokens.first().text.toLower();
}

QStringList NwchemStatement::words() const {
    QStringList out;
    out.reserve(tokens.size());
    for (const auto &t : tokens)
        out << t.text;
    return out;
}

QStringList NwchemStatement::lowerWords() const {
    QStringList out;
    out.reserve(tokens.size());
    for (const auto &t : tokens)
        out << t.text.toLower();
    return out;
}

const QStringList &nwchemBlockKeywords() {
    static const QStringList names{"geometry",    "basis",  "ecp",      "so",       "scf",   "dft",
                                   "mp2",         "ccsd",   "tce",      "tddft",    "cosmo", "relativistic",
                                   "driver",      "freq",   "vib",      "property", "esp",   "bsse",
                                   "constraints", "dplot",  "python",   "nwpw",     "qmmm",  "md",
                                   "prepare",     "mepgs",  "stepper",  "hessian",  "bq",    "smd",
                                   "neb",         "string", "fragment", "rt_tddft", "raman"};
    return names;
}

bool isNwchemBlockKeyword(QStringView word) {
    static const QSet<QString> set = [] {
        QSet<QString> s;
        for (const auto &k : nwchemBlockKeywords())
            s.insert(k);
        return s;
    }();
    return set.contains(word.toString().toLower());
}

bool hasIllegalNwchemControlChar(QStringView text) {
    for (const QChar c : text) {
        const ushort u = c.unicode();
        if ((u < 0x20 && u != '\n' && u != '\r' && u != '\t') || u == 0x7f)
            return true;
    }
    return false;
}

QVector<NwchemStatement> parseNwchemStatements(QStringView text) {
    QVector<NwchemStatement> out;
    QString pending;
    int pendingStart = 0;
    bool continuing = false;

    const auto emitStatement = [&](const QString &raw, int startLine, int endLine) {
        const QString trimmed = raw.trimmed();
        if (trimmed.isEmpty())
            return;
        auto toks = tokenize(trimmed);
        if (toks.isEmpty())
            return;
        out.append(NwchemStatement{startLine, endLine, std::move(toks), trimmed});
    };

    int lineNumber = 0;
    qsizetype pos = 0;
    const qsizetype len = text.size();
    while (pos <= len) {
        qsizetype lineEnd = pos;
        while (lineEnd < len && text[lineEnd] != '\n' && text[lineEnd] != '\r')
            ++lineEnd;
        const QStringView physLine = text.sliced(pos, lineEnd - pos);
        const bool atEnd = (lineEnd >= len);
        // Advance past \r\n, \n, or \r.
        if (lineEnd < len && text[lineEnd] == '\r' && lineEnd + 1 < len && text[lineEnd + 1] == '\n')
            pos = lineEnd + 2;
        else
            pos = lineEnd + 1;
        ++lineNumber;

        const auto segments = splitLineSegments(physLine);
        if (continuing && segments.size() == 1 && !segments[0].terminatedBySemicolon &&
            segments[0].text.trimmed().isEmpty()) {
            // Comment-only or blank line mid-continuation: keep continuing.
            if (atEnd)
                break;
            continue;
        }
        for (int s = 0; s < segments.size(); ++s) {
            const auto &seg = segments[s];
            const bool isLast = (s + 1 == segments.size());
            if (seg.terminatedBySemicolon) {
                const QString combined = continuing ? (pending + seg.text) : seg.text;
                const int start = continuing ? pendingStart : lineNumber;
                emitStatement(combined, start, lineNumber);
                pending.clear();
                continuing = false;
                continue;
            }
            if (isLast && hasTrailingContinuation(seg.text)) {
                const QString part = stripTrailingBackslash(seg.text);
                if (!continuing)
                    pendingStart = lineNumber;
                if (!pending.isEmpty() && !pending.endsWith(' '))
                    pending += ' ';
                pending += part.trimmed();
                if (!pending.isEmpty())
                    pending += ' ';
                continuing = true;
            } else {
                const QString combined = continuing ? (pending + seg.text) : seg.text;
                const int start = continuing ? pendingStart : lineNumber;
                emitStatement(combined, start, lineNumber);
                pending.clear();
                continuing = false;
            }
        }
        if (atEnd)
            break;
    }
    if (continuing && !pending.trimmed().isEmpty())
        emitStatement(pending, pendingStart, lineNumber);
    return out;
}

NwchemParsedInput parseNwchemInput(QStringView text) {
    NwchemParsedInput parsed;
    const auto stmts = parseNwchemStatements(text);
    QVector<NwchemBlock> stack;

    for (const auto &stmt : stmts) {
        const QString kw = stmt.keyword();
        if (stack.isEmpty()) {
            if (isNwchemBlockKeyword(kw)) {
                NwchemBlock block;
                block.startLine = stmt.startLine;
                block.endLine = stmt.endLine;
                block.keyword = kw;
                block.header = stmt;
                stack.append(std::move(block));
            } else {
                NwchemParsedInput::Node node;
                node.isBlock = false;
                node.statement = stmt;
                parsed.nodes.append(std::move(node));
            }
            continue;
        }

        if (kw == "end") {
            auto closed = std::move(stack.back());
            stack.pop_back();
            closed.endLine = stmt.endLine;
            if (stack.isEmpty()) {
                NwchemParsedInput::Node node;
                node.isBlock = true;
                node.block = std::move(closed);
                parsed.nodes.append(std::move(node));
            } else {
                stack.back().children.append(std::move(closed));
            }
            continue;
        }

        if (isNestedSubBlock(stack.back().keyword, kw)) {
            NwchemBlock child;
            child.startLine = stmt.startLine;
            child.endLine = stmt.endLine;
            child.keyword = kw;
            child.header = stmt;
            stack.append(std::move(child));
            continue;
        }

        stack.back().body.append(stmt);
        stack.back().endLine = stmt.endLine;
    }

    // Unclosed blocks (e.g., truncated input) still surface in order.
    while (stack.size() > 1) {
        auto child = std::move(stack.back());
        stack.pop_back();
        stack.back().children.append(std::move(child));
    }
    if (!stack.isEmpty()) {
        NwchemParsedInput::Node node;
        node.isBlock = true;
        node.block = std::move(stack.back());
        parsed.nodes.append(std::move(node));
    }
    return parsed;
}
} // namespace mf
