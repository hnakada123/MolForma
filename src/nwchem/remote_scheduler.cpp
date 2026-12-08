// SPDX-License-Identifier: GPL-2.0-or-later
#include "nwchem/remote_scheduler.h"
#include "nwchem/execution_detail.h"
#include <QRegularExpression>

namespace mf::execution_detail {
namespace {
const QRegularExpression &genericJobIdPattern() {
    static const QRegularExpression pattern("^[A-Za-z0-9._\\[\\]-]{1,128}$");
    return pattern;
}

class SlurmScheduler final : public SchedulerAdapter {
  public:
    QString name() const override {
        return "slurm";
    }
    QString initialState() const override {
        return "queued";
    }
    bool validateJobId(const QString &id) const override {
        return genericJobIdPattern().match(id).hasMatch();
    }
    QString parseSubmittedId(const QString &raw) const override {
        return raw.trimmed().section(';', 0, 0); // "<job>;<cluster>"
    }
    QString submitCommand() const override {
        return "id=$(sbatch --parsable job.sh) || exit 3\n";
    }
    QString statusCommand(const QString &quotedId) const override {
        return "q=$(squeue -h -j " + quotedId + " -o %T 2>&1); r=$?\n" +
               "printf 'queue %s %s\\n' \"$r\" \"$(printf '%s' \"$q\" | tr '\\n' ' ')\"\n"
               "case \"$q\" in ''|*nvalid*) printf 'account %s\\n' \"$(sacct -n -X -P -j " +
               quotedId + " -o State 2>/dev/null | head -n 1)\";; esac\n";
    }
    RemoteStatus parseStatus(const QStringList &statusLines) const override {
        RemoteStatus out;
        static const QStringList over{"COMPLETED", "FAILED",   "CANCELLED", "TIMEOUT",       "NODE_FAIL",
                                      "BOOT_FAIL", "DEADLINE", "PREEMPTED", "OUT_OF_MEMORY", "SPECIAL_EXIT"};
        for (const auto &raw : statusLines) {
            const auto line = raw.trimmed();
            const auto word = line.section(' ', 0, 0), rest = line.section(' ', 1).trimmed();
            if (word == "account") {
                out.accounting = rest.section(' ', 0, 0).section('|', 0, 0).toUpper();
            } else if (word == "queue") {
                const int code = rest.section(' ', 0, 0).toInt();
                const auto said = rest.section(' ', 1).trimmed();
                out.scheduler = said.left(200);
                const auto state = said.section(' ', 0, 0).toUpper();
                if (code == 0 && state.isEmpty()) {
                    out.gone = true;
                } else if (code != 0 && said.contains("nvalid job id", Qt::CaseInsensitive)) {
                    out.gone = true;
                } else if (code == 0) {
                    out.gone = over.contains(state);
                    out.known = true;
                    out.state = state == "PENDING" || state == "CONFIGURING" ? "queued"
                                : state == "RUNNING"                         ? "running"
                                : state == "COMPLETING"                      ? "ending"
                                : state == "SUSPENDED" || state == "STOPPED" ? "held"
                                : out.gone                                   ? "ended"
                                                                             : "unknown";
                }
            }
        }
        if (out.gone)
            out.state = "ended";
        else if (!out.known)
            out.state = "unknown";
        return out;
    }
    QString cancelCommand(const QString &id) const override {
        return "out=$(scancel " + quote(id) +
               " 2>&1); rc=$?\n"
               "printf 'cancel %s %s\\n' \"$rc\" \"$(printf '%s' \"$out\" | tr '\\n' ' ')\"\n";
    }
    bool cancelSucceeded(int exitCode, const QString &output) const override {
        return exitCode == 0 || output.contains("invalid job id", Qt::CaseInsensitive);
    }
};

class PbsScheduler final : public SchedulerAdapter {
  public:
    QString name() const override {
        return "pbs";
    }
    QString initialState() const override {
        return "queued";
    }
    bool validateJobId(const QString &id) const override {
        return genericJobIdPattern().match(id).hasMatch();
    }
    QString parseSubmittedId(const QString &raw) const override {
        return raw.trimmed();
    }
    QString submitCommand() const override {
        return "id=$(qsub job.sh) || exit 3\n";
    }
    QString statusCommand(const QString &quotedId) const override {
        return "q=$(qstat -f " + quotedId + " 2>&1); r=$?\n" +
               "printf 'queue %s %s\\n' \"$r\" \"$(printf '%s' \"$q\" | grep -i -E "
               "'job_state|exit_status|unknown|finished' | tr '\\n' ' ')\"\n";
    }
    RemoteStatus parseStatus(const QStringList &statusLines) const override {
        RemoteStatus out;
        static const QRegularExpression stateLine("job_state\\s*=\\s*([A-Za-z])",
                                                  QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression exitLine("exit_status\\s*=\\s*(-?[0-9]+)",
                                                 QRegularExpression::CaseInsensitiveOption);
        for (const auto &raw : statusLines) {
            const auto line = raw.trimmed();
            const auto word = line.section(' ', 0, 0), rest = line.section(' ', 1).trimmed();
            if (word != "queue")
                continue;
            const int code = rest.section(' ', 0, 0).toInt();
            const auto said = rest.section(' ', 1).trimmed();
            out.scheduler = said.left(200);
            if (const auto exitMatch = exitLine.match(said); exitMatch.hasMatch()) {
                bool ok = false;
                const int parsed = exitMatch.captured(1).toInt(&ok);
                if (ok)
                    out.exitCode = parsed;
            }
            const auto match = stateLine.match(said);
            if (code == 0 && match.hasMatch()) {
                const auto state = match.captured(1).toUpper();
                out.gone = state == "F" || state == "C" || state == "X";
                out.known = true;
                out.state = state == "Q" || state == "W" || state == "T"   ? "queued"
                            : state == "R" || state == "B"                 ? "running"
                            : state == "E"                                 ? "ending"
                            : state == "H" || state == "S" || state == "U" ? "held"
                            : out.gone                                     ? "ended"
                                                                           : "unknown";
            } else if (code != 0 && (said.contains("unknown job", Qt::CaseInsensitive) ||
                                     said.contains("finished", Qt::CaseInsensitive))) {
                out.gone = true;
            }
        }
        if (out.gone)
            out.state = "ended";
        else if (!out.known)
            out.state = "unknown";
        return out;
    }
    QString cancelCommand(const QString &id) const override {
        return "out=$(qdel " + quote(id) +
               " 2>&1); rc=$?\n"
               "printf 'cancel %s %s\\n' \"$rc\" \"$(printf '%s' \"$out\" | tr '\\n' ' ')\"\n";
    }
    bool cancelSucceeded(int exitCode, const QString &output) const override {
        return exitCode == 0 || output.contains("unknown job", Qt::CaseInsensitive) ||
               output.contains("finished", Qt::CaseInsensitive);
    }
};

class ShellScheduler final : public SchedulerAdapter {
  public:
    QString name() const override {
        return "shell";
    }
    QString initialState() const override {
        return "running";
    }
    bool validateJobId(const QString &id) const override {
        static const QRegularExpression numeric("^[0-9]{1,32}$");
        return numeric.match(id).hasMatch();
    }
    QString parseSubmittedId(const QString &raw) const override {
        return raw.trimmed();
    }
    QString submitCommand() const override {
        // In a session of its own (setsid), so that a stop reaches the launcher and NWChem as well.
        return "if command -v setsid >/dev/null 2>&1; then\n"
               "  setsid nohup ./job.sh > job.log 2>&1 < /dev/null &\n"
               "else\n"
               "  nohup ./job.sh > job.log 2>&1 < /dev/null &\n"
               "fi\n"
               "id=$!\n";
    }
    QString statusCommand(const QString &quotedId) const override {
        return "if kill -0 " + quotedId + " 2>/dev/null && ps -p " + quotedId +
               " -o stat=,args= 2>/dev/null | grep -v '^[[:space:]]*[ZX]' | grep -q 'job[.]sh'; then "
               "printf 'alive\\n'; fi\n";
    }
    RemoteStatus parseStatus(const QStringList &statusLines) const override {
        RemoteStatus out;
        bool alive = false;
        for (const auto &raw : statusLines)
            if (raw.trimmed() == "alive")
                alive = true;
        out.known = true;
        out.gone = !alive;
        out.state = alive ? "running" : "ended";
        return out;
    }
    QString cancelCommand(const QString &id) const override {
        const auto quotedId = quote(id);
        return "out=$( (kill -TERM -- " + quote("-" + id) + " 2>/dev/null || { pkill -TERM -P " + quotedId +
               " 2>/dev/null; kill -TERM " + quotedId +
               "; }) 2>&1 ); rc=$?\n"
               "if [ \"$rc\" -ne 0 ] && ! kill -0 " +
               quotedId +
               " 2>/dev/null; then rc=0; fi\n"
               "printf 'cancel %s %s\\n' \"$rc\" \"$(printf '%s' \"$out\" | tr '\\n' ' ')\"\n";
    }
    bool cancelSucceeded(int exitCode, const QString &output) const override {
        Q_UNUSED(output);
        return exitCode == 0;
    }
};
} // namespace

std::unique_ptr<SchedulerAdapter> schedulerAdapter(const QString &scheduler) {
    if (scheduler == "slurm")
        return std::make_unique<SlurmScheduler>();
    if (scheduler == "pbs")
        return std::make_unique<PbsScheduler>();
    return std::make_unique<ShellScheduler>();
}

} // namespace mf::execution_detail
