// SPDX-License-Identifier: GPL-2.0-or-later
#include "io/mmcif.h"
#include "editing/peptide.h"
#include "foundation/i18n.h"
#include <QHash>
#include <cctype>
#include <cstring>
#include <optional>
#include <string_view>
#include <unordered_map>

namespace mf {
namespace {
struct Token {
    QByteArrayView text; // Into the file's text, without quotes.
    bool quoted = false; // Quoted strings and text fields are values whatever they spell.
    int line = 0;
};
// The tokens of a CIF 1.1 file: tags, values and the reserved words (data_, loop_ ...).
class Tokens {
  public:
    explicit Tokens(const QByteArray &text) : begin(text.constData()), p(begin), end(begin + text.size()) {}
    bool next(Token &token) {
        for (; p < end; ++p) {
            if (*p == '#')
                while (p + 1 < end && p[1] != '\n')
                    ++p;
            else if (*p == '\n')
                ++line;
            else if (!space(*p))
                break;
        }
        if (p == end)
            return false;
        token = {{}, false, line};
        const char *start = p;
        if (*p == ';' && (p == begin || p[-1] == '\n')) {
            // A text field runs to the next line that starts with a semicolon.
            do {
                p = static_cast<const char *>(std::memchr(p, '\n', end - p));
                if (!p)
                    fail(tr("CIFの%1行目から始まるテキストが閉じていません。").arg(token.line));
                ++line;
            } while (++p == end || *p != ';');
            token.text = QByteArrayView(start + 1, p - 1 - (start + 1));
            token.quoted = true;
            ++p;
            return true;
        }
        if (*p == '\'' || *p == '"') {
            // The closing quote is the one followed by white space: 'O5'' reads O5'.
            const char quote = *p++;
            while (!(p < end && *p == quote && (p + 1 == end || space(p[1])))) {
                if (p == end || *p == '\n')
                    fail(tr("CIFの%1行目の引用符が閉じていません。").arg(token.line));
                ++p;
            }
            token.text = QByteArrayView(start + 1, p - (start + 1));
            token.quoted = true;
            ++p;
            return true;
        }
        while (p < end && !space(*p))
            ++p;
        token.text = QByteArrayView(start, p - start);
        return true;
    }

