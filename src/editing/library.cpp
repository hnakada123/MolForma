// SPDX-License-Identifier: GPL-2.0-or-later
#include "editing/library.h"
#include "foundation/files.h"
#include "foundation/i18n.h"
#include <algorithm>
#include <cmath>

namespace mf {
namespace {
QJsonObject stripKnown(QJsonObject o, std::initializer_list<const char *> known) {
    for (const auto *key : known)
        o.remove(key);
    return o;
}

int checkedIndex(const QJsonValue &v, int count) {
    if (!v.isDouble() || v.toDouble() != v.toInt() || v.toInt() < 0 || v.toInt() >= count)
        fail(tr("部品の原子参照が不正です。"));
    return v.toInt();
}

TemplateAtom templateAtomFromJson(const QJsonObject &o) {
    TemplateAtom a;
    a.element = o["element"].toString();
    element(a.element);
    a.position = vectorFromJson(o["position"]);
    a.charge = o["formal_charge"].toInt();
    a.radical = o["radical"].toInt();
    a.isotope = o["isotope_mass_number"].toInt();
    a.mass = o["mass_amu"].toDouble();
    a.ghost = o["ghost"].toBool();
    a.fixed = o["fixed"].toBool();
    a.automaticH = o["auto_hydrogen"].toBool();
    a.name = o["name"].toString();
    a.stereo = o["stereo"].toString();
    if (o.contains("chiral_tag"))
        a.chiralTag = o["chiral_tag"].toInt();
    else
        a.chiralTag = o["metadata"].toObject()["chiral_tag"].toInt();
    a.mapNumber = o["map_number"].toInt();
    a.extra = stripKnown(o, {"id", "element", "position", "formal_charge", "radical", "isotope_mass_number",
                             "mass_amu", "ghost", "fixed", "auto_hydrogen", "name", "stereo", "chiral_tag",
                             "map_number"});
    if (a.extra["metadata"].isObject()) {
        auto meta = a.extra["metadata"].toObject();
        meta.remove("chiral_tag");
        if (meta.isEmpty())
            a.extra.remove("metadata");
        else
            a.extra["metadata"] = meta;
    }
    return a;
}

QJsonObject templateAtomToJson(const TemplateAtom &a) {
    auto o = a.extra;
    o["element"] = a.element;
    o["position"] = vectorToJson(a.position);
    o["formal_charge"] = a.charge;
    o["radical"] = a.radical;
    o["isotope_mass_number"] = a.isotope ? QJsonValue(a.isotope) : QJsonValue();
    o["mass_amu"] = a.mass > 0 ? QJsonValue(a.mass) : QJsonValue();
    o["ghost"] = a.ghost;
    o["fixed"] = a.fixed;
    o["auto_hydrogen"] = a.automaticH;
    o["name"] = a.name;
    o["stereo"] = a.stereo;
    if (a.chiralTag)
        o["chiral_tag"] = a.chiralTag;
    if (a.mapNumber)
        o["map_number"] = a.mapNumber;
    if (!o.contains("metadata"))
        o["metadata"] = QJsonObject();
    return o;
}
} // namespace

QString Template::displayName() const {
    const auto &primary = english() ? nameEn : nameJa;
    return primary.isEmpty() ? (nameJa.isEmpty() ? nameEn : nameJa) : primary;
}

Template Template::fromJson(const QJsonObject &o) {
    const auto aa = o["atoms"].toArray();
    if (aa.isEmpty() || o["id"].toString().isEmpty())
        fail(tr("部品に原子と名前が必要です。"));
    Template t;
    t.id = o["id"].toString();
    t.nameJa = o["name_ja"].toString();
    t.nameEn = o["name_en"].toString();
    t.aliases = idsFromJson(o["aliases"]);
    if (const auto categoryText = o["category"].toString(); !categoryText.isEmpty()) {
        const auto parsed = parseTemplateCategory(categoryText);
        if (!parsed)
            fail(tr("部品の種類が不正です。"));
        t.category = *parsed;
    }
    t.smiles = o["smiles"].toString();
    t.state = o["state"].toString();
    t.code = o["code"].toString();
    t.oneLetter = o["one_letter"].toString();
    t.chirality = o["chirality"].toString();
    t.formula = o["formula"].toString();
    t.formalCharge = o["formal_charge"].toInt();

    t.atoms.reserve(aa.size());
    for (const auto &v : aa)
        t.atoms.append(templateAtomFromJson(v.toObject()));

    const int count = int(t.atoms.size());
    const auto bb = o["bonds"].toArray();
    t.bonds.reserve(bb.size());
    for (const auto &v : bb) {
        const auto b = v.toObject();
        TemplateBond bond;
        bond.a = checkedIndex(b["a"], count);
        bond.b = checkedIndex(b["b"], count);
        const auto kindText = b["kind"].toString("single");
        const auto kind = parseBondKind(kindText);
        if (!kind)
            fail(tr("結合種類が不正です。"));
        bond.kind = *kind;
        bond.stereo = b["stereo"].toString();
        t.bonds.append(bond);
    }

    for (const auto &v : o["connections"].toArray())
        t.connections.append(checkedIndex(v, count));

    for (const auto &g : o["hapto"].toArray()) {
        if (!g.isArray() || g.toArray().size() < 2)
            fail(tr("部品のη配位の原子群が不正です。"));
        QVector<int> members;
        const auto arr = g.toArray();
        members.reserve(arr.size());
        for (const auto &v : arr)
            members.append(checkedIndex(v, count));
        t.hapto.append(std::move(members));
    }

    if (o.contains("center") && !o["center"].isNull()) {
        const auto c = o["center"].toArray();
        if (c.size() != 3 || std::any_of(c.begin(), c.end(), [](const QJsonValue &v) {
                return !v.isDouble() || !std::isfinite(v.toDouble());
            }))
            fail(tr("部品の配位中心の位置が不正です。"));
        t.center = Vec(c[0].toDouble(), c[1].toDouble(), c[2].toDouble());
    }

    if (!o["leaving"].isNull() && !o["leaving"].isUndefined())
        t.leaving = checkedIndex(o["leaving"], count);

    t.extra = stripKnown(o, {"id", "name_ja", "name_en", "aliases", "category", "smiles", "state", "code",
                             "one_letter", "chirality", "formula", "formal_charge", "atoms", "bonds",
                             "connections", "hapto", "center", "leaving"});
    validateTemplate(t);
    return t;
}

QJsonObject Template::toJson() const {
    auto o = extra;
    o["id"] = id;
    o["name_ja"] = nameJa;
    o["name_en"] = nameEn;
    o["aliases"] = idsToJson(aliases);
    o["category"] = templateCategoryName(category);
    if (!smiles.isEmpty())
        o["smiles"] = smiles;
    if (!state.isEmpty())
        o["state"] = state;
    if (!code.isEmpty())
        o["code"] = code;
    if (!oneLetter.isEmpty())
        o["one_letter"] = oneLetter;
    if (!chirality.isEmpty())
        o["chirality"] = chirality;
    if (!formula.isEmpty())
        o["formula"] = formula;
    if (formalCharge)
        o["formal_charge"] = formalCharge;

    QJsonArray atomRows;
    for (const auto &a : atoms)
        atomRows.append(templateAtomToJson(a));
    o["atoms"] = atomRows;

    QJsonArray bondRows;
    for (const auto &b : bonds)
        bondRows.append(
            QJsonObject{{"a", b.a}, {"b", b.b}, {"kind", bondKindName(b.kind)}, {"stereo", b.stereo}});
    o["bonds"] = bondRows;

    QJsonArray connRows;
    for (int i : connections)
        connRows.append(i);
    o["connections"] = connRows;

    if (!hapto.isEmpty()) {
        QJsonArray groups;
        for (const auto &g : hapto) {
            QJsonArray members;
            for (int m : g)
                members.append(m);
            groups.append(members);
        }
        o["hapto"] = groups;
    }

    if (center)
        o["center"] = vectorToJson(*center);

    o["leaving"] = leaving ? QJsonValue(*leaving) : QJsonValue();
    return o;
}

void validateTemplate(const Template &t) {
    if (t.atoms.isEmpty() || t.id.isEmpty())
        fail(tr("部品に原子と名前が必要です。"));
    const int count = int(t.atoms.size());
    const auto check = [&](int index) {
        if (index < 0 || index >= count)
            fail(tr("部品の原子参照が不正です。"));
    };
    for (const auto &a : t.atoms) {
        element(a.element);
        if (!a.position.allFinite())
            fail(tr("座標に有限でない値があります。"));
    }
    for (const auto &b : t.bonds) {
        check(b.a);
        check(b.b);
    }
    for (int c : t.connections)
        check(c);
    for (const auto &g : t.hapto) {
        if (g.size() < 2)
            fail(tr("部品のη配位の原子群が不正です。"));
        for (int m : g)
            check(m);
    }
    if (t.center && !t.center->allFinite())
        fail(tr("部品の配位中心の位置が不正です。"));
    if (t.leaving)
        check(*t.leaving);
}

TemplateLibrary::TemplateLibrary() {
    elements();
    const auto raw = parseJson(readFile(":/data/library.json"))["templates"].toArray();
    items.reserve(raw.size());
    byId.reserve(raw.size());
    for (const auto &v : raw) {
        Template t = Template::fromJson(v.toObject());
        const int idx = int(items.size());
        byId.insert(t.id, idx);
        if (t.category == TemplateCategory::Amino) {
            const auto stateKey = t.state.isEmpty() ? QStringLiteral("default") : t.state;
            byAminoKey.insert(t.code + ':' + stateKey, idx);
            if (!t.oneLetter.isEmpty())
                oneToThree.insert(t.oneLetter[0], t.code);
            ++aminoCounts[t.code];
        }
        items.append(std::move(t));
    }
    for (const auto &t : items)
        if (t.category == TemplateCategory::Amino)
            aminoSorted.append(&t);
    std::stable_sort(aminoSorted.begin(), aminoSorted.end(),
                     [](const Template *a, const Template *b) { return a->atoms.size() > b->atoms.size(); });
}

const Template &TemplateLibrary::find(const QString &id) const {
    if (const auto *t = tryFind(id))
        return *t;
    fail(tr("部品が見つかりません: %1").arg(id));
}

const Template *TemplateLibrary::tryFind(const QString &id) const {
    const auto it = byId.constFind(id);
    return it != byId.cend() ? &items[*it] : nullptr;
}

const Template &TemplateLibrary::findAmino(QString code, QString state) const {
    if (code == "HIS" && (state.isEmpty() || state == "default"))
        state = QStringLiteral("HIE");
    if (state.isEmpty())
        state = QStringLiteral("default");
    if (const auto it = byAminoKey.constFind(code + ':' + state); it != byAminoKey.cend())
        return items[*it];
    fail(tr("部品が見つかりません: %1").arg("amino:" + code + ":" + state));
}

QString TemplateLibrary::threeLetterCode(QChar oneLetter) const {
    return oneToThree.value(oneLetter);
}

bool TemplateLibrary::hasAminoCode(const QString &code) const {
    return aminoCounts.contains(code);
}

int TemplateLibrary::aminoVariantCount(const QString &code) const {
    return aminoCounts.value(code, 0);
}

const TemplateLibrary &templateLibrary() {
    static const TemplateLibrary lib;
    return lib;
}

const QVector<Template> &templates() {
    return templateLibrary().all();
}

const Template &findTemplate(const QString &id) {
    return templateLibrary().find(id);
}

QString templateName(const Template &t) {
    return t.displayName();
}

PlacedPart instantiate(Document &d, const Template &t, const QVector<Vec> &positions, const QSet<int> &omit) {
    validateTemplate(t);
    if (!positions.isEmpty() && positions.size() != t.atoms.size())
        fail(tr("部品の座標数が不正です。"));
    PlacedPart p;
    for (int i = 0; i < t.atoms.size(); ++i)
        if (!omit.contains(i)) {
            const auto &ta = t.atoms[i];
            Atom a;
            a.element = ta.element;
            a.position = positions.isEmpty() ? ta.position : positions[i];
            a.charge = ta.charge;
            a.radical = ta.radical;
            a.isotope = ta.isotope;
            a.mass = ta.mass;
            a.ghost = ta.ghost;
            a.fixed = ta.fixed;
            a.automaticH = ta.automaticH;
            a.name = ta.name;
            a.stereo = ta.stereo;
            a.extra = QJsonObject{{"metadata", QJsonObject{{"chiral_tag", ta.chiralTag}}}};
            const AtomId id = d.addAtom(std::move(a));
            p.atoms << id;
            p.mapping[i] = id;
        }
    for (const auto &b : t.bonds)
        if (p.mapping.contains(b.a) && p.mapping.contains(b.b)) {
            d.setBond(p.mapping[b.a], p.mapping[b.b], b.kind, BondSource::Template);
            if (!b.stereo.isEmpty())
                d.setBondStereo(p.mapping[b.a], p.mapping[b.b], b.stereo);
        }
    for (int c : t.connections)
        if (p.mapping.contains(c))
            p.connections << p.mapping[c];
    Part part;
    part.templateId = t.id;
    part.nameJa = t.nameJa;
    part.nameEn = t.nameEn;
    part.category = t.category;
    part.atoms = p.atoms;
    part.connections = p.connections;
    if (t.isCustom())
        part.customTemplateJson = t.toJson();
    p.id = d.addPart(std::move(part));
    return p;
}

PlacedPart placeTemplate(Document &d, const Template &t, const Vec &position) {
    if (t.atoms.isEmpty())
        fail(tr("空の部品です。"));
    QVector<Vec> pp;
    pp.reserve(t.atoms.size());
    Vec center = Vec::Zero();
    for (const auto &a : t.atoms) {
        pp << a.position;
        center += a.position;
    }
    center /= pp.size();
    for (auto &p : pp)
        p += position - center;
    return instantiate(d, t, pp);
}

Template makePart(const Document &d, const AtomIds &ids, const QString &name, const QString &category) {
    const bool ligand = category == "ligand", skeleton = category == "skeleton";
    if (!ligand && !skeleton && category != "substituent")
        fail(tr("部品の種類が不正です。"));
    if (ids.isEmpty() || name.trimmed().isEmpty())
        fail(tr("原子を接続点から順に選び、部品名を入力してください。"));
    QSet<AtomId> selected(ids.begin(), ids.end());
    int boundary = 0;
    QSet<AtomId> outside, donors;
    for (const auto &b : d.bonds())
        if (selected.contains(b.a) != selected.contains(b.b)) {
            ++boundary;
            if (skeleton)
                fail(
                    tr("骨格は他の原子と結合していない分子全体を選択してください（選択単位「連結分子」）。"));
            outside.insert(selected.contains(b.a) ? b.b : b.a);
            donors.insert(selected.contains(b.a) ? b.a : b.b);
        }
    // A ligand bound to its metal by several bonds (a chelate, an eta group): the donors are the atoms bound
    // to it, in any order; otherwise the connection is the first atom chosen.
    const bool chelate = ligand && boundary > 1;
    if (chelate && outside.size() != 1)
        fail(tr("配位子の外部結合は、1つの配位中心への結合にしてください。"));
    if (!chelate && boundary && !donors.contains(ids.first()))
        fail(tr("最初に接続点の原子を選択してください。"));
    if (!skeleton && !chelate && (boundary > 1 || (!ligand && boundary != 1)))
        fail(tr("置換基の外部結合は1本、配位子は0本または1つの配位中心への結合にしてください。"));
    Document sub;
    QHash<AtomId, int> localIndex;
    QHash<AtomId, AtomId> subIds;
    localIndex.reserve(ids.size());
    subIds.reserve(ids.size());
    for (int i = 0; i < ids.size(); ++i) {
        subIds.insert(ids[i], sub.addAtom(d.atom(ids[i])));
        localIndex.insert(ids[i], i);
    }
    Template part;
    part.id = "my:" + name;
    part.nameJa = name;
    part.nameEn = name;
    part.aliases = {name};
    part.category = *parseTemplateCategory(category);
    part.atoms.reserve(ids.size());
    for (AtomId id : ids) {
        const auto &a = d.atom(id);
        TemplateAtom ta;
        ta.element = a.element;
        ta.position = a.position;
        ta.charge = a.charge;
        ta.radical = a.radical;
        ta.isotope = a.isotope;
        ta.mass = a.mass;
        ta.ghost = a.ghost;
        ta.fixed = a.fixed;
        ta.automaticH = a.automaticH;
        ta.name = a.name;
        ta.stereo = a.stereo;
        ta.chiralTag = a.extra["metadata"].toObject()["chiral_tag"].toInt();
        ta.extra = a.extra;
        if (ta.extra["metadata"].isObject()) {
            auto meta = ta.extra["metadata"].toObject();
            meta.remove("chiral_tag");
            if (meta.isEmpty())
                ta.extra.remove("metadata");
            else
                ta.extra["metadata"] = meta;
        }
        part.atoms.append(std::move(ta));
    }
    for (const auto &b : d.bonds())
        if (selected.contains(b.a) && selected.contains(b.b)) {
            sub.setBond(subIds.value(b.a), subIds.value(b.b), b.kind, b.source);
            part.bonds.append(TemplateBond{localIndex.value(b.a), localIndex.value(b.b), b.kind, b.stereo});
        }
    if (!skeleton && sub.component(subIds.value(ids.first())).size() != ids.size())
        fail(tr("部品の原子は互いに結合している必要があります。"));
    if (!skeleton)
        part.connections = {0};
    if (chelate) {
        // Donors bound to one another make an eta group; the others bind each on its own site.
        part.connections.clear();
        QSet<AtomId> seen;
        for (AtomId id : ids) {
            if (!donors.contains(id) || seen.contains(id))
                continue;
            AtomIds group{id}, next{id};
            seen.insert(id);
            while (!next.isEmpty()) {
                const AtomId atom = next.takeFirst();
                for (AtomId neighbor : d.neighbors(atom))
                    if (donors.contains(neighbor) && !seen.contains(neighbor)) {
                        seen.insert(neighbor);
                        group << neighbor;
                        next << neighbor;
                    }
            }
            if (group.size() == 1)
                part.connections.append(localIndex.value(id));
            else {
                QVector<int> members;
                members.reserve(group.size());
                for (AtomId member : group)
                    members.append(localIndex.value(member));
                part.hapto.append(std::move(members));
            }
        }
        part.center = d.atom(*outside.begin()).position;
    }
    return part;
}
} // namespace mf
