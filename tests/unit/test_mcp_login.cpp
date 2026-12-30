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

#include "agent/tool_definitions.h"
#include "core/codepage.h"
#include "core/ebcdic.h"
#include "mcp/McpSessionRegistry.h"
#include "mcp/McpToolHandler.h"
#include "session/manager.h"
#include "ui/dialogs/mcp_password_prompt_dialog.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include "ui/widgets/Q5250ScreenWidget/screen_buffer.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QLineEdit>
#include <QTimer>
#include <QtTest/QtTest>

using ui::widgets::KeyboardState;
using ui::widgets::Q5250ScreenWidget;

class TestMcpLogin : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase();
    void init();
    void cleanup();
    void testLoginCatalogDescribesTheSessionLifecycle();
    void testMissingPasswordWithoutPromptFails();
    void testCancelledPromptTypesNothing();
    void testPromptedPasswordIsTypedButNotReturned();
    void testExplicitPasswordSkipsPrompt();
    void testRejectedLoginRemainsOnSignOnScreen();
    void testRecoveryScreenRequiresADecision();
    void testPromptDialogMasksAndReturnsPassword();
    void testPromptDialogTimesOut();
    void testListSavedSessionsShowsOnlyMcpAllowed();
    void testCreateSessionRejectsUnavailableProfile_data();
    void testCreateSessionRejectsUnavailableProfile();
    void testCreateSessionFromProfileUsesSavedSettings();
    void testCreateSessionDoesNotClaimConnection();
    void testReadinessWaitFinishesOnTerminalState_data();
    void testReadinessWaitFinishesOnTerminalState();
    void testCreateSessionRejectsInvalidWait_data();
    void testCreateSessionRejectsInvalidWait();
    void testCreateSessionAppliesTheRequestedCodePage();
    void testCreateSessionRejectsInvalidCodePage_data();
    void testCreateSessionRejectsInvalidCodePage();
    void testLoginUsesSavedCredentials();
    void testLoginAsOtherUserPrompts();
    void testExplicitCredentialsOverrideSavedOnes();
    void testDefaultProviderReadsSavedSessions();

  private:
    // Minimal IBM i sign-on screen: "Sign On" on row 1, a user field and a
    // password field, keyboard unlocked.
    void showSignOnScreen();
    QString fieldText(int row, int col) const;
    QJsonObject login(const QJsonObject &extra);
    static QString resultText(const QJsonObject &result);
    // Saved sessions: PROD is allowed for MCP and has credentials, DEV is not
    // allowed.
    void installSavedSessions();
    // Runs create_session with the given arguments, standing in for
    // MainWindow by attaching m_widget to the new session.
    QJsonObject createSession(const QJsonObject &args, QString *sessionId = nullptr);

    session::SessionConfig m_requestedConfig;
    int m_createRequests = 0;

    Q5250ScreenWidget *m_widget = nullptr;
    mcp::McpSessionRegistry *m_registry = nullptr;
    mcp::McpToolHandler *m_handler = nullptr;
    QByteArray m_sentToHost;
    bool m_rejectSignOn = false;
};

static const QString kSessionId = QStringLiteral("test-session");

void TestMcpLogin::initTestCase() {
    // Keep SessionManager away from the user's real saved sessions.
    QStandardPaths::setTestModeEnabled(true);
}

void TestMcpLogin::init() {
    m_widget = new Q5250ScreenWidget();
    m_widget->setScreenSize(24, 80);
    m_registry = new mcp::McpSessionRegistry();
    m_handler = new mcp::McpToolHandler(m_registry);
    mcp::McpSessionInfo info;
    info.sessionId = kSessionId;
    info.hostname = QStringLiteral("ibmi.example");
    m_registry->addSession(info);
    m_registry->setDisplayWidget(kSessionId, m_widget);
    m_sentToHost.clear();
    m_rejectSignOn = false;
    // Stand in for the host: record Enter, update the displayed response and unlock.
    connect(m_widget, &Q5250ScreenWidget::inputReady, this, [this](const QByteArray &data) {
        m_sentToHost += data;
        QTimer::singleShot(0, this, [this] {
            const QString text = m_rejectSignOn ? QStringLiteral("Password rejected") : QStringLiteral("Previous Sign On");
            const int row = m_rejectSignOn ? 23 : 0;
            const int column = m_rejectSignOn ? 0 : 35;
            for (int i = 0; i < text.size(); ++i)
                m_widget->screenBuffer()->writeChar(row, column + i, core::EBCDIC::charToEBCDIC(text[i]));
            m_widget->setKeyboardState(KeyboardState::Unlocked);
        });
    });
}

