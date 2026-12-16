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

#include "agent/provider.h"
#include "agent/config.h"
#include "agent/tool_definitions.h"
#include "core/ebcdic.h"
#include "core/keyboard_mapping.h"
#include "core/macro_to_script.h"
#include "core/macro_recorder.h"
#include "ui/themes/color_contrast.h"
#include "ui/themes/manager.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include "ui/widgets/QAgentPanelWidget/QAgentPanelWidget.h"
#include <QAbstractTextDocumentLayout>
#include <QClipboard>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTextBrowser>
#include <QTextTable>
#include <QTextLayout>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest/QtTest>
#include <filesystem>

// Records the tool results the panel sends; nothing goes on the network
class FakeProvider : public agent::Provider {
  public:
    QList<agent::ToolResult> results;
    QString id() const override { return QStringLiteral("fake"); }
    QString displayName() const override { return QStringLiteral("Fake"); }
    QStringList availableModels() const override { return {}; }
    void sendMessage(const QString &, const QString &) override {}
    void sendToolResult(const agent::ToolResult &r) override { results << r; }
    void clearHistory() override {}
    void cancel() override {}
    bool isConfigured() const override { return true; }
    void setApiKey(const QString &) override {}
    void setModel(const QString &) override {}
    QString apiKey() const override { return {}; }
    QString model() const override { return {}; }
};

using ui::widgets::KeyboardState;

// Regression tests for issue #262: the agent panel's send_keys, type_text
// and file tools lacked the MCP handlers' fixes, so model text could break
// or inject 5250Script, UP/DOWN/LEFT/RIGHT were rejected, and file writes
// were translated and unchecked.
class TestAgentToolEscaping : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }
    void init();
    void cleanup();

    void typeTextIsTypedLiterally();
    void hostLockedInputFailsTheTool();
    void inputBecomingErrorLockedFailsTheScript_data();
    void inputBecomingErrorLockedFailsTheScript();
    void recoversFromOperatorError_data();
    void recoversFromOperatorError();
    void sendsAttentionAndHelpOnAnErrorLockedKeyboard();
    void sendKeysQuotedTextAndArrowKeys();
    void logicalKeysIgnoreDesktopRemapping();
    void sendKeysTextCanContainQuotes();
    void sendKeysPreservesTrailingBackslashBeforeCharacterKey();
    void sendKeysRejectsMalformedBareItems();
    void writeFileIsByteExact();
    void fileApprovalShowsAbsoluteTargetAndFullContent();
    void creationApprovalCannotOverwriteAnExistingFile();
    void danglingFileDestinationIsRefused();
    void scriptPreviewPreservesWhitespace();
    void runScriptRequiresAStatement();
    void scriptPreviewKeepsReadableTokenColors();
    void keyboardCanCopyExactScriptText();
    void writeFileWithoutContentIsRefused();
    void typeTextNewlineDoesNotInjectStatements();
    void waitForTextMatchesLiterally();
    void fileReadsAndListingsAskBeforeSendingData();
    void allowedFoldersAreCheckedBeforeAndAfterApproval();
    void refusesUnavailableProviderTools_data();
    void refusesUnavailableProviderTools();

  private:
    // Sends a tool call, approves it (Run Script / Accept) and waits for its result
    agent::ToolResult runTool(const QString &name, const QJsonObject &args);
    QString fieldText() const;

    ui::widgets::Q5250ScreenWidget *m_screen = nullptr;
    ui::widgets::QAgentPanelWidget *m_panel = nullptr;
    FakeProvider *m_provider = nullptr;
    int m_callNo = 0;
};

void TestAgentToolEscaping::init() {
    m_screen = new ui::widgets::Q5250ScreenWidget();
    m_screen->setScreenSize(24, 80);
    m_screen->setKeyboardState(KeyboardState::Unlocked);
    auto *buf = m_screen->screenBuffer();
    buf->setField(4, 2, 40, false);
    buf->setField(5, 2, 40, false);
    m_screen->moveCursor(5, 2);
    m_panel = new ui::widgets::QAgentPanelWidget();
    m_provider = new FakeProvider();
    m_panel->setProvider(m_provider);
    m_panel->setDisplayWidget(m_screen);
    m_panel->setTerminalConnected(true);
}

void TestAgentToolEscaping::cleanup() {
    delete m_panel;
    delete m_provider;
    delete m_screen;
}

agent::ToolResult TestAgentToolEscaping::runTool(const QString &name, const QJsonObject &args) {
    agent::ToolCall call;
    call.id = QStringLiteral("toolu_%1").arg(++m_callNo);
    call.name = name;
    call.arguments = QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact));
    const int before = m_provider->results.size();
    emit m_provider->toolCallReceived(call);
    for (QPushButton *b : m_panel->findChildren<QPushButton *>()) {
        static const QStringList approve = {"Run Script", "Type Text", "Send Keys", "Write File"};
        if (approve.contains(b->text()) && b->isEnabled()) {
            b->click();
            break;
        }
    }
    [&]() { QTRY_VERIFY_WITH_TIMEOUT(m_provider->results.size() > before, 5000); }();
    return m_provider->results.size() > before ? m_provider->results.last() : agent::ToolResult{};
}

