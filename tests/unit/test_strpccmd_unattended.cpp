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
#include "core/ebcdic.h"
#include "session/config.h"
#include "network/tn5250_qt/client/decoder_adapter.h"
#include "ui/rendering/tn5250_command_handler.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include <QApplication>
#include <QFile>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest/QtTest>

using session::PcCommandPolicy;
using ui::rendering::TN5250CommandHandler;
using ui::widgets::Q5250ScreenWidget;

// Regression tests for issue #251: a STRPCCMD alert or prompt is a modal
// dialog shown before ENTER goes back to the host. On an MCP-controlled
// session nobody dismisses it, so the host program and the MCP request that
// ran it hang.
class TestStrpccmdUnattended : public QObject {
    Q_OBJECT

  private slots:
    void init();
    void cleanup();

    void testUnattendedDenyAndAlertShowsNoDialog();
    void testUnattendedPromptShowsNoDialogAndRunsNothing();
    void testAttendedReadOnlyScreenStillAlerts();
    void testUnattendedAllowAlwaysStillRuns();
    void testWaitKeepsEventLoopResponsiveAndRepliesInOrder();
    void testDisconnectDropsPendingReplyAndOldRecords();
    void testPausedDecoderReportsOverflowOnce();
    void testDeferredRepliesAreBounded();

  private:
    // Sends STRPCCMD `command` and returns whether a modal dialog appeared
    // (it is closed after 300 ms so the test never hangs)
    bool runCommand(const QString &command = QStringLiteral("echo hi"));

    Q5250ScreenWidget *m_widget = nullptr;
    TN5250CommandHandler *m_handler = nullptr;
    core::CommandRunner *m_runner = nullptr;
    int m_sent = 0;
};

void TestStrpccmdUnattended::init() {
    m_widget = new Q5250ScreenWidget();
    m_widget->setScreenSize(24, 80);
    m_handler = new TN5250CommandHandler(this);
    m_handler->setDisplayWidget(m_widget);
    m_runner = new core::CommandRunner(this);
    m_handler->setCommandRunner(m_runner);
    m_sent = 0;
    m_handler->setSendToHostCallback([this](const QByteArray &) { ++m_sent; });
}

void TestStrpccmdUnattended::cleanup() {
    delete m_handler;
    delete m_runner;
    delete m_widget;
}

bool TestStrpccmdUnattended::runCommand(const QString &command) {
    bool dialogShown = false;
    QTimer::singleShot(300, this, [&]() {
        if (QWidget *modal = QApplication::activeModalWidget()) {
            dialogShown = true;
            modal->close();
        }
    });
    QByteArray ebcdic;
    for (QChar c : command)
        ebcdic.append(static_cast<char>(core::EBCDIC::charToEBCDIC(c)));
    m_handler->onStrpccmdRequested(true, ebcdic);
    QTest::qWait(400);
    return dialogShown;
}

void TestStrpccmdUnattended::testUnattendedDenyAndAlertShowsNoDialog() {
    m_handler->setUnattended(true);
    m_handler->setPcCommandPolicy(PcCommandPolicy::DenyAndAlert);
    QVERIFY(!runCommand());
    QCOMPARE(m_sent, 1);
}

void TestStrpccmdUnattended::testUnattendedPromptShowsNoDialogAndRunsNothing() {
#ifdef Q_OS_WIN
    QSKIP("uses /usr/bin/touch");
#else
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString marker = dir.filePath(QStringLiteral("ran"));
    m_handler->setUnattended(true);
    m_handler->setPcCommandPolicy(PcCommandPolicy::AllowWithPrompt);
    QVERIFY(!runCommand(QStringLiteral("/usr/bin/touch ") + marker));
    QTest::qWait(300);
    QVERIFY(!QFile::exists(marker));
    QCOMPARE(m_sent, 1);
#endif
}

void TestStrpccmdUnattended::testAttendedReadOnlyScreenStillAlerts() {
    // Read-only is a user setting on an interactive session: the user is
    // there, so the alert is still shown
    m_widget->setReadOnly(true);
    m_handler->setPcCommandPolicy(PcCommandPolicy::DenyAndAlert);
    QVERIFY(runCommand());
    QCOMPARE(m_sent, 1);
}

void TestStrpccmdUnattended::testUnattendedAllowAlwaysStillRuns() {
    // AllowAlways needs no answer: the user's choice still applies
#ifdef Q_OS_WIN
    QSKIP("uses /usr/bin/touch");
#else
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString marker = dir.filePath(QStringLiteral("ran"));
    m_handler->setUnattended(true);
    m_handler->setPcCommandPolicy(PcCommandPolicy::AllowAlways);
    QVERIFY(!runCommand(QStringLiteral("/usr/bin/touch ") + marker));
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(marker), 3000);
    QCOMPARE(m_sent, 1);
#endif
}

