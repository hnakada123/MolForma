// SPDX-License-Identifier: GPL-2.0-or-later
#include "nwchem/conformer_set.h"
#include "editing/coordinates.h"
#include "foundation/i18n.h"
#include "nwchem/history.h"
#include "nwchem/nwchem.h"
#include "nwchem/run_record.h"
#include "results/result_properties.h"
#include "results/spectrum.h"
#include <QDir>
#include <QRegularExpression>
#include <QTimer>
#include <cmath>

namespace mf {
namespace {
QJsonObject optionJson(const ConformerOptions &s) {
    return {{"metric", s.metric},
            {"temperature", s.temperature},
            {"rmsd", s.rmsd},
            {"frequencies", s.frequencies},
            {"frequency_scale", s.thermal.scale},
            {"entropy_model", s.thermal.model},
            {"entropy_cutoff", s.thermal.cutoff}};
}
void validateOptions(const ConformerOptions &s) {
    if (!QStringList{"E", "G"}.contains(s.metric) || !std::isfinite(s.temperature) || s.temperature < .01 ||
        s.temperature > 10000 || !std::isfinite(s.rmsd) || s.rmsd < .001 || s.rmsd > 2)
        fail(tr("配座セットの比較条件が不正です。"));
    if (!std::isfinite(s.thermal.scale) || !(s.thermal.scale >= .5 && s.thermal.scale <= 1.5))
        fail(tr("振動数のスケール因子は0.5〜1.5にしてください。"));
    if (!QStringList{"rrho", "grimme", "truhlar"}.contains(s.thermal.model) ||
        !std::isfinite(s.thermal.cutoff) || !(s.thermal.cutoff >= 10 && s.thermal.cutoff <= 500))
        fail(tr("エントロピーのモデルはrrho・grimme・truhlar、低振動数のしきい値は10〜500 cm⁻¹にしてくだ"
                "さい。"));
}
ConformerOptions readOptions(const QJsonObject &p) {
    ConformerOptions s;
    s.metric = p["metric"].toString("E");
    s.temperature = p["temperature"].toDouble(298.15);
    s.rmsd = p["rmsd"].toDouble(.1);
    s.frequencies = p["frequencies"].toBool();
    s.thermal = thermalOptions(p);
    validateOptions(s);
    return s;
}
std::optional<RunState> parseRunState(const QString &stored) {
    const auto trimmed = stored.trimmed();
    if (trimmed.isEmpty())
        return std::nullopt;
    if (const auto key = runStateFromKey(trimmed); key != RunState::Invalid)
        return key;
    // Migrate legacy v1 translated historyStatus() strings to language-neutral RunState.
    // i18n-exempt-begin
    static const QRegularExpression recordedRe(R"((?:記録|recorded):\s*([a-z_]+))");
    if (const auto m = recordedRe.match(trimmed); m.hasMatch()) {
        if (const auto embedded = runStateFromKey(m.captured(1)); embedded != RunState::Invalid)
            return embedded;
    }
    if (trimmed == QStringLiteral("終了（コード0）") || trimmed == QStringLiteral("Finished (exit 0)") ||
        trimmed == QStringLiteral("終了") || trimmed == QStringLiteral("Finished"))
        return RunState::Finished;
    if (trimmed == QStringLiteral("入力保存済み") || trimmed == QStringLiteral("Input saved") ||
        trimmed == QStringLiteral("保存済み") || trimmed == QStringLiteral("Prepared"))
        return RunState::Prepared;
    if (trimmed == QStringLiteral("実行失敗") || trimmed == QStringLiteral("Failed"))
        return RunState::Failed;
    if (trimmed == QStringLiteral("停止済み") || trimmed == QStringLiteral("Stopped") ||
        trimmed == QStringLiteral("Cancelled"))
        return RunState::Cancelled;
    if (trimmed == QStringLiteral("中断（記録を修復）") ||
        trimmed == QStringLiteral("Interrupted (repaired)") || trimmed == QStringLiteral("中断") ||
        trimmed == QStringLiteral("Interrupted"))
        return RunState::Interrupted;
    if (trimmed == QStringLiteral("時間切れ") || trimmed == QStringLiteral("Timed out"))
        return RunState::TimedOut;
    if (trimmed == QStringLiteral("開始中") || trimmed == QStringLiteral("Starting"))
        return RunState::Starting;
    if (trimmed == QStringLiteral("実行中") || trimmed == QStringLiteral("Running"))
        return RunState::Running;
    if (trimmed == QStringLiteral("停止中") || trimmed == QStringLiteral("Stopping"))
        return RunState::Stopping;
    // i18n-exempt-end
    return RunState::Invalid;
}
QJsonObject serializeEntry(const ConformerEntry &entry) {
    QJsonObject obj = entry.extra;
    obj["name"] = entry.name;
    obj["selected"] = entry.selected;
    obj["geometry"] = entry.geometry.xyz();
    if (!entry.forceField.isEmpty())
        obj["force_field"] = entry.forceField;
    else
        obj.remove("force_field");
    if (entry.forceFieldKcal)
        obj["force_field_kcal"] = *entry.forceFieldKcal;
    else
        obj.remove("force_field_kcal");
    if (!entry.job.isEmpty())
        obj["job"] = entry.job;
    else
        obj.remove("job");
    if (entry.state)
        obj["state"] = runStateKey(*entry.state);
    else
        obj.remove("state");
    if (!entry.error.isEmpty())
        obj["error"] = entry.error;
    else
        obj.remove("error");
    if (!entry.result.isEmpty())
        obj["result"] = entry.result;
    else
        obj.remove("result");
    if (!entry.spectra.isEmpty())
        obj["spectra"] = entry.spectra;
    else
        obj.remove("spectra");
    return obj;
}
} // namespace

ConformerSet::ConformerSet(QObject *parent) : QObject(parent), loader(this) {
    connect(&loader, &ResultLoader::loaded, this, [this](const ResultData &r, const QString &stamp) {
        if (reading < 0 || reading >= items.size())
            return;
        auto &item = items[reading];
        try {
            if (!resultOptimizationConverged(r).value_or(false))
                fail(tr("最適化の収束を確認できません。"));
            auto result = energyRecord(r, pendingOriginal, nwchemFinalSettings(pendingOriginal));
            result["source_stamp"] = stamp;
            item.result = result;
            // What the log holds for the averaged spectra of the set.
            item.spectra = spectrumContributions(r);
            item.error.clear();
        } catch (const std::exception &e) {
            item.error = QString::fromUtf8(e.what());
        }
        scheduleNext();
        emit changed();
    });
    connect(&loader, &ResultLoader::failed, this, [this](const QString &error) {
        if (reading >= 0 && reading < items.size())
            items[reading].error = error;
        scheduleNext();
        emit changed();
    });
}
void ConformerSet::setConformers(const Document &original, const QVector<Conformer> &conformers) {
    if (conformers.isEmpty() || conformers.size() > 100)
        fail(tr("配座セットの形式が不正です（1〜100配座）。"));
    QVector<ConformerEntry> nextItems;
    nextItems.reserve(conformers.size());
    for (int i = 0; i < conformers.size(); ++i) {
        Document candidate = original;
        applyResultGeometry(candidate, conformers[i].document);
        ConformerEntry entry;
        entry.name = tr("配座 %1").arg(i + 1);
        entry.selected = true;
        entry.geometry = std::move(candidate);
        entry.forceField = conformers[i].forceField;
        entry.forceFieldKcal = conformers[i].energy;
        nextItems.append(std::move(entry));
    }
    cancel();
    base = original;
    items = std::move(nextItems);
    settings = ConformerOptions{};
    extra = {};
    emit changed();
}
QJsonObject ConformerSet::specification() const {
    auto out = extra;
    const auto o = optionJson(settings);
    for (auto it = o.begin(); it != o.end(); ++it)
        out[it.key()] = it.value();
    out["format"] = format;
    out["version"] = version;
    out["original"] = base.project();
    QJsonArray array;
    for (const auto &entry : items)
        array.append(serializeEntry(entry));
    out["entries"] = array;
    return out;
}
void ConformerSet::setSpecification(const QJsonObject &p) {
    const auto v = p["version"];
    const bool validVersion = v.isDouble() && (v.toDouble() == 1.0 || v.toDouble() == double(version));
    const auto rawEntries = p["entries"].toArray();
    if (p["format"] != format || !validVersion || rawEntries.isEmpty() || rawEntries.size() > 100)
        fail(tr("配座セットの形式が不正です（1〜100配座）。"));
    const auto original = Document::fromProject(p["original"].toObject());
    QVector<ConformerEntry> parsed;
    parsed.reserve(rawEntries.size());
    for (const auto &value : rawEntries) {
        auto obj = value.toObject();
        Document candidate = original;
        applyResultGeometry(candidate, Document::fromXyz(obj["geometry"].toString()));
        ConformerEntry entry;
        entry.name = obj["name"].toString();
        entry.selected = obj["selected"].toBool();
        entry.geometry = std::move(candidate);
        entry.forceField = obj["force_field"].toString();
        if (obj.contains("force_field_kcal") && obj["force_field_kcal"].isDouble())
            entry.forceFieldKcal = obj["force_field_kcal"].toDouble();
        entry.job = obj["job"].toString();
        if (obj.contains("state") && obj["state"].isString())
            entry.state = parseRunState(obj["state"].toString());
        entry.error = obj["error"].toString();
        entry.result = obj["result"].toObject();
        entry.spectra = obj["spectra"].toObject();
        for (const auto *key : {"name", "selected", "geometry", "force_field", "force_field_kcal", "job",
                                "state", "error", "result", "spectra"})
            obj.remove(QLatin1StringView(key));
        entry.extra = obj;
        parsed.append(std::move(entry));
    }
    const auto options = readOptions(p);
    QJsonObject preserved = p;
    for (const auto *key : {"format", "version", "original", "entries", "metric", "temperature", "rmsd",
                            "frequencies", "frequency_scale", "entropy_model", "entropy_cutoff"})
        preserved.remove(QLatin1StringView(key));
    cancel();
    base = original;
    items = std::move(parsed);
    settings = options;
    extra = preserved;
    emit changed();
}
Document ConformerSet::geometry(int index) const {
    checkIndex(index);
    return items[index].geometry;
}
void ConformerSet::queueSelected(const Enqueue &enqueue) {
    QVector<Document> selected;
    QVector<int> indices;
    for (int i = 0; i < items.size(); ++i)
        if (items[i].selected) {
            selected.append(items[i].geometry);
            indices.append(i);
        }
    if (selected.isEmpty())
        fail(tr("配座を選んでください。"));
    const auto jobs = enqueue(selected, settings.frequencies);
    if (jobs.isEmpty())
        return; // The interactive caller cancelled.
    if (jobs.size() != indices.size())
        fail(tr("配座とジョブの件数が一致しません。"));
    cancel();
    for (int i = 0; i < jobs.size(); ++i) {
        auto &entry = items[indices[i]];
        entry.job = jobs[i];
        entry.state.reset();
        entry.result = {};
        entry.spectra = {};
        entry.error.clear();
    }
    emit changed();
}
void ConformerSet::refreshResults(CheckPath check) {
    if (loading())
        return;
    checkPath = std::move(check);
    pending.clear();
    for (int i = 0; i < items.size(); ++i)
        if (!items[i].job.isEmpty())
            pending.append(i);
    readNext();
}
void ConformerSet::readNext() {
    if (pending.isEmpty()) {
        reading = -1;
        emit changed();
        return;
    }
    reading = pending.takeFirst();
    auto &item = items[reading];
    item.result = {};
    item.spectra = {};
    item.error.clear();
    const auto dir = item.job;
    try {
        if (checkPath)
            checkPath(dir);
        for (const auto *file : {JobFile::record, JobFile::project, JobFile::input, JobFile::output})
            if (checkPath)
                checkPath(jobFile(dir, file));
        const auto job = readHistoryEntry(dir);
        item.state = job.status;
        if (job.status != RunState::Finished) {
            scheduleNext();
            return;
        }
        pendingOriginal = historyDocument(dir);
        loader.start({.path = jobFile(dir, JobFile::output)});
    } catch (const std::exception &e) {
        item.error = QString::fromUtf8(e.what());
        scheduleNext();
    }
}
void ConformerSet::cancel() {
    ++generation;
    loader.cancel();
    pending.clear();
    reading = -1;
}
void ConformerSet::scheduleNext() {
    const auto serial = generation;
    QTimer::singleShot(0, this, [this, serial] {
        if (serial == generation)
            readNext();
    });
}
void ConformerSet::checkIndex(int index) const {
    if (index < 0 || index >= items.size())
        fail(tr("配座を選んでください。"));
}
void ConformerSet::setOptions(const ConformerOptions &options) {
    validateOptions(options);
    settings = options;
}
void ConformerSet::setSelected(int index, bool selected) {
    checkIndex(index);
    items[index].selected = selected;
    emit changed();
}
void ConformerSet::setName(int index, const QString &name) {
    checkIndex(index);
    items[index].name = name;
    emit changed();
}
QByteArray ConformerSet::selectedXyz() const {
    QByteArray xyz;
    for (const auto &entry : items)
        if (entry.selected)
            xyz += entry.geometry.xyz().toUtf8();
    return xyz;
}
ConformerAnalysis ConformerSet::analyze() const {
    QJsonArray results;
    QVector<int> indices;
    for (int i = 0; i < items.size(); ++i) {
        const auto &entry = items[i];
        if (!entry.selected)
            continue;
        if (entry.result.isEmpty())
            return {};
        results.append(entry.result);
        indices.append(i);
    }
    ConformerAnalysis out;
    if (results.isEmpty())
        return out;
    const auto rows = conformerPopulations(results, settings.metric, settings.temperature, settings.rmsd,
                                           optionJson(settings));
    for (int k = 0; k < rows.size(); ++k) {
        auto row = rows[k].toObject();
        const int i = indices[k];
        row["entry"] = i;
        out.rows.append(row);
        const auto &entry = items[i];
        out.spectra.append(
            QJsonObject{{"name", entry.name}, {"weight", row["population"]}, {"spectra", entry.spectra}});
    }
    return out;
}
} // namespace mf