QString TestAgentToolEscaping::fieldText() const {
    QString t;
    for (int c = 2; c < 42; ++c) {
        const uint8_t ch = m_screen->screenBuffer()->character(5, c);
        t += (ch == 0x00) ? QChar(' ') : core::EBCDIC::ebcdicToChar(ch);
    }
    while (t.endsWith(' ')) t.chop(1);
    return t;
}

void TestAgentToolEscaping::refusesUnavailableProviderTools_data() {
    QTest::addColumn<QString>("name");
    QTest::addColumn<bool>("enabled");
    QTest::newRow("unknown") << QStringLiteral("unknown_sample_tool") << true;
    QTest::newRow("disabled script") << agent::kToolRunScript << false;
    QTest::newRow("disabled immediate tool") << agent::kToolGetScreenSize << false;
}

void TestAgentToolEscaping::refusesUnavailableProviderTools() {
    QFETCH(QString, name);
    QFETCH(bool, enabled);
    auto &config = agent::AgentConfig::instance();
    const auto previous = config.toolConfig(name);
    const bool previousAutoAccept = config.autoAcceptToolCalls();
    const auto restore = qScopeGuard([&] {
        config.setToolConfig(name, previous);
        config.setAutoAcceptToolCalls(previousAutoAccept);
    });
    auto toolConfig = previous;
    toolConfig.enabled = enabled;
    config.setToolConfig(name, toolConfig);
    config.setAutoAcceptToolCalls(true);

    const QJsonObject arguments{{"script", QStringLiteral("SET $UNUSED \"sample\"")}};
    emit m_provider->toolCallReceived({"rejected-call", name,
        QString::fromUtf8(QJsonDocument(arguments).toJson()), {}});
    QCOMPARE(m_provider->results.size(), 1);
    QCOMPARE(m_provider->results.first().toolCallId, QStringLiteral("rejected-call"));
    QVERIFY(!m_provider->results.first().success);
    auto *transcript = m_panel->findChild<QTextBrowser *>();
    QVERIFY(transcript);
    QVERIFY(transcript->toPlainText().contains("This tool is unavailable"));
    QVERIFY(!transcript->toPlainText().contains("$UNUSED"));
}

void TestAgentToolEscaping::typeTextIsTypedLiterally() {
    // A quote, a backslash (C:\new would become a newline) and a variable
    const QString text = QStringLiteral("a\"b C:\\new $HOME");
    const agent::ToolResult r = runTool(agent::kToolTypeText, {{"text", text}});
    QVERIFY2(r.success, qPrintable(r.output));
    QCOMPARE(fieldText(), text);
}

void TestAgentToolEscaping::hostLockedInputFailsTheTool() {
    m_screen->setKeyboardState(KeyboardState::Locked);
    const auto result = runTool(agent::kToolTypeText, {{"text", "READY"}});
    QVERIFY(!result.success);
    QVERIFY(result.output.contains("locked by the host"));
    QVERIFY(result.output.contains("Input was not sent"));
    QVERIFY(fieldText().isEmpty());
}

void TestAgentToolEscaping::inputBecomingErrorLockedFailsTheScript_data() {
    QTest::addColumn<QString>("action");
    QTest::newRow("type") << QString("TYPE \"should not be typed\"");
    QTest::newRow("aid") << QString("PRESS ENTER");
}

void TestAgentToolEscaping::inputBecomingErrorLockedFailsTheScript() {
    QFETCH(QString, action);
    QTimer::singleShot(20, m_screen, [this] {
        m_screen->setKeyboardState(KeyboardState::ErrorLocked);
    });
    QSignalSpy sent(m_screen, &ui::widgets::Q5250ScreenWidget::inputReady);
    const auto result = runTool(agent::kToolRunScript,
        {{"script", "WAIT 80\n" + action + "\n"}});
    QVERIFY(!result.success);
    QVERIFY(result.output.contains("keyboard is in an error state"));
    QVERIFY(result.output.contains("Press ESC (Error Reset)"));
    QVERIFY(fieldText().isEmpty());
    QCOMPARE(sent.count(), 0);
}

void TestAgentToolEscaping::recoversFromOperatorError_data() {
    QTest::addColumn<QString>("tool");
    QTest::addColumn<QJsonObject>("arguments");
    QTest::newRow("send_keys ESCAPE") << agent::kToolSendKeys << QJsonObject{{"keys", "ESCAPE"}};
    QTest::newRow("script PRESS ESC") << agent::kToolRunScript << QJsonObject{{"script", "PRESS ESC"}};
}

