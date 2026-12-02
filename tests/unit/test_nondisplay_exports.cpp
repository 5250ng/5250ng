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

#include "core/ebcdic.h"
#include "logger/logger.h"
#include "mcp/McpSessionRegistry.h"
#include "mcp/McpToolHandler.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include "ui/widgets/Q5250ScreenWidget/screen_buffer.h"
#include "ui/widgets/Q5250ScreenWidget/screen_buffer_adapter.h"
#include <QClipboard>
#include <QJsonArray>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QtTest/QtTest>

using ui::widgets::Q5250ScreenWidget;

// Regression tests for issue #381 (part of #242): MCP screen tools and
// 5250Script screen reads returned the characters of non-display cells,
// such as a typed password, which the screen itself does not show.
class TestNonDisplayExports : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }
    void init();
    void cleanup();

    void testMcpReadersBlankNonDisplayCells_data();
    void testMcpReadersBlankNonDisplayCells();
    void testFindTextSkipsNonDisplayCells();
    void testScriptReadsBlankNonDisplayCells();
    void testHostStillGetsFieldData();
    void testClipboardExportsBlankNonDisplayCells();
    void testWordAndSingleCellSelection();
    void typedSecretIsAbsentFromDiagnostics();

  private:
    QString call(const QString &tool, QJsonObject args);

    Q5250ScreenWidget *m_widget = nullptr;
    mcp::McpSessionRegistry *m_registry = nullptr;
    mcp::McpToolHandler *m_handler = nullptr;
};

static const QString kSessionId = QStringLiteral("test-session");

void TestNonDisplayExports::init() {
    m_widget = new Q5250ScreenWidget();
    m_widget->setScreenSize(24, 80);
    m_registry = new mcp::McpSessionRegistry();
    m_handler = new mcp::McpToolHandler(m_registry);
    mcp::McpSessionInfo info;
    info.sessionId = kSessionId;
    m_registry->addSession(info);
    m_registry->setDisplayWidget(kSessionId, m_widget);

    // "Password" label, then a non-display input field at row 5 col 20
    // holding a typed password
    auto *buf = m_widget->screenBuffer();
    const QString label = QStringLiteral("Password");
    for (int i = 0; i < label.size(); ++i)
        buf->writeChar(4, 5 + i, core::EBCDIC::charToEBCDIC(label[i]));
    buf->setField(4, 20, 10, false);
    ui::widgets::CellAttributes hidden;
    hidden.nonDisplay = true;
    const QString secret = QStringLiteral("SECRET");
    for (int i = 0; i < 10; ++i)
        buf->writeChar(4, 20 + i, i < secret.size() ? core::EBCDIC::charToEBCDIC(secret[i]) : 0x00,
                       hidden);
}

void TestNonDisplayExports::cleanup() {
    delete m_handler;
    delete m_registry;
    delete m_widget;
}

QString TestNonDisplayExports::call(const QString &tool, QJsonObject args) {
    args["session_id"] = kSessionId;
    const QJsonObject result = m_handler->callTool(tool, args);
    return result.value("content").toArray().at(0).toObject().value("text").toString();
}

void TestNonDisplayExports::testMcpReadersBlankNonDisplayCells_data() {
    QTest::addColumn<QString>("tool");
    QTest::addColumn<QJsonObject>("args");
    QTest::newRow("read_screen") << "read_screen" << QJsonObject{};
    QTest::newRow("read_line") << "read_line" << QJsonObject{{"row", 4}};
    QTest::newRow("read_region")
        << "read_region" << QJsonObject{{"row", 4}, {"col", 0}, {"numRows", 1}, {"numCols", 40}};
    QTest::newRow("get_field_at") << "get_field_at" << QJsonObject{{"row", 4}, {"col", 20}};
}

void TestNonDisplayExports::testMcpReadersBlankNonDisplayCells() {
    QFETCH(QString, tool);
    QFETCH(QJsonObject, args);
    const QString text = call(tool, args);
    QVERIFY2(!text.contains(QStringLiteral("SECRET")), qPrintable(text));
    if (tool != QStringLiteral("get_field_at"))
        QVERIFY2(text.contains(QStringLiteral("Password")), qPrintable(text)); // visible text kept
}

void TestNonDisplayExports::testFindTextSkipsNonDisplayCells() {
    QVERIFY(!call(QStringLiteral("find_text"), {{"text", "SECRET"}}).contains(QStringLiteral("row")));
}

void TestNonDisplayExports::testScriptReadsBlankNonDisplayCells() {
    // Scripts run from the Scripts menu and through run_5250script read here
    core::scripting::ScreenBufferAdapter adapter(m_widget);
    QVERIFY(!adapter.readText(4, 20, 10).contains(QStringLiteral("SECRET")));
    QVERIFY(!adapter.readFieldText(4, 20).contains(QStringLiteral("SECRET")));
    QVERIFY(adapter.readText(4, 5, 8) == QStringLiteral("Password"));
}

