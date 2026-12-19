// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#include "core/command_runner.h"
#include "logger/logger.h"

#include <QPointer>
#include <QProcess>
#include <QStringList>
#include <QTimer>
#include <optional>
#include <utility>

namespace core {

CommandRunner::CommandRunner(QObject *parent) : QObject(parent) {}

/// Splits a `STRPCCMD` command string into program + arguments using
/// minimal shell-like quoting rules: bare tokens separated by
/// whitespace, with double-quoted spans treated as one token.
///
/// This intentionally avoids handing the string to a real shell —
/// `STRPCCMD` payloads come from the host and may contain shell
/// metacharacters (`;`, `|`, `$()`, backticks). `QProcess::start`'s
/// `(program, arguments)` overload executes the program directly and
/// does NOT re-interpret the arguments through a shell, which neuters
/// those metacharacters.
///
/// An unterminated quoted span is treated as a parse error: the
/// returned token list is empty, which the caller maps to
/// `Outcome::StartFailed`. The alternative (silently concatenating
/// program name and arguments into a single mangled token) would run
/// the command under an interpretation the host may not have
/// intended.
static QStringList splitCommand(const QString &command) {
    QStringList tokens;
    QString current;
    bool inQuotes = false;
    bool inToken = false; // a quoted "" is an argument even though it is empty
    for (QChar c : command) {
        if (c == '"') {
            inQuotes = !inQuotes;
            inToken = true;
            continue;
        }
        if (!inQuotes && c.isSpace()) {
            if (inToken) {
                tokens.append(current);
                current.clear();
                inToken = false;
            }
            continue;
        }
        current.append(c);
        inToken = true;
    }
    if (inQuotes) {
        logger::Logger::instance()->warning(
            QString("CommandRunner: refusing command with unterminated quote: %1")
                .arg(command));
        return {};
    }
    if (inToken) tokens.append(current);
    return tokens;
}

namespace {

struct WaitingProcess : QProcess {
    using QProcess::QProcess;

    QTimer timeout;
    std::optional<CommandRunner::Outcome> timeoutOutcome;
};

} // namespace

void CommandRunner::run(const QString &command, Mode mode, CompletionFn complete) {
    if (!m_enabled) {
        logger::Logger::instance()->warning(
            QString("CommandRunner: refused (feature disabled): %1").arg(command));
        complete({Outcome::DisabledByPolicy, 0});
        return;
    }
    const QPointer<CommandRunner> self(this);
    const auto generation = m_generation;
    const auto confirm = m_confirm;
    const bool approved = !confirm || confirm(QString(m_hostname), command);
    if (!self || generation != m_generation)
        return;
    if (!approved) {
        logger::Logger::instance()->info(
            QString("CommandRunner: user denied command: %1").arg(command));
        complete({Outcome::DeniedByUser, 0});
        return;
    }

    QStringList args = splitCommand(command);
    if (args.isEmpty()) {
        logger::Logger::instance()->warning(
            "CommandRunner: empty command after tokenisation, refusing to launch");
        complete({Outcome::StartFailed, 0});
        return;
    }
    const QString program = args.takeFirst();

    if (mode == Mode::NoWait) {
        qint64 pid = 0;
        if (!QProcess::startDetached(program, args, QString(), &pid)) {
            logger::Logger::instance()->warning(
                QString("CommandRunner: startDetached failed: %1").arg(command));
            complete({Outcome::StartFailed, 0});
            return;
        }
        logger::Logger::instance()->info(
            QString("CommandRunner: launched detached pid=%1: %2").arg(pid).arg(command));
        complete({Outcome::Launched, 0});
        return;
    }

    Q_ASSERT(!m_process);
    auto *process = new WaitingProcess(this);
    m_process = process;
    process->setStandardOutputFile(QProcess::nullDevice());
    process->setStandardErrorFile(QProcess::nullDevice());
    process->timeout.setTimerType(Qt::PreciseTimer);
    process->timeout.setSingleShot(true);
    const auto finish = [this, process, command, complete = std::move(complete)](Result result) {
        m_process = nullptr;
        process->timeout.stop();
        process->disconnect(this);
        process->deleteLater();
        if (result.outcome == Outcome::Completed)
            logger::Logger::instance()->info(
                QString("CommandRunner: completed exit=%1: %2").arg(result.exitCode).arg(command));
        else
            logger::Logger::instance()->warning(
                QString("CommandRunner: command failed to start or timed out: %1").arg(command));
        complete(result);
    };
    connect(process, &QProcess::started, this, [this, process] {
        if (process->timeoutOutcome) {
            process->kill();
            return;
        }
        process->timeout.stop();
        if (m_waitTimeoutMs >= 0)
            process->timeout.start(m_waitTimeoutMs);
    });
    connect(&process->timeout, &QTimer::timeout, process, [process] {
        process->timeoutOutcome = process->state() == QProcess::Starting
            ? Outcome::StartFailed : Outcome::TimedOut;
        process->kill();
    });
    connect(process, &QProcess::finished, this, [process, finish](int exitCode) {
        if (process->timeoutOutcome)
            finish({*process->timeoutOutcome, 0});
        else
            finish({Outcome::Completed, exitCode});
    });
    connect(process, &QProcess::errorOccurred, this, [finish](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            finish({Outcome::StartFailed, 0});
    });
    process->timeout.start(5000);
    process->start(program, args);
}

void CommandRunner::cancelWait() {
    ++m_generation;
    if (!m_process)
        return;
    auto *process = static_cast<WaitingProcess *>(std::exchange(m_process, nullptr));
    process->timeout.stop();
    process->disconnect(this);
    if (process->state() == QProcess::NotRunning) {
        process->deleteLater();
    } else {
        // Reap the cancelled child asynchronously even if the tab is closed.
        process->setParent(nullptr);
        connect(process, &QProcess::stateChanged, process, [process](QProcess::ProcessState state) {
            if (state == QProcess::NotRunning)
                process->deleteLater();
        });
        connect(process, &QProcess::started, process, &QProcess::kill);
        process->kill();
    }
}

} // namespace core
