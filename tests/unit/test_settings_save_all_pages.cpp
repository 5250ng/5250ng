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

#include "agent/auth/oauth_auth.h"
#include "agent/auth/token_storage.h"
#include "agent/config.h"
#include "agent/provider.h"
#include "agent/tool_definitions.h"
#include "core/macro_config.h"
#include "core/script_config.h"
#include "mcp/McpHttpParser.h"
#include "ui/dialogs/settings_dialog.h"
#include "ui/dialogs/connect_dialog.h"
#include "ui/themes/app_theme_setting.h"
#include "ui/themes/manager.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QListWidget>
#include <QMenu>
#include <QNetworkRequest>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleHints>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextEdit>
#include <QTextLayout>
#include <QTimer>
#include <QTreeWidget>
#include <QtTest/QtTest>
#include <algorithm>
#include <memory>

// Settings > Save must keep the edits made on every page the user opened,
// not only the page on screen, and the application theme must be stored.
class TestSettingsSaveAllPages : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        QVERIFY(m_dir.isValid());
        QCoreApplication::setOrganizationName("5250ng Tests");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_dir.filePath("user"));
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, m_dir.filePath("system"));
        ui::themes::ThemeManager::instance().loadBuiltinThemes();
    }

    void themeMenusInsetActionIcons() {
        auto &theme = ui::themes::ThemeManager::instance();
        const auto previous = theme.currentThemeName();
        const auto restore = qScopeGuard([&] { theme.setCurrentTheme(previous); });
        std::unique_ptr<QStyle> fusion(QStyleFactory::create("Fusion"));
        QVERIFY(fusion);
        QPixmap swatch(16, 16);
        const QColor ink("#f802e7");
        swatch.fill(ink);
        for (const QString &name : {QString("dark"), QString("light"), QString("highcontrast")}) {
            QVERIFY(theme.setCurrentTheme(name));
            QMenu menu;
            menu.setStyle(fusion.get());
            // Some platform themes hide menu icons by default.
            menu.addAction(QIcon(swatch), "With icon")->setIconVisibleInMenu(true);
            menu.addAction("Without icon");
            menu.resize(menu.sizeHint());
            const QPixmap rendered = menu.grab();
            const auto pixels = rendered.toImage();
            int left = pixels.width();
            for (int y = 0; y < pixels.height(); ++y)
                for (int x = 0; x < left; ++x)
                    if (pixels.pixelColor(x, y) == ink)
                        left = x;

            QVERIFY(left < pixels.width());
            QVERIFY(left / rendered.devicePixelRatio() >= 6);
        }
    }

    void agentPromptLoadRemovesDefaultsAndPreservesCustomText() {
        // Match the exact prompts persisted by previous releases.
        const QString legacyBase = QString::fromUtf8(
            "You are an assistant integrated into a TN5250 terminal emulator (5250ng). "
            "You help users navigate IBM AS/400 (iSeries / IBM i) systems. "
            "When the user sends a message, you will also receive the current screen content "
            "so you can see what they are looking at. Provide concise, helpful answers about "
            "5250 commands, CL commands, RPG, COBOL, DDS, and general IBM i administration.\n\n"
            "You have two tools for terminal automation:\n"
            "- generate_5250script: Generate a script from a task description using a specialized subagent. "
            "Always use this tool to create scripts — the subagent has the complete 5250script language reference.\n"
            "- run_5250script: Execute a 5250script on the terminal. Use this to run scripts returned by generate_5250script.\n\n"
            "Typical flow: call generate_5250script with the task description, then call run_5250script with the generated script. "
            "If a task requires many steps, break it into smaller scripts.");
        const auto legacyDefault = legacyBase + QStringLiteral(
            "\n\nBefore running commands that create, change or delete objects on the host, "
            "use request_approval when available. Describe the planned action and include the "
            "exact commands or changes. Proceed only when the tool returns approved: true. "
            "Treat a rejection or cancellation as a decision to stop the proposed action. "
            "If the tool is unavailable, ask the user to confirm before proceeding.");

        QSettings settings;
        const QString key = QStringLiteral("AI/systemPrompt");
        auto &config = agent::AgentConfig::instance();
        config.load();
        const auto currentDefault = config.systemPrompt();
        const auto restore = qScopeGuard([&] {
            settings.remove(key);
            config.load();
        });
        QVERIFY(currentDefault.contains("Line comments start with #"));
        QVERIFY(currentDefault.contains("// and /* */"));
        QVERIFY(currentDefault.contains("at least one statement"));
        QVERIFY(currentDefault.contains("skip run_5250script and reply in text"));
        QVERIFY(currentDefault.contains("script unchanged"));
        QVERIFY(currentDefault.contains("EXPECT KEYBOARD UNLOCKED"));
        QVERIFY(currentDefault.contains("Proceed only when the tool returns approved: true"));

        for (const auto &stored : {legacyBase, legacyDefault, currentDefault,
                                   QStringLiteral(""), QStringLiteral(" \n\t")}) {
            settings.setValue(key, stored);
            config.load();
            QCOMPARE(config.systemPrompt(), currentDefault);
            QVERIFY(!settings.contains(key));
        }

        const auto custom = legacyDefault + QStringLiteral("\nExplain each terminal action.");
        settings.setValue(key, custom);
        config.load();
        QCOMPARE(config.systemPrompt(), custom);
        QCOMPARE(settings.value(key).toString(), custom);

        settings.remove(key);
        config.load();
        QCOMPARE(config.systemPrompt(), currentDefault);
    }

    void runScriptToolAdvertisesSourceRequirements() {
        const auto &tools = agent::providerToolDefinitions();
        const auto tool = std::find_if(tools.cbegin(), tools.cend(), [](const auto &definition) {
            return definition.name == agent::kToolRunScript;
        });
        QVERIFY(tool != tools.cend());
        QVERIFY(tool->defaultDescription.contains("Line comments start with #"));
        QVERIFY(tool->defaultDescription.contains("// and /* */"));
        QVERIFY(tool->defaultDescription.contains("at least one statement"));
        QVERIFY(tool->defaultDescription.contains("skip run_5250script and reply in text"));
        QVERIFY(tool->defaultDescription.contains("pass its script unchanged"));
        const auto source = tool->schema().value("properties").toObject()
                                .value("script").toObject().value("description").toString();
        QVERIFY(source.contains("at least one statement"));
        QVERIFY(source.contains("Line comments start with #"));
    }

    void editsOnEveryVisitedPageAreSaved() {
        core::MacroConfig::instance().load();
        const bool timings = core::MacroConfig::instance().recordTimings();

        SettingsDialog dialog;
        // Recording page: flip "record timings"
        QVERIFY(select(dialog, "Scripts", "Recording"));
        QCheckBox *timingsCheck = currentPage(dialog)->findChildren<QCheckBox *>().value(0);
        QVERIFY(timingsCheck);
        timingsCheck->setChecked(!timings);

        const bool confirmDelete = core::ScriptConfig::instance().confirmDelete();
        QVERIFY(select(dialog, "Scripts", "Editor & Library"));
        auto *confirmDeleteCheck = currentPage(dialog)->findChild<QCheckBox *>();
        QVERIFY(confirmDeleteCheck);
        confirmDeleteCheck->setChecked(!confirmDelete);

        // Change the EXPECT timeout on the separate Execution page
        QVERIFY(select(dialog, "Scripts", "Execution"));
        QSpinBox *timeout = currentPage(dialog)->findChildren<QSpinBox *>().value(0);
        QVERIFY(timeout);
        timeout->setValue(12345);

        // Looking at the 5250 Theme page must not re-theme the sessions
        QSignalSpy applied(findTerminalThemePage(dialog), SIGNAL(applyToAllRequested(ui::themes::TerminalTheme)));
        QVERIFY(select(dialog, "Appearance", "Terminal"));

        // Application theme page: pick a theme other than the current one
        QVERIFY(select(dialog, "Appearance", "Application"));
        QComboBox *themes = currentPage(dialog)->findChildren<QComboBox *>().value(0);
        QVERIFY(themes && themes->count() > 1);
        themes->setCurrentIndex(themes->currentIndex() == 0 ? 1 : 0);
        const QString theme = themes->currentData().toString();

        QVERIFY(save(dialog));

        core::MacroConfig::instance().load();
        core::ScriptConfig::instance().load();
        QCOMPARE(core::MacroConfig::instance().recordTimings(), !timings);
        QCOMPARE(core::ScriptConfig::instance().expectTimeoutMs(), 12345);
        QCOMPARE(core::ScriptConfig::instance().confirmDelete(), !confirmDelete);
        QCOMPARE(ui::themes::savedAppTheme(), theme);
        QCOMPARE(applied.size(), 0);
    }

    void mcpBearerTokenIsReadOnlyAndCopyable() {
        SettingsDialog dialog;
        QVERIFY(select(dialog, "Integrations", "MCP Server"));
        auto *token = currentPage(dialog)->findChild<QLineEdit *>("mcpBearerToken");
        auto *copy = currentPage(dialog)->findChild<QPushButton *>("mcpCopyBearerToken");
        QVERIFY(token && copy);
        QVERIFY(token->isReadOnly() && token->text().isEmpty() && !copy->isEnabled());

        auto *clipboard = QApplication::clipboard();
        const QString previous = clipboard->text();
        const auto restoreClipboard = qScopeGuard([&] { clipboard->setText(previous); });
        dialog.setMcpBearerToken("synthetic-mcp-test-token");
        QVERIFY(copy->isEnabled());
        QCOMPARE(token->text(), QStringLiteral("synthetic-mcp-test-token"));
        copy->click();
        QCOMPARE(clipboard->text(), token->text());
    }

    void automaticAppThemeIsDefaultAndPersistsAsAChoice() {
        using namespace ui::themes;
        QSettings settings;
        const QString key = QStringLiteral("Appearance/theme");
        const QVariant previous = settings.value(key);
        const auto restore = qScopeGuard([&] {
            if (previous.isValid()) settings.setValue(key, previous);
            else settings.remove(key);
            ThemeManager::instance().setCurrentTheme(savedAppTheme());
        });
        settings.remove(key);
        QCOMPARE(savedAppTheme(), automaticAppTheme());
        auto &manager = ThemeManager::instance();
        QVERIFY(manager.setCurrentTheme(automaticAppTheme()));
        QVERIFY(manager.currentThemeName() == "dark" || manager.currentThemeName() == "light");

        saveAppTheme(QStringLiteral("dark"));
        SettingsDialog dialog;
        QVERIFY(select(dialog, "Appearance", "Application"));
        auto *choice = currentPage(dialog)->findChild<QComboBox *>();
        QVERIFY(choice);
        QCOMPARE(choice->currentData().toString(), QStringLiteral("dark"));
        const int automatic = choice->findData(automaticAppTheme());
        QVERIFY(automatic >= 0);
        choice->setCurrentIndex(automatic);
        QVERIFY(save(dialog));
        QCOMPARE(savedAppTheme(), automaticAppTheme());
        SettingsDialog reopened;
        QVERIFY(select(reopened, "Appearance", "Application"));
        auto *reopenedChoice = currentPage(reopened)->findChild<QComboBox *>();
        QVERIFY(reopenedChoice);
        QCOMPARE(reopenedChoice->currentData().toString(), automaticAppTheme());
    }