void TestAgentToolEscaping::recoversFromOperatorError() {
    QFETCH(QString, tool);
    QFETCH(QJsonObject, arguments);
    m_screen->moveCursor(0, 0);
    QTest::keyClick(m_screen, Qt::Key_A);
    QCOMPARE(m_screen->operatorErrorCode(), 5);
    QCOMPARE(m_screen->keyboardState(), KeyboardState::ErrorLocked);

    const auto rejected = runTool(agent::kToolSendKeys, {{"keys", "ENTER"}});
    QVERIFY(!rejected.success);
    QVERIFY(rejected.output.contains("Press ESC (Error Reset)"));
    QVERIFY(rejected.output.contains("Operator error 0005"));
    const auto cursor = m_screen->screenBuffer()->cursorPosition();
    const auto move = runTool(agent::kToolSendKeys, {{"keys", "RIGHT"}});
    QVERIFY(!move.success);
    QCOMPARE(m_screen->screenBuffer()->cursorPosition(), cursor);

    const auto reset = runTool(tool, arguments);
    QVERIFY2(reset.success, qPrintable(reset.output));
    QCOMPARE(m_screen->keyboardState(), KeyboardState::Unlocked);
    QCOMPARE(m_screen->operatorErrorCode(), 0);
    m_screen->moveCursor(5, 2);
    const auto typed = runTool(agent::kToolTypeText, {{"text", "after reset"}});
    QVERIFY2(typed.success, qPrintable(typed.output));
    QCOMPARE(fieldText(), QString("after reset"));
}

void TestAgentToolEscaping::sendsAttentionAndHelpOnAnErrorLockedKeyboard() {
    m_screen->moveCursor(0, 0);
    QTest::keyClick(m_screen, Qt::Key_A);
    QCOMPARE(m_screen->operatorErrorCode(), 5);

    QSignalSpy help(m_screen, &ui::widgets::Q5250ScreenWidget::operatorHelpRequested);
    QSignalSpy attention(m_screen, &ui::widgets::Q5250ScreenWidget::attentionRequested);
    const auto hostUnlock = [this] {
        QTimer::singleShot(0, m_screen, [this] { m_screen->setKeyboardState(KeyboardState::Unlocked); });
    };
    connect(m_screen, &ui::widgets::Q5250ScreenWidget::attentionRequested, m_screen, hostUnlock);

    auto result = runTool(agent::kToolSendKeys, {{"keys", "HELP"}});
    QVERIFY2(result.success, qPrintable(result.output));
    QCOMPARE(help.size(), 1);
    QCOMPARE(help.first().first().toByteArray(), QByteArray::fromHex("0005"));
    QCOMPARE(m_screen->keyboardState(), KeyboardState::ErrorLocked);
    QVERIFY(!runTool(agent::kToolSendKeys, {{"keys", "ENTER"}}).success);

    result = runTool(agent::kToolRunScript, {{"script", "PRESS HELP\nPRESS ESC"}});
    QVERIFY2(result.success, qPrintable(result.output));
    QCOMPARE(m_screen->keyboardState(), KeyboardState::Unlocked);

    QTest::keyClick(m_screen, Qt::Key_A);
    QCOMPARE(m_screen->keyboardState(), KeyboardState::ErrorLocked);
    result = runTool(agent::kToolSendKeys, {{"keys", "ATTN"}});
    QVERIFY2(result.success, qPrintable(result.output));
    QCOMPARE(attention.size(), 1);
}

void TestAgentToolEscaping::sendKeysQuotedTextAndArrowKeys() {
    // The keys string is "x\y" UP: the quoted text holds two backslashes
    const agent::ToolResult r = runTool(agent::kToolSendKeys, {{"keys", "\"x\\\\y\" UP"}});
    QVERIFY2(r.success, qPrintable(r.output));
    QCOMPARE(fieldText(), QStringLiteral("x\\\\y"));
    QCOMPARE(m_screen->screenBuffer()->cursorPosition().y(), 4); // UP moved the cursor
}

void TestAgentToolEscaping::sendKeysTextCanContainQuotes() {
    m_screen->screenBuffer()->setField(7, 2, 8, false);
    const auto keys = QStringLiteral(R"keys("a\"b\\" TAB)keys");
    const auto result = runTool(agent::kToolSendKeys, {{"keys", keys}});
    QVERIFY2(result.success, qPrintable(result.output));
    QCOMPARE(fieldText(), QStringLiteral("a\"b\\"));
    QCOMPARE(m_screen->screenBuffer()->cursorPosition(), QPoint(2, 7));
}

void TestAgentToolEscaping::sendKeysPreservesTrailingBackslashBeforeCharacterKey() {
    const auto legacy = QStringLiteral(R"keys("C:\" KEY_É)keys");
    const auto result = runTool(agent::kToolSendKeys, {{"keys", legacy}});
    QVERIFY2(result.success, qPrintable(result.output));
    QCOMPARE(fieldText(), QStringLiteral("C:\\É"));
}

