// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <QString>
#include <QStringList>
#include <memory>
#include <optional>

namespace mf::execution_detail {

// Parsed status of a remote job from its scheduler (Slurm, PBS or POSIX shell).
struct RemoteStatus {
    QString state = "unknown"; // "queued" | "running" | "held" | "ending" | "ended" | "unknown"
    QString scheduler;         // Raw scheduler output (truncated to 200 chars)
    QString accounting;        // Slurm sacct State, if available
    std::optional<int> exitCode;
    bool gone = false;
    bool known = false;
};

// Scheduler-specific remote commands and output parsers for Slurm, PBS and background shell jobs.
class SchedulerAdapter {
  public:
    virtual ~SchedulerAdapter() = default;
    virtual QString name() const = 0;
    virtual QString initialState() const = 0;
    virtual bool validateJobId(const QString &id) const = 0;
    virtual QString parseSubmittedId(const QString &raw) const = 0;
    virtual QString submitCommand() const = 0;
    virtual QString statusCommand(const QString &quotedId) const = 0;
    virtual RemoteStatus parseStatus(const QStringList &statusLines) const = 0;
    // Emits a command that prints "cancel <exit_code> <single_line_output>" without masking errors.
    virtual QString cancelCommand(const QString &id) const = 0;
    virtual bool cancelSucceeded(int exitCode, const QString &output) const = 0;
};

std::unique_ptr<SchedulerAdapter> schedulerAdapter(const QString &scheduler);

} // namespace mf::execution_detail