void TestMcpLogin::cleanup() {
    delete m_handler;
    delete m_registry;
    delete m_widget;
}

void TestMcpLogin::showSignOnScreen() {
    auto *screen = m_widget->screenBuffer();
    const QString title = QStringLiteral("Sign On");
    for (int i = 0; i < title.size(); ++i)
        screen->writeChar(0, 35 + i, core::EBCDIC::charToEBCDIC(title[i]));
    screen->setField(5, 52, 10, false);
    screen->setFieldFFW(5, 52, 0x40, 0x00);
    screen->setField(6, 52, 10, false);
    screen->setFieldFFW(6, 52, 0x40, 0x00);
    m_widget->setKeyboardState(KeyboardState::Unlocked);
}

QString TestMcpLogin::fieldText(int row, int col) const {
    auto *screen = m_widget->screenBuffer();
    return core::EBCDIC::ebcdicToString(screen->getFieldData(screen->getField(row, col)))
        .remove(QChar(0)).trimmed();
}

QJsonObject TestMcpLogin::login(const QJsonObject &extra) {
    QJsonObject args = extra;
    args["session_id"] = kSessionId;
    args["username"] = QStringLiteral("QSECOFR");
    return m_handler->callTool(QStringLiteral("login"), args);
}

QString TestMcpLogin::resultText(const QJsonObject &result) {
    return result.value("content").toArray().at(0).toObject().value("text").toString();
}

void TestMcpLogin::testLoginCatalogDescribesTheSessionLifecycle() {
    const auto tools = m_handler->listTools();
    for (const auto &value : tools) {
        const auto entry = value.toObject();
        if (entry.value("name") == QStringLiteral("login")) {
            const auto description = entry.value("description").toString();
            QVERIFY(description.contains("session_id from create_session or list_sessions"));
            QVERIFY(!description.contains("connect tool"));
            return;
        }
    }
    QFAIL("The MCP catalog has no login tool.");
}

void TestMcpLogin::testMissingPasswordWithoutPromptFails() {
    showSignOnScreen();
    QJsonObject result = login({});
    QVERIFY(result.value("isError").toBool());
    QVERIFY(resultText(result).contains("password prompt"));
    QVERIFY(fieldText(5, 52).isEmpty());
}

void TestMcpLogin::testCancelledPromptTypesNothing() {
    showSignOnScreen();
    QString seenSession, seenHost, seenUser;
    m_handler->setPasswordPrompt([&](const QString &sessionId, const QString &hostname,
                                     const QString &username, QString *, mcp::McpRequestCancellation *) {
        seenSession = sessionId;
        seenHost = hostname;
        seenUser = username;
        return false;
    });

    QJsonObject result = login({});
    QVERIFY(result.value("isError").toBool());
    QVERIFY(resultText(result).contains("cancelled"));
    QCOMPARE(seenSession, kSessionId);
    QCOMPARE(seenHost, QStringLiteral("ibmi.example"));
    QCOMPARE(seenUser, QStringLiteral("QSECOFR"));
    QVERIFY(fieldText(5, 52).isEmpty());
    QVERIFY(m_sentToHost.isEmpty());
}

// The prompted password reaches the host but never the MCP result.
void TestMcpLogin::testPromptedPasswordIsTypedButNotReturned() {
    showSignOnScreen();
    const QString secret = QStringLiteral("S3CRETPW");
    int prompts = 0;
    m_handler->setPasswordPrompt([&](const QString &, const QString &, const QString &,
                                     QString *password, mcp::McpRequestCancellation *) {
        ++prompts;
        *password = secret;
        return true;
    });

    QJsonObject result = login({});
    QVERIFY2(!result.value("isError").toBool(), qPrintable(resultText(result)));
    QCOMPARE(prompts, 1);
    QVERIFY(!QJsonDocument(result).toJson().contains(secret.toUtf8()));
    QVERIFY(m_sentToHost.contains(core::EBCDIC::stringToEBCDIC(secret)));
    QVERIFY(m_sentToHost.contains(core::EBCDIC::stringToEBCDIC("QSECOFR")));
}