void TestAgentToolEscaping::sendKeysRejectsMalformedBareItems() {
    const auto before = m_screen->screenBuffer()->cursorPosition();
    m_screen->screenBuffer()->setField(7, 2, 8, false);
    const auto result = runTool(agent::kToolSendKeys, {{"keys", QStringLiteral("TAB\"never")}});
    QVERIFY(!result.success);
    QVERIFY(result.output.contains("Unknown key"));
    QCOMPARE(m_screen->screenBuffer()->cursorPosition(), before);
    const auto invalidOption = runTool(agent::kToolSendKeys, {{"keys", "TAB"}, {"escape_quotes", "true"}});
    QVERIFY(!invalidOption.success);
    QCOMPARE(m_screen->screenBuffer()->cursorPosition(), before);
}

void TestAgentToolEscaping::logicalKeysIgnoreDesktopRemapping() {
    auto &mapping = core::KeyboardMapping::instance();
    const auto original = mapping.allBindings();
    const auto restore = qScopeGuard([&] { mapping.replaceAllBindings(original); });
    mapping.setBinding({Qt::Key_F5, Qt::NoModifier}, core::MappedAction::PF3);
    mapping.setBinding({Qt::Key_Tab, Qt::NoModifier}, core::MappedAction::Home);
    m_screen->screenBuffer()->setField(7, 2, 8, false);
    QSignalSpy aids(m_screen, &ui::widgets::Q5250ScreenWidget::aidKeyRecorded);
    core::MacroRecorder recorder;
    connect(m_screen, &ui::widgets::Q5250ScreenWidget::keyRecorded, &recorder,
        [&recorder](int key, Qt::KeyboardModifiers mods, const QString &text) {
            recorder.recordKeyPress(key, mods, text);
        });
    connect(m_screen, &ui::widgets::Q5250ScreenWidget::logicalKeyRecorded, &recorder,
        [&recorder](core::MappedAction action) { recorder.recordKeyPress(0, Qt::NoModifier, {}, action); });
    connect(m_screen, &ui::widgets::Q5250ScreenWidget::aidKeyRecorded, &recorder, &core::MacroRecorder::recordAIDKey);
    recorder.startRecording();
    connect(m_screen, &ui::widgets::Q5250ScreenWidget::inputReady, this, [this] {
        QTimer::singleShot(0, m_screen, [this] { m_screen->setKeyboardState(KeyboardState::Unlocked); });
    });
    const auto result = runTool(agent::kToolSendKeys, {{"keys", "TAB F5"}});
    QVERIFY2(result.success, qPrintable(result.output));
    QCOMPARE(m_screen->screenBuffer()->cursorPosition(), QPoint(2, 7));
    QCOMPARE(aids.size(), 1);
    QCOMPARE(aids.first().first().toUInt(), 0x35u);
    const auto macro = core::Macro::fromJson(recorder.finishRecording("Agent keys").toJson());
    const auto script = core::macroToScript(macro);
    QVERIFY(script.contains("MOVE CURSOR AT NEXT INPUTFIELD"));
    QCOMPARE(script.count("PRESS F5"), 1);
    QVERIFY(!script.contains("PRESS HOME"));

    QTest::keyClick(m_screen, Qt::Key_F5);
    QCOMPARE(aids.size(), 2);
    QCOMPARE(aids.last().first().toUInt(), 0x33u);
}

void TestAgentToolEscaping::writeFileIsByteExact() {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("out.txt"));
    const QString content = QStringLiteral("line1\n  line  two\n");
    const agent::ToolResult r = runTool(agent::kToolWriteFile, {{"path", path}, {"content", content}});
    QVERIFY2(r.success, qPrintable(r.output));
    QFile f(path);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QCOMPARE(f.readAll(), content.toUtf8()); // no CRLF translation on Windows
    auto *transcript = m_panel->findChild<QTextBrowser *>();
    QVERIFY(transcript);
    QVERIFY(!transcript->toPlainText().contains(content.chopped(1)));
    emit transcript->anchorClicked(QUrl("toggle:0"));
    QVERIFY(transcript->toPlainText().contains(content.chopped(1)));
}

void TestAgentToolEscaping::creationApprovalCannotOverwriteAnExistingFile() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath("new.txt");
    const QJsonObject arguments{{"path", path}, {"content", "approved text"}};
    emit m_provider->toolCallReceived({"pending-create", agent::kToolWriteFile,
        QString::fromUtf8(QJsonDocument(arguments).toJson()), {}});
    QVERIFY(m_provider->results.isEmpty());
    auto *transcript = m_panel->findChild<QTextBrowser *>();
    QVERIFY(transcript);
    QVERIFY(transcript->toPlainText().contains("Create new file."));

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("other writer"), qint64(12));
    file.close();
    for (auto *button : m_panel->findChildren<QPushButton *>()) {
        if (button->text() == "Write File")
            button->click();
    }
    QCOMPARE(m_provider->results.size(), 1);
    QVERIFY(!m_provider->results.first().success);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("other writer"));
}

