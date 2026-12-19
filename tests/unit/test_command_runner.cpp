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

#include <QEventLoop>
#include <QFile>
#include <QTimer>
#include <QStandardPaths>
#include <QString>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <optional>

using core::CommandRunner;

static CommandRunner::Result runCommand(CommandRunner &runner, const QString &command,
                                        CommandRunner::Mode mode) {
    QEventLoop loop;
    std::optional<CommandRunner::Result> result;
    runner.run(command, mode, [&result, &loop](CommandRunner::Result completed) {
        result = completed;
        loop.quit();
    });
    if (!result) {
        QTimer::singleShot(5000, &loop, &QEventLoop::quit);
        loop.exec();
    }
    if (!result) {
        runner.cancelWait();
        QTest::qFail("Command did not complete", __FILE__, __LINE__);
        return {CommandRunner::Outcome::TimedOut, 0};
    }
    return *result;
}

class TestCommandRunner : public QObject {
    Q_OBJECT

  private slots:
    void testDisabledByDefault();
    void testDisabledRefusesEvenIfConfirmAccepts();
    void testDeniedByUserDoesNotRun();
    void testEnabledAndAllowedRunsCommand();
    void testNoWaitLaunchesDetachedAndReturnsImmediately();
    void testEmptyCommandIsRejected();
    void testWaitTimeout();
    void testUnterminatedQuoteIsRejected();
    void testEmptyQuotedArgumentIsKept();
};

void TestCommandRunner::testDisabledByDefault() {
    CommandRunner runner;
    QVERIFY(!runner.isEnabled());

    bool confirmCalled = false;
    runner.setConfirmCallback([&](const QString &, const QString &) {
        confirmCalled = true;
        return true;
    });

    auto result = runCommand(runner, "/bin/echo hello", CommandRunner::Mode::Wait);
    QCOMPARE(result.outcome, CommandRunner::Outcome::DisabledByPolicy);
    QVERIFY(!confirmCalled);
}

void TestCommandRunner::testDisabledRefusesEvenIfConfirmAccepts() {
    // Defence in depth: even if some upstream code wires a permissive confirm
    // callback, the policy gate must still refuse when the runner is disabled.
    CommandRunner runner;
    runner.setConfirmCallback([](const QString &, const QString &) { return true; });

    auto result = runCommand(runner, "/bin/echo hello", CommandRunner::Mode::NoWait);
    QCOMPARE(result.outcome, CommandRunner::Outcome::DisabledByPolicy);
}

void TestCommandRunner::testDeniedByUserDoesNotRun() {
    CommandRunner runner;
    runner.setEnabled(true);
    bool confirmCalled = false;
    runner.setConfirmCallback([&](const QString &, const QString &) {
        confirmCalled = true;
        return false;
    });

    auto result = runCommand(runner, "/bin/echo hello", CommandRunner::Mode::Wait);
    QCOMPARE(result.outcome, CommandRunner::Outcome::DeniedByUser);
    QVERIFY(confirmCalled);
}

void TestCommandRunner::testEnabledAndAllowedRunsCommand() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString marker = tmp.filePath("ran.txt");

    CommandRunner runner;
    runner.setEnabled(true);
    runner.setConfirmCallback([](const QString &, const QString &) { return true; });

#ifdef Q_OS_WIN
    const QString cmd = QString("cmd /c echo > \"%1\"").arg(marker);
#else
    const QString cmd = QString("/usr/bin/touch \"%1\"").arg(marker);
#endif

    auto result = runCommand(runner, cmd, CommandRunner::Mode::Wait);
    QCOMPARE(result.outcome, CommandRunner::Outcome::Completed);
    QVERIFY2(QFile::exists(marker), "command should have created the marker file");
}

void TestCommandRunner::testNoWaitLaunchesDetachedAndReturnsImmediately() {
    CommandRunner runner;
    runner.setEnabled(true);
    runner.setConfirmCallback([](const QString &, const QString &) { return true; });

    // Use a command that lives long enough for QProcess::startDetached to
    // confirm the launch on every supported platform. macOS Qt 6.11 uses
    // posix_spawn followed by a non-blocking waitpid; sub-millisecond
    // commands like /bin/true can exit before that check and produce a
    // false StartFailed result. A short sleep is reliable everywhere.
#ifdef Q_OS_WIN
    const QString cmd = "ping -n 2 127.0.0.1";
#else
    const QString cmd = "/bin/sleep 1";
#endif

    auto result = runCommand(runner, cmd, CommandRunner::Mode::NoWait);
    QCOMPARE(result.outcome, CommandRunner::Outcome::Launched);
}

void TestCommandRunner::testEmptyCommandIsRejected() {
    CommandRunner runner;
    runner.setEnabled(true);
    runner.setConfirmCallback([](const QString &, const QString &) { return true; });

    auto result = runCommand(runner, "   ", CommandRunner::Mode::Wait);
    QCOMPARE(result.outcome, CommandRunner::Outcome::StartFailed);
}

void TestCommandRunner::testUnterminatedQuoteIsRejected() {
    // STRPCCMD payloads come from the host; a malformed command like
    //   prog "arg1 arg2                        (missing closing quote)
    // must be refused rather than silently re-tokenised. The intended
    // command `prog "arg1" arg2` tokenises to ["prog", "arg1", "arg2"]
    // (3 tokens), but the malformed form absorbs the would-be token
    // boundary into the quoted span and yields ["prog", "arg1 arg2"]
    // (2 tokens). The runner cannot tell whether the merged form is
    // what the host intended, so it refuses every unterminated-quote
    // input with a clear log line.
    CommandRunner runner;
    runner.setEnabled(true);
    runner.setConfirmCallback([](const QString &, const QString &) { return true; });

    auto result = runCommand(runner, "prog \"arg1 arg2", CommandRunner::Mode::Wait);
    QCOMPARE(result.outcome, CommandRunner::Outcome::StartFailed);
}

// Issue #275: an empty quoted argument was dropped, shifting the ones after it
void TestCommandRunner::testEmptyQuotedArgumentIsKept() {
#ifdef Q_OS_WIN
    QSKIP("needs /bin/sh");
#else
    CommandRunner runner;
    runner.setEnabled(true);
    runner.setConfirmCallback([](const QString &, const QString &) { return true; });
    // The shell exits with its argument count: "" and x make 2
    auto result = runCommand(runner, "/bin/sh -c \"exit $#\" sh \"\" x", CommandRunner::Mode::Wait);
    QCOMPARE(result.outcome, CommandRunner::Outcome::Completed);
    QCOMPARE(result.exitCode, 2);
#endif
}

void TestCommandRunner::testWaitTimeout() {
#ifdef Q_OS_WIN
    QSKIP("uses /bin/sleep");
#else
    CommandRunner runner;
    runner.setEnabled(true);
    runner.setWaitTimeoutMs(50);
    const auto result = runCommand(runner, "/bin/sleep 1", CommandRunner::Mode::Wait);
    QCOMPARE(result.outcome, CommandRunner::Outcome::TimedOut);
#endif
}

QTEST_MAIN(TestCommandRunner)
#include "test_command_runner.moc"