  private:
    static bool space(char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    }
    const char *begin, *p, *end;
    int line = 1;
};
QByteArray lower(QByteArrayView text) {
    return text.toByteArray().toLower();
}
bool isTag(const Token &t) {
    return !t.quoted && t.text.startsWith('_');
}
// Asked of every value of a table, so without copying it, and most values pass on their first letter.
bool reserved(const Token &t) {
    if (t.quoted || t.text.size() < 5 || !QByteArrayView("dlsgDLSG").contains(t.text.front()))
        return false;
    for (const QByteArrayView prefix : {"data_", "save_"})
        if (t.text.size() >= prefix.size() &&
            t.text.first(prefix.size()).compare(prefix, Qt::CaseInsensitive) == 0)
            return true;
    for (const QByteArrayView exact : {"loop_", "global_", "stop_"})
        if (t.text.compare(exact, Qt::CaseInsensitive) == 0)
            return true;
    return false;
}
// The unquoted . (inapplicable) and ? (unknown) are no value.
QByteArrayView value(const Token &t) {
    return !t.quoted && t.text.size() == 1 && (t.text.front() == '.' || t.text.front() == '?')
               ? QByteArrayView()
               : t.text;
}
// The first data block of a CIF file (the whole entry in PDB files), read once: its items and tables go
// to the reader, which has
//   void block(QByteArrayView name)                     the block's name, after data_;
//   void item(const QByteArray &tag, QByteArrayView value, int line)   a tag (in lower case) and its value;
//   bool table(const QList<QByteArray> &tags)           whether it reads the rows of a loop_ with these tags;
//   void row(const QVector<QByteArrayView> &values, int line)          a row of the table it reads.
template <class Reader> void readBlock(const QByteArray &text, Reader &reader) {
    Tokens tokens(text);
    Token token;
    bool started = false, more = tokens.next(token);
    while (more) {
        if (isTag(token)) {
            const auto tag = lower(token.text);
            const int line = token.line;
            if (!(more = tokens.next(token)) || isTag(token) || reserved(token))
                fail(tr("CIFの%1行目の %2 に値がありません。").arg(line).arg(QString::fromUtf8(tag)));
            reader.item(tag, value(token), line);
            more = tokens.next(token);
        } else if (!reserved(token)) {
            fail(tr("CIFの%1行目の値に項目名がありません。").arg(token.line));
        } else if (token.text.compare("loop_", Qt::CaseInsensitive) == 0) {
            const int line = token.line;
            QList<QByteArray> tags;
            while ((more = tokens.next(token)) && isTag(token))
                tags << lower(token.text);
            if (tags.isEmpty())
                fail(tr("CIFの%1行目の loop_ に項目名がありません。").arg(line));
            const bool read = reader.table(tags);
            QVector<QByteArrayView> row;
            int rowLine = 0;
            qsizetype count = 0;
            for (; more && !isTag(token) && !reserved(token); more = tokens.next(token), ++count)
                if (read) {
                    rowLine = row.isEmpty() ? token.line : rowLine;
                    row << value(token);
                    if (row.size() < tags.size())
                        continue;
                    reader.row(row, rowLine);
                    row.clear();
                }
            if (count % tags.size())
                fail(tr("CIFの%1行目の loop_ の値の数が項目の数と合いません。").arg(line));
        } else {
            if (lower(token.text).startsWith("data_")) {
                if (started)
                    break;
                started = true;
                reader.block(token.text.sliced(5));
            }
            more = tokens.next(token);
        }
    }
}
// The columns of the _atom_site table; -1 where one is missing.
struct Columns {
    explicit Columns(const QList<QByteArray> &tags) {
        const auto find = [&](const char *name) {
            return int(tags.indexOf(QByteArray("_atom_site.") + name));
        };
        element = find("type_symbol");
        authName = find("auth_atom_id");
        labelName = find("label_atom_id");
        authResidue = find("auth_comp_id");
        labelResidue = find("label_comp_id");
        authChain = find("auth_asym_id");
        labelChain = find("label_asym_id");
        authNumber = find("auth_seq_id");
        labelNumber = find("label_seq_id");
        insertion = find("pdbx_pdb_ins_code");
        altloc = find("label_alt_id");
        x = find("cartn_x");
        y = find("cartn_y");
        z = find("cartn_z");
        occupancy = find("occupancy");
        charge = find("pdbx_formal_charge");
        model = find("pdbx_pdb_model_num");
        group = find("group_pdb");
        entity = find("label_entity_id");
        QStringList missing;
        for (const auto &[column, name] : {std::pair{x, "Cartn_x"},
                                           {y, "Cartn_y"},
                                           {z, "Cartn_z"},
                                           {element, "type_symbol"},
                                           {std::max(authName, labelName), "label_atom_id"}})
            if (column < 0)
                missing << QString("_atom_site.%1").arg(name);
        if (!missing.isEmpty())
            fail(tr("mmCIFの原子の表に %1 がありません。").arg(missing.join(", ")));
    }
    int element, authName, labelName, authResidue, labelResidue, authChain, labelChain, authNumber,
        labelNumber, insertion, altloc, x, y, z, occupancy, charge, model, group, entity;
};
// The texts of the atoms, one copy of each: an entry names the same atoms, residues and chains again and
// again (2.4 million atoms of a few hundred names in 3J3Q), and their copies would cost more than the rest of
// the reading. The views point into the file's text, which outlives the reading.
class Texts {
  public:
    QString operator()(QByteArrayView text) {
        if (text.isEmpty())
            return {};
        auto &copy = texts[std::string_view(text.data(), size_t(text.size()))];
        if (copy.isNull())
            copy = QString::fromUtf8(text);
        return copy;
    }
    // The element of a type symbol: its letters, the first in upper case (a charge may follow, as in O1-).
    QString element(QByteArrayView text) {
        auto &symbol = elements[std::string_view(text.data(), size_t(text.size()))];
        if (symbol.isNull()) {
            symbol = QString(""); // Not null: known.
            for (char ch : text) {
                if (!std::isalpha(static_cast<unsigned char>(ch)))
                    break;
                symbol += symbol.isEmpty() ? QChar(ch).toUpper() : QChar(ch).toLower();
            }
        }
        return symbol;
    }