void TestAgentToolEscaping::fileApprovalShowsAbsoluteTargetAndFullContent() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString earlierDirectory = QDir::currentPath();
    QVERIFY(QDir::setCurrent(directory.path()));
    const auto restoreDirectory = qScopeGuard([&] { QDir::setCurrent(earlierDirectory); });
    const QDir approvedDirectory = QDir::current();
    QFile existing("existing  notes.txt");
    QVERIFY(existing.open(QIODevice::WriteOnly));
    QCOMPARE(existing.write("original"), qint64(8));
    existing.close();

    const QString content = QString("a detailed line of content with  two spaces\n").repeated(20)
        + "full-content-marker";
    agent::ToolCall call;
    call.id = "preview";
    call.name = agent::kToolWriteFile;
    call.arguments = QString::fromUtf8(QJsonDocument(
        QJsonObject{{"path", "existing  notes.txt"}, {"content", content}}).toJson());
    emit m_provider->toolCallReceived(call);
    auto *transcript = m_panel->findChild<QTextBrowser *>();
    QVERIFY(transcript);
    auto *doc = transcript->document();
    const QString shownPath = approvedDirectory.filePath("existing  notes.txt");
    QVERIFY(transcript->toPlainText().contains(shownPath));
    const auto *pendingBox = doc->find(shownPath).currentTable();
    QVERIFY(pendingBox);
    QCOMPARE(doc->find("Overwrite existing file (8 bytes).").currentTable(), pendingBox);
    QVERIFY(!transcript->toPlainText().contains("full-content-marker"));
    emit transcript->anchorClicked(QUrl("toggle:0"));
    QVERIFY(transcript->toPlainText().contains(content));
    QCOMPARE(doc->find("full-content-marker").currentTable(), doc->find(shownPath).currentTable());
    QVERIFY(transcript->toHtml().contains("agent-icon:/copy.svg"));
    QVERIFY(m_provider->results.isEmpty());
    QTemporaryDir other;
    QVERIFY(other.isValid() && QDir::setCurrent(other.path()));
    for (auto *button : m_panel->findChildren<QPushButton *>()) {
        if (button->text() == "Write File")
            button->click();
    }
    QCOMPARE(m_provider->results.size(), 1);
    QVERIFY(m_provider->results.first().success);
    QVERIFY(!QFileInfo::exists(other.filePath("existing  notes.txt")));
    QFile written(approvedDirectory.filePath("existing  notes.txt"));
    QVERIFY(written.open(QIODevice::ReadOnly));
    QCOMPARE(written.readAll(), content.toUtf8());
    QVERIFY(!transcript->toPlainText().contains("File written:"));
    QVERIFY(!transcript->toPlainText().contains("full-content-marker"));
    QVERIFY(QDir::setCurrent(approvedDirectory.path()));

    call.arguments = QString::fromUtf8(QJsonDocument(
        QJsonObject{{"path", "new  parent/nested/file.txt"}, {"content", "new"}}).toJson());
    emit m_provider->toolCallReceived(call);
    const QString preview = transcript->toPlainText();
    QVERIFY(preview.contains("Create directory: " + approvedDirectory.filePath("new  parent")));
    QVERIFY(preview.contains("Create directory: " + approvedDirectory.filePath("new  parent/nested")));
    QVERIFY(!QFileInfo::exists(approvedDirectory.filePath("new  parent")));
}

void TestAgentToolEscaping::danglingFileDestinationIsRefused() {
#ifdef Q_OS_WIN
    QSKIP("Creating Windows symbolic links requires developer mode or elevated privileges.");
#else
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString absentTarget = directory.filePath("missing.txt");
    const QString link = directory.filePath("alias.txt");
    std::error_code error;
    std::filesystem::create_symlink(QFile::encodeName(absentTarget).constData(),
                                    QFile::encodeName(link).constData(), error);
    QVERIFY(!error);

    agent::ToolCall call;
    call.id = "unresolved-link";
    call.name = agent::kToolWriteFile;
    call.arguments = QString::fromUtf8(QJsonDocument(
        QJsonObject{{"path", link}, {"content", "new"}}).toJson());
    emit m_provider->toolCallReceived(call);
    QCOMPARE(m_provider->results.size(), 1);
    QVERIFY(!m_provider->results.first().success);
    QVERIFY(m_provider->results.first().output.contains("unresolved symbolic link"));
    QVERIFY(!QFileInfo::exists(absentTarget));
#endif
}

