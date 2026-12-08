// SPDX-License-Identifier: GPL-2.0-or-later
#include "nwchem/nwchem_plan.h"
#include "foundation/i18n.h"
#include "nwchem/nwchem_config.h"
#include "nwchem/nwchem_deck.h"
#include "nwchem/nwchem_syntax.h"

namespace mf {
namespace nwchem_detail {
QString theoryOf(const QString &method) {
    return method == "hf" ? QString("scf") : method;
}
Document followupDocument(const Document &d) {
    Document next = d;
    const auto full = nwchemSettings(d);
    auto s = d.data()["nwchem"].toObject();
    s["method"] = full["followup_method"];
    s["functional"] = full["followup_functional"];
    s["dispersion"] = full["followup_dispersion"];
    s["basis"] = full["followup_basis"];
    s["xc_custom"] = "";
    s["basis_overrides"] = QJsonObject();
    s["basis_custom"] = ""; // The follow-up basis is one library basis for all elements.
    s["ecp_custom"] = "";
    s["task"] = "energy";
    // Property requests stay: they run at this level.
    for (const auto *key : {"tddft", "followup", "bsse"})
        s[key] = false;
    s["constraints"] = QJsonArray();
    s["extra_input"] = "";
    s["extra_tasks"] = "";
    s.remove("restart");
    s.remove("fragment_guess");
    s.remove("neb_end");
    auto advanced = s["advanced"].toObject();
    advanced.remove("vectors_guess"); // Orbitals of the first basis do not fit the second one.
    advanced.remove("vectors_input");
    if (advanced.isEmpty())
        s.remove("advanced");
    else
        s["advanced"] = advanced;
    next.setDataEntry("nwchem", s);
    return next;
}
} // namespace nwchem_detail

QStringList NwchemTaskPlan::commands() const {
    QStringList all;
    for (const auto &step : steps)
        all << step.command;
    return all;
}
QStringList NwchemTaskPlan::commands(NwchemTaskPhase phase) const {
    QStringList all;
    for (const auto &step : steps)
        if (step.phase == phase)
            all << step.command;
    return all;
}
NwchemTaskPlan nwchemTaskPlan(const Document &d) {
    const auto &cfg = nwchemConfig(d);
    const auto resolved = resolveCalculation(d, cfg);
    return projectTaskPlan(buildNwchemDeck(d, cfg, resolved, /*planOnly=*/true));
}
int nwchemInputDriverSteps(const QString &input) {
    const auto parsed = parseNwchemInput(input);
    for (const auto &node : parsed.nodes) {
        if (!node.isBlock || node.block.keyword != "driver")
            continue;
        for (const auto &stmt : node.block.body)
            if (stmt.keyword() == "maxiter" && stmt.tokens.size() >= 2)
                return stmt.tokens[1].text.toInt();
    }
    return 0;
}
QStringList nwchemInputStages(const QString &input) {
    // An operation that is also a calculation of the setting "task" has the words of that choice (one
    // table). The others have theirs here: no choice stands for them ("property", "dplot"; a choice of
    // several tasks is none of them), or the choice explains what a stage only names ("IRC", "NEB").
    static const QStringList choices{"energy", "gradient", "optimize", "saddle", "frequencies"};
    static const QHash<QString, const char *> names{{"mepgs", "IRC"},
                                                    {"neb", "NEB"},
                                                    {"property", QT_TR_NOOP("物性")},
                                                    {"dplot", QT_TR_NOOP("CUBE出力")}};
    // An operation without a name stays as written in the input.
    const auto name = [](const QString &written) {
        const auto operation = written == "freq" ? QString("frequencies") : written;
        if (choices.contains(operation))
            for (const auto &choice : nwchemChoices("task"))
                if (choice.value == operation)
                    return choice.label;
        const char *text = names.value(operation);
        return text ? tr(text) : operation;
    };
    QStringList result;
    const auto parsed = parseNwchemInput(input);
    for (const auto &node : parsed.nodes) {
        if (node.isBlock || node.statement.keyword() != "task" || node.statement.tokens.size() < 2)
            continue;
        const auto words = node.statement.lowerWords();
        // "task dft optimize", "task esp", "task dplot", "task tddft energy".
        const auto theory = words.value(1), operation = words.value(2);
        if (theory == "tddft" && operation == "optimize")
            result << tr("励起状態の構造最適化（TDDFT）");
        else if (theory == "tddft")
            result << tr("励起状態（TDDFT）");
        else if (theory == "esp")
            result << tr("ESP電荷");
        else if (theory == "dplot")
            result << name("dplot");
        else
            result << name(operation.isEmpty() ? "energy" : operation);
    }
    return result;
}
} // namespace mf