#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    void automaticAppThemeFollowsColorSchemeChanges() {
        using namespace ui::themes;
        auto *hints = QGuiApplication::styleHints();
        auto &manager = ThemeManager::instance();
        const auto restore = qScopeGuard([&] {
            hints->unsetColorScheme();
            manager.setCurrentTheme(savedAppTheme());
        });
        hints->setColorScheme(Qt::ColorScheme::Dark);
        if (!QTest::qWaitFor([&] { return hints->colorScheme() == Qt::ColorScheme::Dark; }, 1000))
            QSKIP("This platform plugin does not support a dark appearance override");
        hints->setColorScheme(Qt::ColorScheme::Light);
        if (!QTest::qWaitFor([&] { return hints->colorScheme() == Qt::ColorScheme::Light; }, 1000))
            QSKIP("This platform plugin does not support a light appearance override");
        QVERIFY(manager.setCurrentTheme(automaticAppTheme()));
        QCOMPARE(manager.currentThemeName(), QStringLiteral("light"));
        hints->setColorScheme(Qt::ColorScheme::Dark);
        QTRY_COMPARE(manager.currentThemeName(), QStringLiteral("dark"));
        QVERIFY(manager.setCurrentTheme(QStringLiteral("dark")));
        hints->setColorScheme(Qt::ColorScheme::Light);
        QCoreApplication::processEvents();
        QCOMPARE(manager.currentThemeName(), QStringLiteral("dark"));
    }