void TestAgentToolEscaping::runScriptRequiresAStatement() {
    const auto rejected = runTool(agent::kToolRunScript, {{"script", "# comment only\n  "}});
    QVERIFY(!rejected.success);
    QVERIFY(rejected.output.contains("at least one statement"));
    const auto accepted = runTool(agent::kToolRunScript, {{"script", "# comment\nWAIT 1"}});
    QVERIFY2(accepted.success, qPrintable(accepted.output));
}

void TestAgentToolEscaping::scriptPreviewPreservesWhitespace() {
    const QStringList lines{"IF 1 == 1", {},
        QStringLiteral("    ABORT \"x  y <& %1\"").arg(QString(QChar::ParagraphSeparator) + QStringLiteral("long ").repeated(16)), "ENDIF"};
    const QString script = lines.at(0) + "\r\n\r" + lines.at(2) + "\n" + lines.at(3);
    m_panel->resize(300, 360);
    m_panel->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_panel));
    agent::ToolCall call;
    call.id = "script-preview";
    call.name = agent::kToolRunScript;
    call.arguments = QString::fromUtf8(QJsonDocument(QJsonObject{{"script", script}}).toJson());
    emit m_provider->toolCallReceived(call);
    auto *transcript = m_panel->findChild<QTextBrowser *>();
    QVERIFY(transcript);
    auto *doc = transcript->document();
    const auto code = doc->find("ABORT");
    auto *area = code.currentTable();
    QVERIFY(area);
    QCOMPARE(area->cellAt(0, 0).format().toTableCellFormat().topBorder(), qreal(1));
    QCOMPARE(area->cellAt(0, 0).format().toTableCellFormat().rightBorder(), qreal(1));
    const auto *box = qobject_cast<QTextTable *>(area->parentFrame());
    QVERIFY(box);
    QVERIFY(area->format().background().color().value() < box->format().background().color().value());
    QCOMPARE(area->columns(), 2);
    QCOMPARE(area->rows(), lines.size());
    for (int line = 0; line < lines.size(); ++line) {
        const auto number = area->cellAt(line, 0).firstCursorPosition();
        QCOMPARE(number.block().text(), QString::number(line + 1));
        QVERIFY(number.blockFormat().alignment() & Qt::AlignRight);
        QString shown = lines.at(line);
        shown.replace(QChar::ParagraphSeparator, QChar::LineSeparator);
        QCOMPARE(area->cellAt(line, 1).firstCursorPosition().block().text(), shown);
    }
    doc->documentLayout()->blockBoundingRect(code.block());
    QVERIFY(code.block().layout()->lineCount() > 1);
    QCOMPARE(transcript->horizontalScrollBar()->maximum(), 0);
    QVERIFY(m_provider->results.isEmpty());
}

void TestAgentToolEscaping::scriptPreviewKeepsReadableTokenColors() {
    auto &theme = ui::themes::ThemeManager::instance();
    theme.loadBuiltinThemes();
    const auto previous = theme.currentThemeName();
    const auto restore = qScopeGuard([&] { theme.setCurrentTheme(previous); });
    QVERIFY(theme.setCurrentTheme("dark"));

    const QString script = QStringLiteral("SET $VALUE \"Safe <tag>\"\nTYPE \"$VALUE\"\nPRESS ENTER\nPRESS KEY_A");
    agent::ToolCall call;
    call.id = "script-highlight";
    call.name = agent::kToolRunScript;
    call.arguments = QString::fromUtf8(QJsonDocument(QJsonObject{{"script", script}}).toJson(QJsonDocument::Compact));
    emit m_provider->toolCallReceived(call);

    auto *transcript = m_panel->findChild<QTextBrowser *>();
    QVERIFY(transcript);
    const auto *doc = transcript->document();
    for (const QString &themeName : {QString("dark"), QString("light"), QString("highcontrast")}) {
        QVERIFY(theme.setCurrentTheme(themeName));
        const auto command = doc->find("TYPE");
        const auto aid = doc->find("ENTER");
        const auto variable = doc->find("$VALUE");
        const auto interpolated = doc->find("$VALUE", variable);
        const auto key = doc->find("KEY_A");
        for (const auto &token : {command, aid, variable, interpolated, key}) {
            QVERIFY(!token.isNull());
            const auto *table = token.currentTable();
            QVERIFY(table);
            const auto background = table->format().background();
            QVERIFY(background.style() != Qt::NoBrush);
            QVERIFY(ui::themes::contrastRatio(token.charFormat().foreground().color(), background.color()) >= 4.5);
        }
        QCOMPARE(variable.charFormat().foreground().color(), aid.charFormat().foreground().color());
        QCOMPARE(interpolated.charFormat().foreground().color(), aid.charFormat().foreground().color());
        if (themeName == "dark")
            QCOMPARE(command.charFormat().foreground().color(), QColor("#4CAF50"));
    }
}