  private:
    std::unordered_map<std::string_view, QString> texts, elements;
};
MmcifAtom atom(const Columns &c, const QVector<QByteArrayView> &row, int line, Texts &texts) {
    const auto at = [&](int column) { return column < 0 ? QByteArrayView() : row[column]; };
    const auto either = [&](int author, int label) {
        const auto v = at(author);
        return texts(v.isEmpty() ? at(label) : v);
    };
    const auto number = [&](int column, const char *name, double missing) {
        const auto v = at(column);
        if (v.isEmpty())
            return missing;
        bool ok;
        const double n = v.toDouble(&ok);
        if (!ok)
            fail(tr("mmCIFの%1行目の %2 が数値ではありません: %3")
                     .arg(line)
                     .arg(QString("_atom_site.%1").arg(name), QString::fromUtf8(v)));
        return n;
    };
    MmcifAtom a;
    a.element = texts.element(at(c.element));
    a.name = either(c.authName, c.labelName);
    a.residue = either(c.authResidue, c.labelResidue);
    a.chain = either(c.authChain, c.labelChain);
    const bool author = !at(c.authNumber).isEmpty();
    a.number = int(number(author ? c.authNumber : c.labelNumber, author ? "auth_seq_id" : "label_seq_id", 0));
    a.insertion = texts(at(c.insertion));
    a.altloc = texts(at(c.altloc));
    for (int column : {c.x, c.y, c.z})
        if (at(column).isEmpty())
            fail(tr("mmCIFの%1行目の原子に座標がありません。").arg(line));
    a.position = Vec(number(c.x, "Cartn_x", 0), number(c.y, "Cartn_y", 0), number(c.z, "Cartn_z", 0));
    a.occupancy = number(c.occupancy, "occupancy", 1);
    a.charge = int(number(c.charge, "pdbx_formal_charge", 0));
    a.model = int(number(c.model, "pdbx_PDB_model_num", 1));
    a.hetatm = at(c.group) == "HETATM";
    a.entity = texts(at(c.entity));
    return a;
}
// An entity of the _entity table, by the names of its columns.
struct Entity {
    QString id, type, description;
    explicit Entity(const QHash<QByteArray, QString> &values)
        : id(values.value("_entity.id")), type(values.value("_entity.type")),
          description(values.value("_entity.pdbx_description")) {}
};
std::optional<SecondaryStructureSpan> secondarySpan(const QHash<QByteArray, QString> &values,
                                                    const QByteArray &prefix, SecondaryStructure kind) {
    const auto either = [&](const char *author, const char *label) {
        const auto v = values.value(prefix + author);
        return v.isEmpty() ? values.value(prefix + label) : v;
    };
    if (kind == SecondaryStructure::Helix) {
        const auto type = values.value(prefix + "conf_type_id");
        if (!type.startsWith(QLatin1StringView("HELX"), Qt::CaseInsensitive))
            return std::nullopt;
    }
    const QString begChain = either("beg_auth_asym_id", "beg_label_asym_id");
    const QString endChain = either("end_auth_asym_id", "end_label_asym_id");
    if (begChain != endChain)
        return std::nullopt;
    bool okBeg = false, okEnd = false;
    const int begNum = either("beg_auth_seq_id", "beg_label_seq_id").toInt(&okBeg);
    const int endNum = either("end_auth_seq_id", "end_label_seq_id").toInt(&okEnd);
    if (!okBeg || !okEnd)
        return std::nullopt;
    return SecondaryStructureSpan{kind,   begChain,
                                  begNum, values.value(prefix + "pdbx_beg_pdb_ins_code"),
                                  endNum, values.value(prefix + "pdbx_end_pdb_ins_code")};
}
// The _atom_site, _entity, _struct_conf and _struct_sheet_range tables of an entry; the other tables are
// passed over without their values.
struct MmcifReader {
    enum class TableKind { None, AtomSite, Entity, StructConf, StructSheetRange };
    QVector<MmcifAtom> atoms;
    QList<QByteArray> itemTags; // _atom_site items outside a loop: a table of one atom.
    QVector<QByteArrayView> itemValues;
    int itemLine = 0;
    QVector<Entity> entities;
    QHash<QByteArray, QString> entityItems; // _entity items outside a loop: a table of one entity.
    QVector<SecondaryStructureSpan> secondaryStructures;
    QHash<QByteArray, QString> confItems, sheetItems;
    std::optional<Columns> columns; // Of the table being read, when it is _atom_site.
    TableKind tableKind = TableKind::None;
    QList<QByteArray> tags;
    Texts texts;
    void block(QByteArrayView) {}
    void item(const QByteArray &tag, QByteArrayView value, int line) {
        if (tag.startsWith("_atom_site.")) {
            itemLine = itemLine ? itemLine : line;
            itemTags << tag;
            itemValues << value;
        } else if (tag.startsWith("_entity."))
            entityItems[tag] = QString::fromUtf8(value);
        else if (tag.startsWith("_struct_conf."))
            confItems[tag] = QString::fromUtf8(value);
        else if (tag.startsWith("_struct_sheet_range."))
            sheetItems[tag] = QString::fromUtf8(value);
    }
    bool table(const QList<QByteArray> &names) {
        columns.reset();
        tags = names;
        tableKind = TableKind::None;
        if (names.first().startsWith("_atom_site.")) {
            columns.emplace(names);
            tableKind = TableKind::AtomSite;
        } else if (names.first().startsWith("_entity."))
            tableKind = TableKind::Entity;
        else if (names.first().startsWith("_struct_conf."))
            tableKind = TableKind::StructConf;
        else if (names.first().startsWith("_struct_sheet_range."))
            tableKind = TableKind::StructSheetRange;
        return tableKind != TableKind::None;
    }
    void row(const QVector<QByteArrayView> &values, int line) {
        if (tableKind == TableKind::AtomSite && columns) {
            atoms << atom(*columns, values, line, texts);
            return;
        }
        QHash<QByteArray, QString> named;
        for (int i = 0; i < tags.size(); ++i)
            named[tags[i]] = QString::fromUtf8(values[i]);
        if (tableKind == TableKind::Entity)
            entities << Entity(named);
        else if (tableKind == TableKind::StructConf) {
            if (auto span = secondarySpan(named, "_struct_conf.", SecondaryStructure::Helix))
                secondaryStructures << *span;
        } else if (tableKind == TableKind::StructSheetRange) {
            if (auto span = secondarySpan(named, "_struct_sheet_range.", SecondaryStructure::Sheet))
                secondaryStructures << *span;
        }
    }
};
} // namespace
MmcifEntry readMmcif(const QByteArray &text) {
    MmcifReader reader;
    readBlock(text, reader);
    auto &atoms = reader.atoms;
    if (!reader.itemTags.isEmpty())
        atoms << atom(Columns(reader.itemTags), reader.itemValues, reader.itemLine, reader.texts);
    if (atoms.isEmpty())
        fail(tr("mmCIFに原子の表（_atom_site）がありません。"));
    if (!reader.entityItems.isEmpty())
        reader.entities << Entity(reader.entityItems);
    if (!reader.confItems.isEmpty())
        if (auto span = secondarySpan(reader.confItems, "_struct_conf.", SecondaryStructure::Helix))
            reader.secondaryStructures << *span;
    if (!reader.sheetItems.isEmpty())
        if (auto span = secondarySpan(reader.sheetItems, "_struct_sheet_range.", SecondaryStructure::Sheet))
            reader.secondaryStructures << *span;
    MmcifEntry entry;
    QHash<QString, QString> types;
    for (const auto &e : std::as_const(reader.entities)) {
        types[e.id] = e.type;
        entry.descriptions[e.id] = e.description;
    }
    for (auto &a : atoms) {
        const auto type = types.value(a.entity);
        if (type == "polymer")
            a.kind = ResidueKind::Polymer;
        else if (type == "water" || (type.isEmpty() && waterResidue(a.residue)))
            a.kind = ResidueKind::Water;
        else if (!type.isEmpty() || a.hetatm) // non-polymer, branched (sugars), macrolide
            a.kind = ResidueKind::Ligand;
    }
    entry.atoms = std::move(atoms);
    entry.secondaryStructures = std::move(reader.secondaryStructures);
    return entry;
}
QStringList CifBlock::column(const QByteArray &tag) const {
    if (const auto *t = table(tag)) {
        const int at = int(t->tags.indexOf(tag));
        QStringList values;
        for (const auto &row : t->rows)
            values << row[at];
        return values;
    }
    if (items.contains(tag))
        return {items[tag]};
    return {};
}
const CifBlock::Table *CifBlock::table(const QByteArray &tag) const {
    for (const auto &t : tables)
        if (t.tags.contains(tag))
            return &t;
    return nullptr;
}
CifBlock readCifBlock(const QByteArray &text) {
    struct Reader {
        CifBlock read;
        void block(QByteArrayView name) {
            read.name = QString::fromUtf8(name);
        }
        void item(const QByteArray &tag, QByteArrayView value, int) {
            read.items[tag] = QString::fromUtf8(value);
        }
        bool table(const QList<QByteArray> &tags) {
            read.tables << CifBlock::Table{tags, {}};
            return true;
        }
        void row(const QVector<QByteArrayView> &values, int) {
            QStringList row;
            for (const auto &value : values)
                row << QString::fromUtf8(value);
            read.tables.last().rows << row;
        }
    } reader;
    readBlock(text, reader);
    return reader.read;
}
bool crystalCif(const QByteArray &text) {
    // The tags of small-molecule CIF use underscores where PDBx/mmCIF has a category and a dot.
    return QLatin1StringView(text.constData(), text.size())
        .contains(QLatin1StringView("_atom_site_fract_x"), Qt::CaseInsensitive);
}
MacromoleculeContents mmcifContents(const MmcifEntry &entry) {
    MacromoleculeContents contents;
    QSet<int> models;
    for (const auto &a : entry.atoms) {
        contents.altlocs = contents.altlocs || !a.altloc.isEmpty();
        if (!models.contains(a.model)) {
            models.insert(a.model);
            contents.models << QString::number(a.model);
        }
    }
    const int first = contents.models.first().toInt();
    MacromoleculeCount count(contents);
    // The atoms of a residue follow one another: its key is made once.
    const MmcifAtom *previous = nullptr;
    QString residue;
    for (const auto &a : entry.atoms) {
        if (a.model != first)
            continue;
        if (!previous || a.number != previous->number || a.chain != previous->chain ||
            a.insertion != previous->insertion || a.residue != previous->residue)
            residue = QString("%1\n%2\n%3\n%4").arg(a.chain).arg(a.number).arg(a.insertion, a.residue);
        previous = &a;
        count.add(residue, a.chain, a.residue, a.kind, a.altloc,
                  a.kind == ResidueKind::Polymer ? entry.descriptions.value(a.entity) : QString());
    }
    return contents;
}
QVector<MmcifAtom> selectMmcif(const QVector<MmcifAtom> &atoms, const MacromoleculeSelection &selection) {
    const int model = selection.model;
    const auto residue = [](const MmcifAtom &a) {
        return QString("%1\n%2\n%3").arg(a.chain).arg(a.number).arg(a.insertion);
    };
    // Whether an atom's chain and kind are chosen: asked again only where they change, as the chains of an
    // entry with many (and the selection's list of them) would make it slow.
    const MmcifAtom *last = nullptr;
    bool kept = false;
    const auto keeps = [&](const MmcifAtom &a) {
        if (!last || a.chain != last->chain || a.kind != last->kind)
            kept = selection.keeps(a.chain, a.kind);
        last = &a;
        return kept;
    };
    AltlocChoice locations(selection.altloc);
    int inModel = 0;
    for (const auto &a : atoms)
        if (a.model == model) {
            ++inModel;
            if (!a.altloc.isEmpty() && keeps(a))
                locations.add(residue(a), a.altloc, a.occupancy);
        }
    QVector<MmcifAtom> chosen;
    for (const auto &a : atoms) {
        if (a.model != model || !keeps(a) || (!a.altloc.isEmpty() && !locations.keeps(residue(a), a.altloc)))
            continue;
        chosen << a;
        chosen.last().altloc.clear();
    }
    if (!inModel)
        fail(tr("mmCIFにモデル %1 の原子がありません。").arg(model));
    if (chosen.isEmpty())
        fail(tr("選んだ鎖・成分に原子がありません。"));
    checkMacromoleculeAtoms(chosen.size());
    return chosen;
}
} // namespace mf