#endif

    void savingAgentPanelSettingsLeavesBuiltInPromptUnstored() {
        QSettings settings;
        const QString key = QStringLiteral("AI/systemPrompt");
        QVERIFY(!settings.contains(key));
        auto &config = agent::AgentConfig::instance();
        config.load();
        const auto builtIn = config.systemPrompt();

        SettingsDialog dialog;
        QVERIFY(select(dialog, "AI", "Agent Panel"));
        auto *showPanel = currentPage(dialog)->findChild<QCheckBox *>();
        QVERIFY(showPanel);
        const bool previous = showPanel->isChecked();
        const auto restore = qScopeGuard([&] {
            settings.setValue("AI/showPanelForNewSessions", previous);
            config.load();
        });
        showPanel->setChecked(!previous);
        QVERIFY(save(dialog));
        QCOMPARE(settings.value("AI/showPanelForNewSessions").toBool(), !previous);
        QVERIFY(!settings.contains(key));
        QCOMPARE(config.systemPrompt(), builtIn);
    }

    void instructionsPageCanReturnToBuiltInPrompt() {
        QSettings settings;
        const QString key = QStringLiteral("AI/systemPrompt");
        auto &config = agent::AgentConfig::instance();
        config.load();
        const auto builtIn = config.systemPrompt();
        const auto restore = qScopeGuard([&] {
            settings.remove(key);
            config.load();
        });
        const QString custom = QStringLiteral("  Explain each terminal action.\n");
        for (const auto &replacement : {builtIn, QStringLiteral(""), QStringLiteral(" \n\t")}) {
            settings.setValue(key, custom);
            config.load();
            SettingsDialog dialog;
            QVERIFY(select(dialog, "AI", "Instructions"));
            auto *editor = currentPage(dialog)->findChild<QTextEdit *>();
            QVERIFY(editor);
            QCOMPARE(editor->toPlainText(), custom);
            editor->setPlainText(replacement);
            QVERIFY(save(dialog));
            QVERIFY(!settings.contains(key));
            QCOMPARE(config.systemPrompt(), builtIn);

            SettingsDialog reopened;
            QVERIFY(select(reopened, "AI", "Instructions"));
            auto *reopenedEditor = currentPage(reopened)->findChild<QTextEdit *>();
            QVERIFY(reopenedEditor);
            QCOMPARE(reopenedEditor->toPlainText(), builtIn);
        }
    }

    void panelInstructionsApprovalsAndMcpSettingsSaveTogether() {
        QSettings settings;
        settings.setValue("AI/autoAcceptFileEdits", true);
        SettingsDialog dialog;
        QVERIFY(select(dialog, "AI", "Agent Panel"));
        auto *showPanel = currentPage(dialog)->findChild<QCheckBox *>();
        QVERIFY(showPanel);
        QVERIFY(!showPanel->isChecked());
        showPanel->setChecked(true);

        QVERIFY(select(dialog, "AI", "Instructions"));
        auto *prompt = currentPage(dialog)->findChild<QTextEdit *>();
        QVERIFY(prompt);
        prompt->setPlainText("Explain each terminal action.");

        QVERIFY(select(dialog, "AI", "Approvals"));
        auto *folders = currentPage(dialog)->findChild<QListWidget *>("agentAllowedFileFolders");
        QVERIFY(folders);
        QCOMPARE(folders->count(), 0);
        const QString allowed = QDir(m_dir.path()).canonicalPath();
        folders->addItem(allowed);

        QVERIFY(select(dialog, "Integrations", "MCP Server"));
        auto *port = currentPage(dialog)->findChild<QSpinBox *>();
        QVERIFY(port);
        port->setValue(19250);
        QVERIFY(save(dialog));

        auto &cfg = agent::AgentConfig::instance();
        cfg.load();
        QVERIFY(cfg.showPanelForNewSessions());
        QCOMPARE(cfg.systemPrompt(), QString("Explain each terminal action."));
        QCOMPARE(settings.value("AI/systemPrompt").toString(), cfg.systemPrompt());
        QCOMPARE(cfg.allowedFileFolders(), QStringList{allowed});
        QVERIFY(!settings.contains("AI/autoAcceptFileEdits"));
        QCOMPARE(cfg.mcpServerPort(), quint16(19250));
    }

    void providerEditsSurviveSwitchingAndSave() {
        QSettings settings;
        settings.setValue("AI/activeProvider", "openai");
        settings.setValue("AI/openaiAuthType", "apikey");
        settings.setValue("AI/anthropicAuthType", "apikey");
        settings.setValue("AI/openaiModel", "previously-configured-model");

        SettingsDialog dialog;
        QVERIFY(select(dialog, "AI", "Provider"));
        auto *page = currentPage(dialog);
        auto *provider = providerSelector(page);
        QLineEdit *apiKey = nullptr;
        for (auto *field : page->findChildren<QLineEdit *>())
            if (field->echoMode() == QLineEdit::Password)
                apiKey = field;
        QVERIFY(provider && apiKey);
        for (auto *combo : page->findChildren<QComboBox *>())
            if (combo != provider && combo->findText("previously-configured-model") >= 0)
                QCOMPARE(combo->currentText(), QString("previously-configured-model"));

        apiKey->setText("test-openai-key");
        provider->setCurrentIndex(provider->findData(QString("anthropic")));
        apiKey->setText("test-anthropic-key");
        provider->setCurrentIndex(provider->findData(QString("openai")));
        QCOMPARE(apiKey->text(), QString("test-openai-key"));
        QVERIFY(save(dialog));

        auto &cfg = agent::AgentConfig::instance();
        cfg.load();
        QCOMPARE(cfg.activeProviderId(), QString("openai"));
        QCOMPARE(cfg.openaiApiKey(), QString("test-openai-key"));
        QCOMPARE(cfg.anthropicApiKey(), QString("test-anthropic-key"));
        QCOMPARE(cfg.openaiModel(), QString("previously-configured-model"));
    }

    void discoversModelsFromTheConfiguredLocalEndpoint() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        mcp::HttpRequest captured;
        connect(&server, &QTcpServer::newConnection, this, [&] {
            auto *socket = server.nextPendingConnection();
            if (!socket)
                return;
            auto parser = std::make_shared<mcp::McpHttpParser>();
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket, parser] {
                if (!parser->feed(socket->readAll()))
                    return;
                captured = parser->request();
                mcp::HttpResponse response;
                response.statusCode = 200;
                response.headers["Content-Type"] = "application/json";
                response.headers["Connection"] = "close";
                response.body = R"({"data":[{"id":"local-model-from-server"},{"id":"another-local-model"}]})";
                socket->write(response.toBytes());
                socket->disconnectFromHost();
            });
        });

        SettingsDialog dialog;
        QVERIFY(select(dialog, "AI", "Provider"));
        auto *page = currentPage(dialog);
        auto *provider = page->findChild<QComboBox *>("agentProvider");
        auto *model = page->findChild<QComboBox *>("agentModel");
        auto *url = page->findChild<QLineEdit *>("localAgentServerUrl");
        auto *key = page->findChild<QLineEdit *>("agentApiKey");
        auto *flavor = page->findChild<QComboBox *>("localAgentApiFlavor");
        auto *refresh = page->findChild<QPushButton *>("refreshAgentModels");
        QVERIFY(provider && model && url && key && refresh && flavor);
        provider->setCurrentIndex(provider->findData(agent::kLocalProviderId));
        url->setText(QString("http://127.0.0.1:%1/custom%20path/v1/chat/completions").arg(server.serverPort()));
        flavor->setCurrentIndex(flavor->findData(int(agent::LocalApiFlavor::Auto)));
        key->setText("synthetic-local-model-key");
        model->setEditText("manual-custom-model");
        refresh->click();
        QTRY_VERIFY(model->findText("local-model-from-server") >= 0);
        QCOMPARE(model->currentText(), QStringLiteral("manual-custom-model"));
        QCOMPARE(captured.method, QStringLiteral("GET"));
        QCOMPARE(captured.path, QStringLiteral("/custom%20path/v1/models"));
        QCOMPARE(captured.headers.value("authorization"), QStringLiteral("Bearer synthetic-local-model-key"));
    }

    void providerSettingsPersistTheResponseTokenLimit() {
        SettingsDialog dialog;
        QVERIFY(select(dialog, "AI", "Provider"));
        auto *limit = currentPage(dialog)->findChild<QSpinBox *>("agentResponseTokenLimit");
        QVERIFY(limit);
        limit->setValue(8192);
        QVERIFY(save(dialog));
        auto &config = agent::AgentConfig::instance();
        config.load();
        QCOMPARE(config.responseTokenLimit(), 8192);
    }

    void streamingPreferenceIsSaved() {
        SettingsDialog dialog;
        QVERIFY(select(dialog, "AI", "Provider"));
        auto *stream = currentPage(dialog)->findChild<QCheckBox *>("agentStreamResponses");
        QVERIFY(stream);
        const bool requested = !stream->isChecked();
        stream->setChecked(requested);
        QVERIFY(save(dialog));
        auto &config = agent::AgentConfig::instance();
        config.load();
        QCOMPARE(config.streamResponses(), requested);
    }

    void localApiDetectionKeepsSavedCredentialsOnTheirOrigin() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        QList<mcp::HttpRequest> requests;
        connect(&server, &QTcpServer::newConnection, this, [&] {
            while (auto *socket = server.nextPendingConnection()) {
                auto parser = std::make_shared<mcp::McpHttpParser>();
                connect(socket, &QTcpSocket::readyRead, socket, [&, socket, parser] {
                    if (!parser->feed(socket->readAll()))
                        return;
                    const auto request = parser->request();
                    requests.append(request);
                    mcp::HttpResponse reply;
                    reply.headers["Content-Type"] = "application/json";
                    reply.headers["Connection"] = "close";
                    if (request.path == "/api/tags") {
                        reply.body = R"({"models":[]})";
                    } else {
                        reply.statusCode = 404;
                        reply.body = "{}";
                    }
                    socket->write(reply.toBytes());
                    socket->disconnectFromHost();
                });
            }
        });

        const QString url = QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());
        QSettings settings;
        settings.setValue("AI/activeProvider", agent::kLocalProviderId);
        settings.setValue("AI/localServerUrl", "http://localhost:12345/v1/chat/completions");
        settings.setValue("AI/localModel", "local-model");
        settings.setValue("AI/localApiKey", "synthetic-old-origin-key");
        const auto restoreKey = qScopeGuard([&] { settings.remove("AI/localApiKey"); });
        settings.setValue("AI/localApiFlavor", "auto");
        settings.remove("AI/localDetectedApiFlavor");
        SettingsDialog dialog;
        QVERIFY(select(dialog, "AI", "Provider"));
        auto *page = currentPage(dialog);
        auto *serverEdit = page->findChild<QLineEdit *>("localAgentServerUrl");
        auto *flavor = page->findChild<QComboBox *>("localAgentApiFlavor");
        auto *key = page->findChild<QLineEdit *>("agentApiKey");
        QVERIFY(serverEdit && flavor && key);
        QCOMPARE(key->text(), QString("synthetic-old-origin-key"));
        serverEdit->setText(url);
        QVERIFY(key->text().isEmpty());
        QTRY_VERIFY(flavor->currentText().contains("Ollama native"));
        QCOMPARE(requests.size(), 4);
        for (const auto &request : std::as_const(requests))
            QVERIFY(!request.headers.contains("authorization") && !request.headers.contains("x-api-key"));
        QVERIFY(save(dialog));
        auto &config = agent::AgentConfig::instance();
        config.load();
        QCOMPARE(config.localProvider().flavor, agent::LocalApiFlavor::Auto);
        QCOMPARE(config.localProvider().detectedFlavor, agent::LocalApiFlavor::Ollama);
        QCOMPARE(config.localProvider().serverUrl, url);
        QVERIFY(config.localProvider().apiKey.isEmpty());
    }

    void localProviderSavesFreeFormModelAndKeepsSeparateDrafts() {
        QSettings settings;
        settings.setValue("AI/activeProvider", "openai");
        settings.setValue("AI/openaiApiKey", "cloud-key");
        SettingsDialog dialog;
        QSignalSpy configChanged(&dialog, &SettingsDialog::agentConfigChanged);
        QVERIFY(select(dialog, "AI", "Provider"));
        auto *page = currentPage(dialog);
        auto *provider = page->findChild<QComboBox *>("agentProvider");
        auto *model = page->findChild<QComboBox *>("agentModel");
        auto *url = page->findChild<QLineEdit *>("localAgentServerUrl");
        auto *flavor = page->findChild<QComboBox *>("localAgentApiFlavor");
        auto *key = page->findChild<QLineEdit *>("agentApiKey");
        auto *error = page->findChild<QLabel *>("localAgentProviderError");
        QVERIFY(provider && model && url && flavor && key && error);
        const int localIndex = provider->findData(agent::kLocalProviderId);
        QVERIFY(localIndex >= 0);
        provider->setCurrentIndex(localIndex);
        QVERIFY(model->isEditable());
        QVERIFY(!url->isHidden());
        QVERIFY(key->text().isEmpty());

        model->setEditText("lan-model:latest");
        url->setText("ftp://127.0.0.1");
        QVERIFY(select(dialog, "AI", "Agent Panel"));
        auto *saveButton = dialog.findChild<QPushButton *>("settingsSaveButton");
        QVERIFY(saveButton);
        saveButton->click();
        QCOMPARE(currentPage(dialog), page);
        QVERIFY(!error->isHidden());
        QCOMPARE(settings.value("AI/activeProvider").toString(), QString("openai"));
        QCOMPARE(configChanged.size(), 0);

        url->setText("http://127.0.0.1:8888/");
        flavor->setCurrentIndex(flavor->findData(int(agent::LocalApiFlavor::Ollama)));
        provider->setCurrentIndex(provider->findData(QString("openai")));
        QVERIFY(url->isHidden());
        QVERIFY(model->isEditable());
        QCOMPARE(key->text(), QString("cloud-key"));
        model->setEditText("manual-cloud-model");
        provider->setCurrentIndex(localIndex);
        QCOMPARE(model->currentText(), QString("lan-model:latest"));
        QCOMPARE(url->text(), QString("http://127.0.0.1:8888/"));
        QVERIFY(key->text().isEmpty());
        QCOMPARE(flavor->currentData().toInt(), int(agent::LocalApiFlavor::Ollama));
        QVERIFY(save(dialog));
        QCOMPARE(configChanged.size(), 1);
        QVERIFY(save(dialog));
        QCOMPARE(configChanged.size(), 1);

        auto &cfg = agent::AgentConfig::instance();
        cfg.load();
        QCOMPARE(cfg.activeProviderId(), agent::kLocalProviderId);
        QCOMPARE(cfg.localProvider().serverUrl, QString("http://127.0.0.1:8888/"));
        QCOMPARE(cfg.localProvider().model, QString("lan-model:latest"));
        QCOMPARE(cfg.localProvider().flavor, agent::LocalApiFlavor::Ollama);
        QVERIFY(cfg.localProvider().apiKey.isEmpty());
        QCOMPARE(cfg.openaiApiKey(), QString("cloud-key"));
        QCOMPARE(cfg.openaiModel(), QString("manual-cloud-model"));

        SettingsDialog reopened;
        QVERIFY(select(reopened, "AI", "Provider"));
        QCOMPARE(currentPage(reopened)->findChild<QComboBox *>("agentModel")->currentText(),
                 QString("lan-model:latest"));
        QCOMPARE(currentPage(reopened)->findChild<QLineEdit *>("localAgentServerUrl")->text(),
                 QString("http://127.0.0.1:8888/"));
    }

    void switchingProvidersCancelsOnlyThePendingSignIn() {
        QSettings settings;
        settings.setValue("AI/activeProvider", "openai");
        settings.setValue("AI/openaiAuthType", "oauth");
        settings.setValue("AI/anthropicAuthType", "oauth");
        settings.setValue("AI/openaiOAuthClientId", "test-client");
        settings.setValue("AI/openaiOAuthAuthEndpoint", "https://oauth.example.test/authorize");
        settings.setValue("AI/openaiOAuthTokenEndpoint", "https://oauth.example.test/token");

        auto &tokens = agent::TokenStorage::instance();
        const auto expiry = QDateTime::currentDateTimeUtc().addSecs(3600);
        tokens.saveTokens("openai", "openai-test-token", {}, expiry);
        tokens.saveTokens("anthropic", "anthropic-test-token", "anthropic-test-refresh", expiry);
        const auto tokenCleanup = qScopeGuard([&tokens] {
            tokens.clearTokens("openai");
            tokens.clearTokens("anthropic");
        });
        agent::OAuthAuth openai({}, "openai");
        agent::OAuthAuth anthropicA({}, "anthropic");
        agent::OAuthAuth anthropicB({}, "anthropic");
        for (auto *auth : {&openai, &anthropicA, &anthropicB}) {
            auth->loadFromStorage();
            QVERIFY(auth->isAuthenticated());
        }
        QVERIFY(anthropicA.canRefresh());
        QVERIFY(anthropicB.canRefresh());
        m_browserUrl = QUrl();
        QDesktopServices::setUrlHandler("https", this, "recordOAuthUrl");
        const auto handlerCleanup = qScopeGuard([] { QDesktopServices::unsetUrlHandler("https"); });

        SettingsDialog dialog;
        QSignalSpy configChanged(&dialog, &SettingsDialog::agentConfigChanged);
        QVERIFY(select(dialog, "AI", "Provider"));
        auto *page = currentPage(dialog);
        auto *provider = providerSelector(page);
        QPushButton *signIn = nullptr;
        QPushButton *signOut = nullptr;
        for (auto *button : page->findChildren<QPushButton *>()) {
            if (button->text() == "Sign In with Browser")
                signIn = button;
            else if (button->text() == "Sign Out")
                signOut = button;
        }
        QVERIFY(provider && signIn && signOut);
        signIn->click();
        QCOMPARE(m_browserUrl.host(), QString("oauth.example.test"));
        QVERIFY(dialog.findChild<agent::OAuthAuth *>());

        provider->setCurrentIndex(provider->findData(QString("anthropic")));
        QVERIFY(!dialog.findChild<agent::OAuthAuth *>());
        QVERIFY(signIn->isEnabled());
        QTimer dismiss;
        connect(&dismiss, &QTimer::timeout, &dismiss, [] {
            auto *modal = QApplication::activeModalWidget();
            if (modal && modal->windowTitle() == "OAuth")
                modal->close();
        });
        dismiss.start(20);
        signOut->click();

        QString accessToken, refreshToken;
        QDateTime expiresAt;
        QVERIFY(tokens.loadTokens("openai", accessToken, refreshToken, expiresAt));
        QCOMPARE(accessToken, QString("openai-test-token"));
        QVERIFY(!tokens.loadTokens("anthropic", accessToken, refreshToken, expiresAt));
        QCOMPARE(configChanged.size(), 1);
        QVERIFY(openai.isAuthenticated());
        for (auto *auth : {&anthropicA, &anthropicB}) {
            QVERIFY(!auth->isAuthenticated());
            QVERIFY(!auth->canRefresh());
            QNetworkRequest request;
            auth->applyAuth(request);
            QVERIFY(!request.hasRawHeader("Authorization"));
        }
    }

    void toolDescriptionsSurviveRowChangesAndSave() {
        SettingsDialog dialog;
        QSignalSpy configChanged(&dialog, &SettingsDialog::agentConfigChanged);
        QVERIFY(select(dialog, "AI", "Tools"));
        auto *tools = currentPage(dialog)->findChild<QTableWidget *>();
        auto *description = currentPage(dialog)->findChild<QTextEdit *>();
        QVERIFY(tools && tools->rowCount() >= 2 && description);

        tools->setCurrentCell(0, 1);
        description->setPlainText(" First description ");
        tools->setCurrentCell(1, 1);
        description->setPlainText("Second description");
        tools->item(1, 0)->setCheckState(Qt::Unchecked);
        tools->setCurrentCell(0, 1);
        QCOMPARE(description->toPlainText(), QString(" First description "));
        QVERIFY(select(dialog, "Scripts", "Recording"));
        QVERIFY(save(dialog));
        QCOMPARE(configChanged.size(), 0);

        auto &cfg = agent::AgentConfig::instance();
        cfg.load();
        QCOMPARE(cfg.toolConfig(tools->item(0, 1)->text()).customDescription, QString("First description"));
        QCOMPARE(cfg.toolConfig(tools->item(1, 1)->text()).customDescription, QString("Second description"));

        QVERIFY(select(dialog, "AI", "Tools"));
        description->clear();
        tools->setCurrentCell(1, 1);
        tools->setCurrentCell(0, 1);
        QVERIFY(description->toPlainText().isEmpty());
        QVERIFY(save(dialog));

        cfg.load();
        QVERIFY(cfg.toolConfig(tools->item(0, 1)->text()).customDescription.isEmpty());
        const auto secondTool = cfg.toolConfig(tools->item(1, 1)->text());
        QCOMPARE(secondTool.customDescription, QString("Second description"));
        QVERIFY(!secondTool.enabled);
    }

    void toolSettingsIncludeEveryProviderTool() {
        SettingsDialog dialog;
        QVERIFY(select(dialog, "AI", "Tools"));
        auto *table = currentPage(dialog)->findChild<QTableWidget *>();
        QVERIFY(table);
        const auto &definitions = agent::providerToolDefinitions();
        QCOMPARE(table->rowCount(), definitions.size());
        for (int row = 0; row < table->rowCount(); ++row)
            QCOMPARE(table->item(row, 1)->text(), definitions.at(row).name);

        const auto typeText = table->findItems(agent::kToolTypeText, Qt::MatchExactly);
        QCOMPARE(typeText.size(), 1);
        auto *enabled = table->item(typeText.first()->row(), 0);
        const auto previousState = enabled->checkState();
        const auto newState = previousState == Qt::Checked ? Qt::Unchecked : Qt::Checked;
        enabled->setCheckState(newState);
        QVERIFY(save(dialog));

        auto &cfg = agent::AgentConfig::instance();
        cfg.load();
        QCOMPARE(cfg.toolConfig(agent::kToolTypeText).enabled, newState == Qt::Checked);
        const auto containsTypeText = [](const QJsonArray &tools, bool wrapped) {
            for (const auto &item : tools) {
                const auto tool = item.toObject();
                const auto definition = wrapped ? tool.value("function").toObject() : tool;
                if (definition.value("name").toString() == agent::kToolTypeText)
                    return true;
            }
            return false;
        };
        QCOMPARE(containsTypeText(agent::anthropicToolsArray(), false), newState == Qt::Checked);
        QCOMPARE(containsTypeText(agent::openaiToolsArray(), true), newState == Qt::Checked);
    }

    void testConnectionRequiresSignInWhenOAuthIsSelected() {
        QSettings settings;
        settings.setValue("AI/activeProvider", "openai");
        settings.setValue("AI/openaiAuthType", "oauth");
        SettingsDialog dialog;
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        QVERIFY(select(dialog, "AI", "Provider"));
        QComboBox *authTypeCombo = nullptr;
        for (auto *combo : dialog.findChildren<QComboBox *>()) {
            if (combo->findText("OAuth (Browser Sign-in)") >= 0)
                authTypeCombo = combo;
        }
        QVERIFY(authTypeCombo);
        QCOMPARE(authTypeCombo->currentData().toInt(), int(agent::AuthType::OAuth));

        QPushButton *oauthSignIn = nullptr;
        QPushButton *test = nullptr;
        for (auto *button : currentPage(dialog)->findChildren<QPushButton *>()) {
            if (button->text() == "Test Connection")
                test = button;
            else if (button->text() == "Sign In with Browser")
                oauthSignIn = button;
        }
        QVERIFY(oauthSignIn && oauthSignIn->isVisible());
        QVERIFY(test && test->isVisible());

        authTypeCombo->setCurrentIndex(authTypeCombo->findData(int(agent::AuthType::ApiKey)));
        QVERIFY(!oauthSignIn->isVisible());
        QVERIFY(test->isVisible());
        authTypeCombo->setCurrentIndex(authTypeCombo->findData(int(agent::AuthType::OAuth)));

        QString message;
        QTimer dismiss;
        connect(&dismiss, &QTimer::timeout, &dismiss, [&] {
            auto *modal = QApplication::activeModalWidget();
            if (!modal || modal->windowTitle() != "Test Connection")
                return;
            for (auto *label : modal->findChildren<QLabel *>())
                message += label->text();
            modal->close();
        });
        dismiss.start(20);
        test->click();
        QVERIFY(message.contains("Please sign in with OAuth first."));
    }

    void connectionTestUsesTheFinalProviderOutcome_data() {
        QTest::addColumn<QString>("type");
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<QString>("message");
        QTest::newRow("complete") << QStringLiteral("application/json")
            << QByteArray(R"({"choices":[{"finish_reason":"stop","message":{"content":"OK"}}]})")
            << QStringLiteral("Connection successful!");
        QTest::newRow("token limit") << QStringLiteral("application/json")
            << QByteArray(R"({"choices":[{"finish_reason":"length","message":{"content":"partial"}}]})")
            << QStringLiteral("The reply reached a token limit");
        QTest::newRow("truncated stream") << QStringLiteral("text/event-stream")
            << QByteArray("data: {\"choices\":[{\"delta\":{\"content\":\"partial\"}}]}\n\n")
            << QStringLiteral("The response stream ended before it finished.");
    }

    void connectionTestUsesTheFinalProviderOutcome() {
        QFETCH(QString, type);
        QFETCH(QByteArray, body);
        QFETCH(QString, message);
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        connect(&server, &QTcpServer::newConnection, this, [&] {
            auto *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket,
                    [&, socket, parser = mcp::McpHttpParser{}]() mutable {
                if (!parser.feed(socket->readAll()))
                    return;
                mcp::HttpResponse response;
                response.headers = {{"Content-Type", type}, {"Connection", "close"}};
                response.body = body;
                socket->write(response.toBytes());
                socket->disconnectFromHost();
            });
        });

        SettingsDialog dialog;
        QVERIFY(select(dialog, "AI", "Provider"));
        auto *page = currentPage(dialog);
        auto *provider = page->findChild<QComboBox *>("agentProvider");
        auto *url = page->findChild<QLineEdit *>("localAgentServerUrl");
        auto *model = page->findChild<QComboBox *>("agentModel");
        auto *flavor = page->findChild<QComboBox *>("localAgentApiFlavor");
        QVERIFY(provider && url && model && flavor);
        provider->setCurrentIndex(provider->findData(agent::kLocalProviderId));
        url->setText(QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.serverPort()));
        flavor->setCurrentIndex(flavor->findData(int(agent::LocalApiFlavor::Auto)));
        model->setEditText("synthetic-model");
        const auto buttons = page->findChildren<QPushButton *>();
        auto test = std::find_if(buttons.cbegin(), buttons.cend(), [](const QPushButton *button) {
            return button->text() == "Test Connection";
        });
        QVERIFY(test != buttons.cend());

        QStringList results;
        QTimer dismiss;
        connect(&dismiss, &QTimer::timeout, &dismiss, [&] {
            auto *modal = QApplication::activeModalWidget();
            if (!modal || modal->windowTitle() != "Test Connection")
                return;
            QString text;
            for (auto *label : modal->findChildren<QLabel *>())
                text += label->text();
            results.append(text);
            modal->close();
        });
        dismiss.start(10);
        (*test)->click();
        QTRY_COMPARE(results.size(), 1);
        QVERIFY2(results.front().contains(message), qPrintable(results.front()));
        QCoreApplication::processEvents();
        QCOMPARE(results.size(), 1);
        QVERIFY((*test)->isEnabled());
    }

    void changingOAuthEndpointInvalidatesUnboundCredentials() {
        QSettings settings;
        settings.setValue("AI/activeProvider", "openai");
        settings.setValue("AI/openaiAuthType", "oauth");
        settings.setValue("AI/openaiOAuthClientId", "test-client");
        settings.setValue("AI/openaiOAuthTokenEndpoint", "https://issuer.example.test/token");

        auto &storage = agent::TokenStorage::instance();
        storage.saveTokens("openai", "access", "refresh", QDateTime::currentDateTimeUtc().addSecs(3600));
        const auto cleanup = qScopeGuard([&] { storage.clearTokens("openai"); });
        SettingsDialog dialog;
        QVERIFY(select(dialog, "AI", "Provider"));
        auto *status = currentPage(dialog)->findChild<QLabel *>("oauthStatus");
        auto *endpoint = currentPage(dialog)->findChild<QLineEdit *>("oauthTokenEndpoint");
        QVERIFY(status && endpoint);
        QVERIFY(status->text().startsWith("Signed in"));

        endpoint->setText("https://different.example.test/token");
        QCOMPARE(status->text(), QString("Not signed in"));
        QVERIFY(save(dialog));
        QString access, refresh;
        QDateTime expiry;
        QVERIFY(!storage.loadTokens("openai", access, refresh, expiry));
    }

    void startupScriptPreviewUsesEditorTokenColors() {
        ConnectDialog dialog;
        session::SessionConfig config;
        config.setStartupScriptSource("SET $VALUE \"Safe\"\nTYPE \"$VALUE\"\nPRESS ENTER");
        dialog.setSessionConfig(config);
        auto *preview = dialog.findChild<QPlainTextEdit *>("startupScriptPreview");
        QVERIFY(preview);
        QCOMPARE(preview->toPlainText(), config.startupScriptSource());
        const auto colorAt = [preview](int block, int position) {
            for (const auto &range : preview->document()->findBlockByNumber(block).layout()->formats()) {
                if (position >= range.start && position < range.start + range.length)
                    return range.format.foreground().color();
            }
            return QColor();
        };

        const bool dark = preview->palette().color(QPalette::Base).lightness() < 128;
        const QColor command(dark ? "#4CAF50" : "#2E7D32");
        const QColor variable(dark ? "#F44336" : "#C62828");
        QTRY_COMPARE(colorAt(0, 0), command);
        QCOMPARE(colorAt(0, 4), variable);
        QCOMPARE(colorAt(1, 6), variable);
        QCOMPARE(colorAt(2, 6), variable);
    }

    void recordOAuthUrl(const QUrl &url) { m_browserUrl = url; }

  private:
    static QComboBox *providerSelector(QWidget *page) {
        for (auto *combo : page->findChildren<QComboBox *>())
            if (combo->findData(QString("anthropic")) >= 0)
                return combo;
        return nullptr;
    }

    static bool save(SettingsDialog &dialog) {
        auto *button = dialog.findChild<QPushButton *>("settingsSaveButton");
        if (!button)
            return false;
        QTimer dismiss;
        connect(&dismiss, &QTimer::timeout, &dismiss, [] {
            if (auto *modal = QApplication::activeModalWidget())
                modal->close();
        });
        dismiss.start(20);
        button->click();
        return true;
    }

    static bool select(SettingsDialog &dialog, const QString &parent, const QString &child) {
        auto *tree = dialog.findChild<QTreeWidget *>();
        for (QTreeWidgetItem *item : tree->findItems(child, Qt::MatchExactly | Qt::MatchRecursive)) {
            if (item->parent() && item->parent()->text(0) == parent) {
                tree->setCurrentItem(item);
                return true;
            }
        }
        return false;
    }
    static QObject *findTerminalThemePage(SettingsDialog &dialog) {
        for (QObject *o : dialog.findChildren<QObject *>())
            if (o->metaObject()->indexOfSignal("applyToAllRequested(ui::themes::TerminalTheme)") >= 0)
                return o;
        return nullptr;
    }

    // The settings pages are the dialog's first stacked widget
    static QWidget *currentPage(SettingsDialog &dialog) {
        auto *stack = dialog.findChild<QStackedWidget *>();
        return stack ? stack->currentWidget() : nullptr;
    }

    QUrl m_browserUrl;
    QTemporaryDir m_dir;
};

QTEST_MAIN(TestSettingsSaveAllPages)
#include "test_settings_save_all_pages.moc"