void TestAgentToolEscaping::keyboardCanCopyExactScriptText() {
    QWidget window;
    QVBoxLayout layout(&window);
    QLineEdit terminal;
    layout.addWidget(&terminal);
    layout.addWidget(m_panel);
    const auto releasePanel = qScopeGuard([&] { m_panel->setParent(nullptr); });
    window.resize(520, 360);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    auto *transcript = m_panel->findChild<QTextBrowser *>();
    QVERIFY(transcript);
    QCOMPARE(transcript->focusPolicy(), Qt::StrongFocus);
    QVERIFY(transcript->textInteractionFlags().testFlag(Qt::LinksAccessibleByKeyboard));

    const QString script = QStringLiteral("IF 1 == 1\n    ABORT \"x  y\"\nENDIF");
    agent::ToolCall call;
    call.id = "script-copy";
    call.name = agent::kToolRunScript;
    call.arguments = QString::fromUtf8(QJsonDocument(QJsonObject{{"script", script}}).toJson());
    emit m_provider->toolCallReceived(call);
    auto *clipboard = QApplication::clipboard();
    const QString previous = clipboard->text();
    const auto restoreClipboard = qScopeGuard([&] { clipboard->setText(previous); });
    clipboard->setText("old clipboard");
    terminal.setFocus();
    QTRY_VERIFY(terminal.hasFocus());
    for (int i = 0; i < 4 && !transcript->hasFocus(); ++i)
        QTest::keyClick(window.focusWidget(), Qt::Key_Tab);
    QVERIFY(transcript->hasFocus());
    QTest::keyClick(transcript, Qt::Key_Return);
    if (clipboard->text() != script) {
        QTest::keyClick(transcript, Qt::Key_Tab);
        QTest::keyClick(transcript, Qt::Key_Return);
    }
    QCOMPARE(clipboard->text(), script);
    QVERIFY(m_provider->results.isEmpty());
}

void TestAgentToolEscaping::writeFileWithoutContentIsRefused() {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("keep.txt"));
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("keep");
    }
    agent::ToolCall call;
    call.id = QStringLiteral("toolu_nc");
    call.name = agent::kToolWriteFile;
    call.arguments = QString::fromUtf8(QJsonDocument(QJsonObject{{"path", path}}).toJson());
    emit m_provider->toolCallReceived(call);
    QTRY_VERIFY_WITH_TIMEOUT(!m_provider->results.isEmpty(), 3000);
    QVERIFY(!m_provider->results.last().success);
    QFile f(path);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QCOMPARE(f.readAll(), QByteArray("keep"));
}

void TestAgentToolEscaping::typeTextNewlineDoesNotInjectStatements() {
    // A line break must not end TYPE and start a statement of its own
    QSignalSpy sent(m_screen, &ui::widgets::Q5250ScreenWidget::inputReady);
    const agent::ToolResult r = runTool(agent::kToolTypeText, {{"text", "a\nPRESS ENTER"}});
    QVERIFY2(r.success, qPrintable(r.output));
    QTest::qWait(50);
    QCOMPARE(sent.count(), 0); // no Enter AID reached the host
    QVERIFY(fieldText().startsWith('a'));
}

void TestAgentToolEscaping::waitForTextMatchesLiterally() {
    // Screen text with $ and \: EXPECT TEXT compares verbatim
    auto *buf = m_screen->screenBuffer();
    const QString shown = QStringLiteral("Total $5 C:\\X %1 %2");
    for (int i = 0; i < shown.size(); ++i)
        buf->writeChar(10, 2 + i, core::EBCDIC::charToEBCDIC(shown[i]));
    const agent::ToolResult r = runTool(agent::kToolWaitForText, {{"text", shown}, {"timeout", 2000}});
    QVERIFY2(r.success, qPrintable(r.output));
    const auto invalid = runTool(agent::kToolWaitForText, {{"text", shown}, {"timeout", -1}});
    QVERIFY(!invalid.success);
    QVERIFY(invalid.output.contains("Timeout must be an integer"));
    auto *transcript = m_panel->findChild<QTextBrowser *>();
    QVERIFY(transcript);
    const auto caption = QStringLiteral("\"%1\" (timeout: 2000ms)").arg(shown);
    QVERIFY(!transcript->toPlainText().contains(caption));
    emit transcript->anchorClicked(QUrl("toggle:0"));
    QVERIFY(transcript->toPlainText().contains(caption));
}

