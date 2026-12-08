// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "model/document.h"
#include "model/ids.h"
#include <QHash>
#include <QMetaType>
#include <optional>

namespace mf {
struct TemplateAtom {
    QString element = "C";
    Vec position = Vec::Zero();
    int charge = 0;
    int radical = 0;
    int isotope = 0;
    double mass = 0;
    bool ghost = false;
    bool fixed = false;
    bool automaticH = false;
    QString name;
    QString stereo;
    int chiralTag = 0;
    int mapNumber = 0;
    QJsonObject extra;
    bool operator==(const TemplateAtom &) const = default;
};

struct TemplateBond {
    int a = -1;
    int b = -1;
    BondKind kind = BondKind::Single;
    QString stereo;
    bool operator==(const TemplateBond &) const = default;
};

struct Template {
    QString id;
    QString nameJa, nameEn;
    QStringList aliases;
    TemplateCategory category = TemplateCategory::Skeleton;
    QString smiles;
    QString state;
    QString code;
    QString oneLetter;
    QString chirality;
    QString formula;
    int formalCharge = 0;
    QVector<TemplateAtom> atoms;
    QVector<TemplateBond> bonds;
    QVector<int> connections;
    QVector<QVector<int>> hapto;
    std::optional<Vec> center;
    std::optional<int> leaving;
    QJsonObject extra;

    bool isEmpty() const {
        return atoms.isEmpty();
    }
    bool isCustom() const {
        return id.startsWith(u"my:");
    }
    QString displayName() const; // nameJa or nameEn in the interface language.
    int ligandSiteCount() const {
        return int(connections.size() + hapto.size());
    }
    QJsonObject toJson() const;
    static Template fromJson(const QJsonObject &o);
    bool operator==(const Template &) const = default;
};

class TemplateLibrary {
  public:
    TemplateLibrary();
    const QVector<Template> &all() const {
        return items;
    }
    const Template &find(const QString &id) const;
    const Template *tryFind(const QString &id) const;
    const Template &findAmino(QString code, QString state) const;
    QString threeLetterCode(QChar oneLetter) const;
    bool hasAminoCode(const QString &code) const;
    int aminoVariantCount(const QString &code) const;
    const QVector<const Template *> &aminoTemplates() const {
        return aminoSorted;
    }

  private:
    QVector<Template> items;
    QHash<QString, int> byId;
    QHash<QString, int> byAminoKey;
    QHash<QChar, QString> oneToThree;
    QHash<QString, int> aminoCounts;
    QVector<const Template *> aminoSorted;
};

const TemplateLibrary &templateLibrary();
const QVector<Template> &templates();
const Template &findTemplate(const QString &id);
QString templateName(const Template &t);

struct PlacedPart {
    PartId id;
    AtomIds atoms, connections;
    QMap<int, AtomId> mapping;
};

PlacedPart instantiate(Document &d, const Template &t, const QVector<Vec> &positions = {},
                       const QSet<int> &omit = {});
PlacedPart placeTemplate(Document &d, const Template &t, const Vec &position);
// category: "substituent" (one external bond at the first atom), "ligand" (none, one at the first atom, or
// several to one metal: its donors, the donors bound to one another an eta group, with the metal's place as
// "center") or "skeleton" (a stand-alone molecule without connection points, placed by clicking).
Template makePart(const Document &d, const AtomIds &ids, const QString &name, const QString &category);
void validateTemplate(const Template &t);
} // namespace mf

Q_DECLARE_METATYPE(mf::Template)