void TestMcpLogin::testExplicitPasswordSkipsPrompt() {
    showSignOnScreen();
    int prompts = 0;
    m_handler->setPasswordPrompt([&](const QString &, const QString &, const QString &,
                                     QString *, mcp::McpRequestCancellation *) {
        ++prompts;
        return false;
    });

    QJsonObject result = login({{"password", "GIVENPW"}});
    QVERIFY2(!result.value("isError").toBool(), qPrintable(resultText(result)));
    QCOMPARE(prompts, 0);
    QVERIFY(m_sentToHost.contains(core::EBCDIC::stringToEBCDIC("GIVENPW")));
}

void TestMcpLogin::testRejectedLoginRemainsOnSignOnScreen() {
    showSignOnScreen();
    m_rejectSignOn = true;
    const QString password = QStringLiteral("INVALIDPW");
    const auto result = login({{"username", "TESTUSER"}, {"password", password}});
    QVERIFY(result.value("isError").toBool());
    QVERIFY(resultText(result).contains("Sign-on failed: the host stayed on the Sign On screen."));
    QVERIFY(!resultText(result).contains(password));
    QVERIFY(!resultText(result).contains("TESTUSER"));
    QVERIFY(m_sentToHost.contains(core::EBCDIC::stringToEBCDIC(password)));
}

void TestMcpLogin::testRecoveryScreenRequiresADecision() {
    showSignOnScreen();
    disconnect(m_widget, &Q5250ScreenWidget::inputReady, this, nullptr);
    int inputCount = 0;
    connect(m_widget, &Q5250ScreenWidget::inputReady, this, [this, &inputCount] {
        ++inputCount;
        QTimer::singleShot(0, this, [this] {
            auto *screen = m_widget->screenBuffer();
            screen->clear();
            const QString title = QStringLiteral("Attempt to Recover Interactive Job");
            for (int i = 0; i < title.size(); ++i)
                screen->writeChar(0, 20 + i, core::EBCDIC::charToEBCDIC(title.at(i)));
            m_widget->setKeyboardState(KeyboardState::Unlocked);
        });
    });

    const auto result = login({{"password", "FIXTUREPW"}});
    QVERIFY(result.value("isError").toBool());
    QVERIFY(resultText(result).contains("requires an interactive job recovery decision"));
    QCOMPARE(inputCount, 1);
}

void TestMcpLogin::testPromptDialogMasksAndReturnsPassword() {
    QString password;
    QTimer::singleShot(0, this, []() {
        auto *dlg = qobject_cast<ui::dialogs::McpPasswordPromptDialog *>(
            QApplication::activeModalWidget());
        QVERIFY(dlg);
        auto *edit = dlg->findChild<QLineEdit *>();
        QVERIFY(edit);
        QCOMPARE(edit->echoMode(), QLineEdit::Password);
        edit->setText(QStringLiteral("TYPEDPW"));
        dlg->accept();
    });
    QVERIFY(ui::dialogs::McpPasswordPromptDialog::ask(
        "ibmi.example", "QSECOFR", &password, nullptr, 60000));
    QCOMPARE(password, QStringLiteral("TYPEDPW"));
}

void TestMcpLogin::testPromptDialogTimesOut() {
    QString password = QStringLiteral("unchanged");
    QVERIFY(!ui::dialogs::McpPasswordPromptDialog::ask(
        "ibmi.example", "QSECOFR", &password, nullptr, 50));
    QCOMPARE(password, QStringLiteral("unchanged"));
}

void TestMcpLogin::installSavedSessions() {
    m_handler->setSavedSessionsProvider([]() {
        session::SessionConfig prod;
        prod.setName("PROD");
        prod.setHostname("prod.example");
        prod.setPort(992);
        prod.setUseTLS(true);
        prod.setDeviceType("IBM-3477-FC");
        prod.setUsername("AGENTUSR");
        prod.setPassword("SAVEDPW1");
        prod.setMcpAllowed(true);

        session::SessionConfig dev;
        dev.setName("DEV");
        dev.setHostname("dev.example");
        dev.setUsername("DEVUSR");
        dev.setPassword("DEVPW");
        return QList<session::SessionConfig>{prod, dev};
    });
}

QJsonObject TestMcpLogin::createSession(const QJsonObject &args, QString *sessionId) {
    m_createRequests = 0;
    auto conn = connect(m_handler, &mcp::McpToolHandler::createSessionRequested, this,
                        [this](const QString &id, const session::SessionConfig &config) {
        ++m_createRequests;
        m_requestedConfig = config;
        // The main window applies the session's code page to its display.
        m_widget->setCodePage(config.codePage());
        m_handler->onSessionCreated(id, m_widget);
    });
    QJsonObject result = m_handler->callTool(QStringLiteral("create_session"), args);
    disconnect(conn);
    if (sessionId) {
        static const QRegularExpression idRe(QStringLiteral("session_id: (\\S+)"));
        *sessionId = idRe.match(resultText(result)).captured(1);
    }
    return result;
}