#ifndef Q_OS_WIN
static QByteArray displayRecord(const QByteArray &orders) {
    QByteArray data = QByteArray::fromHex("000012a000000400000204110000") + orders;
    data[0] = static_cast<char>(data.size() >> 8);
    data[1] = static_cast<char>(data.size() & 0xff);
    return data;
}

static QByteArray waitCommandRecord(const QByteArray &trailingOrders = {}) {
    QByteArray orders = QByteArray::fromHex("80fcd7c3d6408380a18082");
    for (QChar ch : QStringLiteral("/bin/sleep 1"))
        orders.append(static_cast<char>(core::EBCDIC::charToEBCDIC(ch)));
    return displayRecord(orders + trailingOrders);
}
#endif

void TestStrpccmdUnattended::testWaitKeepsEventLoopResponsiveAndRepliesInOrder() {
#ifdef Q_OS_WIN
    QSKIP("uses /bin/sleep");
#else
    tn5250::client::DecoderAdapter parser;
    m_handler->connectDecoder(&parser);
    m_handler->setPcCommandPolicy(PcCommandPolicy::AllowAlways);
    QStringList events;
    connect(&parser, &tn5250::client::DecoderAdapter::parsingFinished, this,
            [&events] { events.append("record"); });
    m_handler->setSendToHostCallback([&events](const QByteArray &bytes) {
        const int aid = bytes.size() >= 3 ? static_cast<quint8>(bytes[2]) : -1;
        events.append(aid == 0xf1 ? "enter" : aid == 0x00 ? "read" : "unexpected reply");
    });
    QTimer timer;
    timer.setSingleShot(true);
    connect(&timer, &QTimer::timeout, &timer, [&events] { events.append("timer"); });
    timer.start(20);
    QSignalSpy userInput(m_widget, &Q5250ScreenWidget::inputReady);

    parser.parseData(waitCommandRecord(QByteArray::fromHex("0472")) + displayRecord(QByteArray::fromHex("c1")));
    m_widget->processEncodedInput(QByteArray(1, char(0xf1)), true);
    QVERIFY(userInput.isEmpty());
    QCOMPARE(events, QStringList({"record"}));
    QTRY_COMPARE_WITH_TIMEOUT(events.size(), 5, 4000);
    QCOMPARE(events, QStringList({"record", "timer", "enter", "read", "record"}));
#endif
}

void TestStrpccmdUnattended::testDisconnectDropsPendingReplyAndOldRecords() {
#ifdef Q_OS_WIN
    QSKIP("uses /bin/sleep");
#else
    tn5250::client::DecoderAdapter parser;
    m_handler->connectDecoder(&parser);
    m_handler->setPcCommandPolicy(PcCommandPolicy::AllowAlways);
    QSignalSpy parsed(&parser, &tn5250::client::DecoderAdapter::parsingFinished);
    parser.parseData(waitCommandRecord());
    parser.parseData(displayRecord(QByteArray::fromHex("c1")));
    QCOMPARE(parsed.size(), 1);
    m_handler->resetStreamState();
    parser.parseData(displayRecord(QByteArray::fromHex("c2")));
    QCOMPARE(parsed.size(), 2);
    QTest::qWait(100);
    QCOMPARE(m_sent, 0);
#endif
}

void TestStrpccmdUnattended::testPausedDecoderReportsOverflowOnce() {
#ifndef Q_OS_WIN
    tn5250::client::DecoderAdapter parser;
    QSignalSpy overflow(&parser, &tn5250::client::DecoderAdapter::pausedInputOverflow);
    QSignalSpy parsed(&parser, &tn5250::client::DecoderAdapter::parsingFinished);
    parser.pauseInput();
    parser.parseData(QByteArray(3 * 1024 * 1024, 'x'));
    parser.parseData(QByteArray(2 * 1024 * 1024, 'x'));
    parser.resumeInput();
    parser.parseData(displayRecord(QByteArray::fromHex("c1")));
    QCOMPARE(overflow.size(), 1);
    QCOMPARE(parsed.size(), 0);

    parser.discardPausedInput();
    parser.parseData(displayRecord(QByteArray::fromHex("c2")));
    QCOMPARE(parsed.size(), 1);
#else
    QSKIP("uses the Unix command fixture");
#endif
}

void TestStrpccmdUnattended::testDeferredRepliesAreBounded() {
#ifdef Q_OS_WIN
    QSKIP("uses /bin/sleep");
#else
    tn5250::client::DecoderAdapter parser;
    m_handler->connectDecoder(&parser);
    m_handler->setPcCommandPolicy(PcCommandPolicy::AllowAlways);
    QSignalSpy overflow(&parser, &tn5250::client::DecoderAdapter::pausedInputOverflow);
    // Each two-byte Read Screen expands into a 24 x 80 screen image.
    parser.parseData(waitCommandRecord(QByteArray::fromHex("0462").repeated(2600)));
    QCOMPARE(overflow.size(), 1);
    QCOMPARE(m_sent, 0);
    m_handler->resetStreamState();
#endif
}

QTEST_MAIN(TestStrpccmdUnattended)
#include "test_strpccmd_unattended.moc"