void TestAgentToolEscaping::fileReadsAndListingsAskBeforeSendingData() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QFile file(directory.filePath("file.txt"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("sample private file"), qint64(19));
    file.close();

    auto findButton = [this](const QString &text) -> QPushButton * {
        for (auto *button : m_panel->findChildren<QPushButton *>()) {
            if (button->text() == text && button->isEnabled())
                return button;
        }
        return nullptr;
    };
    auto send = [this](const QString &id, const QString &name, const QString &path) {
        agent::ToolCall call;
        call.id = id;
        call.name = name;
        call.arguments = QString::fromUtf8(QJsonDocument(QJsonObject{{"path", path}})
                                              .toJson(QJsonDocument::Compact));
        emit m_provider->toolCallReceived(call);
    };
    send("cancel-read", agent::kToolReadFile, file.fileName());
    auto *transcript = m_panel->findChild<QTextBrowser *>();
    QVERIFY(transcript);
    auto *doc = transcript->document();
    const auto *readBox = doc->find(file.fileName()).currentTable();
    QVERIFY(readBox);
    QCOMPARE(doc->find("Share the contents of this file").currentTable(), readBox);
    QVERIFY(!transcript->toHtml().contains("toggle:0"));
    m_panel->setTerminalConnected(false);
    QVERIFY(m_provider->results.isEmpty());
    QVERIFY(findButton("Read File"));
    auto *cancel = findButton("Cancel");
    QVERIFY(cancel);
    cancel->click();
    QCOMPARE(m_provider->results.size(), 1);
    QVERIFY(!m_provider->results.last().success);
    QVERIFY(!m_provider->results.last().output.contains("sample private file"));
    QCOMPARE(doc->find(m_provider->results.last().output).currentTable(), doc->find(agent::kToolReadFile).currentTable());
    QVERIFY(doc->find(file.fileName()).isNull());
    emit transcript->anchorClicked(QUrl("toggle:0"));
    QCOMPARE(doc->find(file.fileName()).currentTable(), doc->find(agent::kToolReadFile).currentTable());

    send("read", agent::kToolReadFile, file.fileName());
    QCOMPARE(m_provider->results.size(), 1);
    auto *read = findButton("Read File");
    QVERIFY(read);
    read->click();
    QCOMPARE(m_provider->results.size(), 2);
    QCOMPARE(m_provider->results.last().output, QStringLiteral("sample private file"));

    send("list", agent::kToolListFiles, directory.path());
    QCOMPARE(m_provider->results.size(), 2);
    auto *list = findButton("List Folder");
    QVERIFY(list);
    list->click();
    QCOMPARE(m_provider->results.size(), 3);
    QVERIFY(m_provider->results.last().success);
    QVERIFY(m_provider->results.last().output.contains("file.txt"));
    QVERIFY(transcript->toHtml().contains("agent-icon:/file-list.svg"));
    QVERIFY(!transcript->toPlainText().contains("sample private file"));
}

void TestAgentToolEscaping::allowedFoldersAreCheckedBeforeAndAfterApproval() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QDir root(directory.path());
    QVERIFY(root.mkdir("allowed"));
    QVERIFY(root.mkdir("allowed-other"));
    auto &config = agent::AgentConfig::instance();
    const auto previous = config.allowedFileFolders();
    const auto restore = qScopeGuard([&] { config.setAllowedFileFolders(previous); });
    config.setAllowedFileFolders({QDir(directory.filePath("allowed")).canonicalPath()});

    auto denied = runTool(agent::kToolWriteFile, {{"path", directory.filePath("allowed-other/file.txt")},
                                                  {"content", "synthetic output"}});
    QVERIFY(!denied.success);
    QVERIFY(denied.output.contains("outside the allowed folders"));
    QVERIFY(!QFileInfo::exists(directory.filePath("allowed-other/file.txt")));
    auto *transcript = m_panel->findChild<QTextBrowser *>();
    QVERIFY(transcript);
    auto *doc = transcript->document();
    auto *deniedBox = doc->find(denied.output).currentTable();
    QVERIFY(deniedBox);
    QVERIFY(doc->find(directory.filePath("allowed-other/file.txt")).isNull());
    emit transcript->anchorClicked(QUrl("toggle:0"));
    QCOMPARE(doc->find(directory.filePath("allowed-other/file.txt")).currentTable(), doc->find(denied.output).currentTable());

    agent::ToolCall call;
    call.id = "pending-write";
    call.name = agent::kToolWriteFile;
    call.arguments = QString::fromUtf8(QJsonDocument(QJsonObject{
        {"path", directory.filePath("allowed/file.txt")}, {"content", "synthetic output"},
    }).toJson(QJsonDocument::Compact));
    emit m_provider->toolCallReceived(call);
    QCOMPARE(m_provider->results.size(), 1);
    config.setAllowedFileFolders({QDir(directory.filePath("allowed-other")).canonicalPath()});
    QPushButton *approve = nullptr;
    for (auto *button : m_panel->findChildren<QPushButton *>()) {
        if (button->text() == "Write File" && button->isEnabled())
            approve = button;
    }
    QVERIFY(approve);
    approve->click();
    QCOMPARE(m_provider->results.size(), 2);
    QVERIFY(!m_provider->results.last().success);
    QVERIFY(m_provider->results.last().output.contains("no longer allowed"));
    QVERIFY(!QFileInfo::exists(directory.filePath("allowed/file.txt")));
}

QTEST_MAIN(TestAgentToolEscaping)
#include "test_agent_tool_escaping.moc"