void TestMcpLogin::testListSavedSessionsShowsOnlyMcpAllowed() {
    installSavedSessions();
    QJsonObject result = m_handler->callTool(QStringLiteral("list_saved_sessions"), {});
    const QString text = resultText(result);
    QVERIFY(!result.value("isError").toBool());
    QVERIFY(text.contains("profile: PROD  host: prod.example:992  tls: yes  saved credentials: yes"));
    QVERIFY(!text.contains("DEV"));
    QVERIFY(!text.contains("SAVEDPW1"));
    QVERIFY(!text.contains("AGENTUSR"));
}

void TestMcpLogin::testCreateSessionRejectsUnavailableProfile_data() {
    QTest::addColumn<QJsonObject>("args");
    QTest::newRow("not allowed") << QJsonObject{{"profile", "DEV"}};
    QTest::newRow("unknown") << QJsonObject{{"profile", "NOPE"}};
    QTest::newRow("hostname and profile")
        << QJsonObject{{"profile", "PROD"}, {"hostname", "other.example"}};
}

void TestMcpLogin::testCreateSessionRejectsUnavailableProfile() {
    QFETCH(QJsonObject, args);
    installSavedSessions();
    QJsonObject result = createSession(args);
    QVERIFY(result.value("isError").toBool());
    QCOMPARE(m_createRequests, 0);
}

// Issue #432: create_session returns once the tab exists, before the
// connection is opened, so its reply must not say "Connected"
void TestMcpLogin::testCreateSessionDoesNotClaimConnection() {
    QString sessionId;
    const QJsonObject result =
        createSession(QJsonObject{{"hostname", "127.0.0.1"}}, &sessionId);
    QVERIFY(!result.value("isError").toBool());
    QVERIFY(!sessionId.isEmpty());
    const QString text = resultText(result);
    QVERIFY2(!text.contains(QStringLiteral("Connected to")), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("Connecting to 127.0.0.1:23")), qPrintable(text));
    const auto state = result.value("_meta").toObject().value("5250ng/connection").toObject();
    QCOMPARE(state.value("status").toString(), QStringLiteral("connecting"));
    QCOMPARE(state.value("session_id").toString(), sessionId);
    QVERIFY(!state.value("ready").toBool());

    const auto zeroWait = createSession({{"hostname", "127.0.0.1"}, {"await_ready_seconds", 0}});
    QVERIFY(!zeroWait.value("isError").toBool());
    QCOMPARE(zeroWait.value("_meta").toObject().value("5250ng/connection").toObject()
                 .value("status").toString(), QStringLiteral("connecting"));
}

void TestMcpLogin::testReadinessWaitFinishesOnTerminalState_data() {
    QTest::addColumn<QString>("status");
    QTest::addColumn<bool>("attachDisplay");
    QTest::addColumn<QString>("detail");
    QTest::newRow("disconnected") << QStringLiteral("disconnected") << true << QString();
    QTest::newRow("failed") << QStringLiteral("failed") << true << QString();
    QTest::newRow("failed-before-display") << QStringLiteral("failed") << false << QString();
    QTest::newRow("failed-with-detail") << QStringLiteral("failed") << true << QStringLiteral("The socket was refused.");
}

void TestMcpLogin::testReadinessWaitFinishesOnTerminalState() {
    QFETCH(QString, status);
    QFETCH(bool, attachDisplay);
    QFETCH(QString, detail);
    const auto connection = connect(m_handler, &mcp::McpToolHandler::createSessionRequested, this,
        [&](const QString &id, const session::SessionConfig &) {
            if (attachDisplay)
                m_handler->onSessionCreated(id, m_widget);
            const auto state = status == "disconnected" ? mcp::McpConnectionState::Disconnected
                                                         : mcp::McpConnectionState::Failed;
            QTimer::singleShot(20, this, [this, id, state, detail] {
                m_registry->setConnectionState(id, state);
                if (!detail.isEmpty())
                    m_registry->setConnectionState(id, state, detail);
            });
        });
    QElapsedTimer elapsed;
    elapsed.start();
    const auto result = m_handler->callTool("create_session", {{"hostname", "127.0.0.1"}, {"await_ready_seconds", 5}});
    disconnect(connection);
    QVERIFY(elapsed.elapsed() < 2000);
    QVERIFY(result.value("isError").toBool());
    const auto meta = result.value("_meta").toObject().value("5250ng/connection").toObject();
    QCOMPARE(meta.value("status").toString(), status);
    QCOMPARE(meta.value("error").toString(), detail.isEmpty()
        ? QStringLiteral("The connection ended before becoming ready.") : detail);
}