void TestNonDisplayExports::testHostStillGetsFieldData() {
    // The field data sent to the host is the raw value: the password itself
    auto *buf = m_widget->screenBuffer();
    const QByteArray raw = buf->getFieldData(buf->getField(4, 20));
    QVERIFY(core::EBCDIC::ebcdicToString(raw).startsWith(QStringLiteral("SECRET")));
}

void TestNonDisplayExports::testClipboardExportsBlankNonDisplayCells() {
    auto *buffer = m_widget->screenBuffer();
    buffer->setField(4, 33, 5, false);
    buffer->setField(6, 20, 5, false);
    for (const QPoint cell : {QPoint(33, 4), QPoint(20, 6)})
        buffer->writeChar(cell.y(), cell.x(), core::EBCDIC::charToEBCDIC(QLatin1Char('V')));

    auto *clipboard = QApplication::clipboard();
    m_widget->copyScreen();
    const QStringList screenLines = clipboard->text().split(QLatin1Char('\n'));
    QCOMPARE(screenLines.size(), 24);
    QCOMPARE(screenLines.at(4).size(), 80);
    QCOMPARE(screenLines.at(4).mid(5, 8), QStringLiteral("Password"));
    QCOMPARE(screenLines.at(4).mid(20, 10), QString(10, QLatin1Char(' ')));

    m_widget->copyFieldsAsTable();
    QCOMPARE(clipboard->text(), QStringLiteral("\tV\nV\t"));
    QCOMPARE(buffer->getFieldData(buffer->getField(4, 20)).left(6),
             core::EBCDIC::stringToEBCDIC("SECRET"));
}

void TestNonDisplayExports::testWordAndSingleCellSelection() {
    m_widget->setGridMode(ui::themes::TerminalTheme::Wide);
    m_widget->resize(800, 480);
    m_widget->show();
    QCoreApplication::processEvents();
    auto position = [&](int row, int col) {
        return QPoint(qRound((col + 0.5) * m_widget->cellWidthF()),
                      qRound((row + 0.5) * m_widget->cellHeightF()));
    };
    auto *clipboard = QApplication::clipboard();
    QTest::mouseDClick(m_widget, Qt::LeftButton, Qt::NoModifier, position(4, 7));
    m_widget->copySelection();
    QCOMPARE(clipboard->text(), QStringLiteral("Password"));

    QTest::mouseClick(m_widget, Qt::LeftButton, Qt::AltModifier, position(4, 5));
    m_widget->copySelection();
    QCOMPARE(clipboard->text(), QStringLiteral("P"));

    QTest::mouseClick(m_widget, Qt::LeftButton, Qt::AltModifier, position(4, 20));
    m_widget->copySelection();
    QCOMPARE(clipboard->text(), QStringLiteral(" "));

    const auto from = position(4, 6);
    const auto to = position(4, 5);
    QTest::mousePress(m_widget, Qt::LeftButton, Qt::AltModifier, from);
    QMouseEvent move(QEvent::MouseMove, to, m_widget->mapToGlobal(to), Qt::NoButton,
                     Qt::LeftButton, Qt::AltModifier);
    QCoreApplication::sendEvent(m_widget, &move);
    QTest::mouseRelease(m_widget, Qt::LeftButton, Qt::AltModifier, to);
    m_widget->copySelection();
    QCOMPARE(clipboard->text(), QStringLiteral("Pa"));
}

void TestNonDisplayExports::typedSecretIsAbsentFromDiagnostics() {
    auto *log = logger::Logger::instance();
    const auto previousLevel = log->logLevel();
    const auto restoreLevel = qScopeGuard([&] { log->setLogLevel(previousLevel); });
    log->setLogLevel(logger::LogLevel::Debug);
    m_widget->moveCursor(4, 20);
    m_widget->setKeyboardState(ui::widgets::KeyboardState::Unlocked);
    const QString secret = QStringLiteral("mockinput");
    QKeyEvent key(QEvent::KeyPress, Qt::Key_M, Qt::NoModifier, secret);
    QCoreApplication::sendEvent(m_widget, &key);

    const QString diagnostics = log->recentLogs().join('\n');
    QVERIFY(diagnostics.contains(QStringLiteral("character input length=9")));
    QVERIFY(!diagnostics.contains(secret));
    QVERIFY(!diagnostics.contains(QStringLiteral("key=0x4d")));
}

QTEST_MAIN(TestNonDisplayExports)
#include "test_nondisplay_exports.moc"