void TestMcpLogin::testCreateSessionRejectsInvalidWait_data() {
    QTest::addColumn<QJsonValue>("wait");
    QTest::newRow("negative") << QJsonValue(-1);
    QTest::newRow("too long") << QJsonValue(61);
    QTest::newRow("fractional") << QJsonValue(1.5);
    QTest::newRow("string") << QJsonValue("1");
    QTest::newRow("null") << QJsonValue(QJsonValue::Null);
    QTest::newRow("boolean") << QJsonValue(true);
}

void TestMcpLogin::testCreateSessionRejectsInvalidWait() {
    QFETCH(QJsonValue, wait);
    const auto result = createSession({{"hostname", "127.0.0.1"}, {"await_ready_seconds", wait}});
    QVERIFY(result.value("isError").toBool());
    QVERIFY(resultText(result).contains("await_ready_seconds"));
    QCOMPARE(m_createRequests, 0);
}

// A session opened by hostname ran in code page 37 whatever the host uses,
// so national characters were read and typed wrong.
void TestMcpLogin::testCreateSessionAppliesTheRequestedCodePage() {
    QVERIFY(agent::toolCreateSessionSchema().value("properties").toObject().contains("codePage"));

    const auto result = createSession({{"hostname", "127.0.0.1"}, {"codePage", 297}});
    QVERIFY2(!result.value("isError").toBool(), qPrintable(resultText(result)));
    QCOMPARE(m_createRequests, 1);
    QCOMPARE(m_requestedConfig.codePage(), core::CodePage::ID::CP297);
    QCOMPARE(result.value("_meta").toObject().value("5250ng/connection").toObject()
                 .value("code_page").toInt(), 297);

    const auto byDefault = createSession({{"hostname", "127.0.0.1"}});
    QVERIFY(!byDefault.value("isError").toBool());
    QCOMPARE(m_requestedConfig.codePage(), core::CodePage::ID::CP037);
    QCOMPARE(byDefault.value("_meta").toObject().value("5250ng/connection").toObject()
                 .value("code_page").toInt(), 37);
}

void TestMcpLogin::testCreateSessionRejectsInvalidCodePage_data() {
    QTest::addColumn<QJsonValue>("codePage");
    QTest::newRow("unknown") << QJsonValue(12345);
    QTest::newRow("fractional") << QJsonValue(297.5);
    QTest::newRow("string") << QJsonValue("297");
    QTest::newRow("null") << QJsonValue(QJsonValue::Null);
    QTest::newRow("boolean") << QJsonValue(true);
}

void TestMcpLogin::testCreateSessionRejectsInvalidCodePage() {
    QFETCH(QJsonValue, codePage);
    const auto result = createSession({{"hostname", "127.0.0.1"}, {"codePage", codePage}});
    QVERIFY(result.value("isError").toBool());
    QVERIFY2(resultText(result).contains("codePage"), qPrintable(resultText(result)));
    QCOMPARE(m_createRequests, 0);
}

// The tab is opened with the saved session's settings, credentials
// included (for encrypted sign-on), but none of them are returned.
void TestMcpLogin::testCreateSessionFromProfileUsesSavedSettings() {
    installSavedSessions();
    QJsonObject result = createSession({{"profile", "PROD"}, {"port", 23}});
    QVERIFY2(!result.value("isError").toBool(), qPrintable(resultText(result)));
    QCOMPARE(m_createRequests, 1);
    QCOMPARE(m_requestedConfig.name(), QStringLiteral("PROD"));
    QCOMPARE(m_requestedConfig.hostname(), QStringLiteral("prod.example"));
    QCOMPARE(m_requestedConfig.port(), quint16(992));
    QVERIFY(m_requestedConfig.useTLS());
    QCOMPARE(m_requestedConfig.deviceType(), QStringLiteral("IBM-3477-FC"));
    QCOMPARE(m_requestedConfig.username(), QStringLiteral("AGENTUSR"));
    QCOMPARE(m_requestedConfig.password(), QStringLiteral("SAVEDPW1"));
    QVERIFY(!QJsonDocument(result).toJson().contains("SAVEDPW1"));
}

void TestMcpLogin::testLoginUsesSavedCredentials() {
    installSavedSessions();
    QString sessionId;
    QVERIFY(!createSession({{"profile", "PROD"}}, &sessionId).value("isError").toBool());
    int prompts = 0;
    m_handler->setPasswordPrompt([&](const QString &, const QString &, const QString &,
                                     QString *, mcp::McpRequestCancellation *) {
        ++prompts;
        return false;
    });
    showSignOnScreen();

    QJsonObject result = m_handler->callTool(QStringLiteral("login"),
                                             {{"session_id", sessionId}});
    QVERIFY2(!result.value("isError").toBool(), qPrintable(resultText(result)));
    QCOMPARE(prompts, 0);
    QVERIFY(m_sentToHost.contains(core::EBCDIC::stringToEBCDIC("AGENTUSR")));
    QVERIFY(m_sentToHost.contains(core::EBCDIC::stringToEBCDIC("SAVEDPW1")));
    QVERIFY(!QJsonDocument(result).toJson().contains("SAVEDPW1"));
}

// Another user profile never gets the saved password.
void TestMcpLogin::testLoginAsOtherUserPrompts() {
    installSavedSessions();
    QString sessionId;
    QVERIFY(!createSession({{"profile", "PROD"}}, &sessionId).value("isError").toBool());
    QString promptedUser;
    m_handler->setPasswordPrompt([&](const QString &, const QString &,
                                     const QString &username, QString *, mcp::McpRequestCancellation *) {
        promptedUser = username;
        return false;
    });
    showSignOnScreen();

    QJsonObject result = m_handler->callTool(QStringLiteral("login"),
                                             {{"session_id", sessionId}, {"username", "OTHER"}});
    QVERIFY(result.value("isError").toBool());
    QCOMPARE(promptedUser, QStringLiteral("OTHER"));
    QVERIFY(!m_sentToHost.contains(core::EBCDIC::stringToEBCDIC("SAVEDPW1")));
}

// Credentials passed to login are still used as given, even on a session
// opened from a saved session.
void TestMcpLogin::testExplicitCredentialsOverrideSavedOnes() {
    installSavedSessions();
    QString sessionId;
    QVERIFY(!createSession({{"profile", "PROD"}}, &sessionId).value("isError").toBool());
    int prompts = 0;
    m_handler->setPasswordPrompt([&](const QString &, const QString &, const QString &,
                                     QString *, mcp::McpRequestCancellation *) {
        ++prompts;
        return false;
    });
    showSignOnScreen();

    QJsonObject result = m_handler->callTool(
        QStringLiteral("login"),
        {{"session_id", sessionId}, {"username", "EXPLUSR"}, {"password", "EXPLPW"}});
    QVERIFY2(!result.value("isError").toBool(), qPrintable(resultText(result)));
    QCOMPARE(prompts, 0);
    QVERIFY(m_sentToHost.contains(core::EBCDIC::stringToEBCDIC("EXPLUSR")));
    QVERIFY(m_sentToHost.contains(core::EBCDIC::stringToEBCDIC("EXPLPW")));
    QVERIFY(!m_sentToHost.contains(core::EBCDIC::stringToEBCDIC("SAVEDPW1")));
}

// Without an injected provider, saved sessions come from SessionManager.
void TestMcpLogin::testDefaultProviderReadsSavedSessions() {
    session::SessionManager manager;
    session::SessionConfig allowed;
    allowed.setName("MCP default provider allowed");
    allowed.setHostname("allowed.example");
    allowed.setMcpAllowed(true);
    session::SessionConfig hidden;
    hidden.setName("MCP default provider hidden");
    hidden.setHostname("hidden.example");
    QVERIFY(manager.saveSession(allowed));
    QVERIFY(manager.saveSession(hidden));

    const QString text = resultText(
        m_handler->callTool(QStringLiteral("list_saved_sessions"), {}));
    manager.deleteSession(allowed.name());
    manager.deleteSession(hidden.name());
    QVERIFY2(text.contains("profile: MCP default provider allowed  host: allowed.example:23"),
             qPrintable(text));
    QVERIFY(!text.contains("hidden.example"));
}

QTEST_MAIN(TestMcpLogin)
#include "test_mcp_login.moc"
