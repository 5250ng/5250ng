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

#pragma once

#include "agent/auth/auth_method.h"
#include "agent/auth/oauth_config.h"
#include "agent/local_api.h"
#include "session_settings_dialog.h"
#include "ui/themes/manager.h"
#include "ui/themes/terminal_theme.h"
#include <QtUiStyle/BaseFramelessDialog.h>
#include <QByteArray>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QPushButton>
#include <QSet>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTextEdit>
#include <QTreeWidget>
#include <QVBoxLayout>

class QListWidget;
class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

namespace agent {
class OAuthAuth;
class Provider;
struct LocalProviderConfig;
}

class SettingsDialog : public qt_ui_style::BaseFramelessDialog {
    Q_OBJECT

  public:
    explicit SettingsDialog(QWidget *parent = nullptr);
    ~SettingsDialog();

    /// Access the embedded 5250 theme editor so callers can wire up signals.
    SessionSettingsDialog *terminalThemeEditor() const { return m_terminalThemePage; }

    /// Pre-select a terminal theme in the embedded editor.
    void setTerminalTheme(const ui::themes::TerminalTheme &theme);
    void setMcpBearerToken(const QByteArray &token);

  signals:
    void terminalThemeApplyToAllRequested(const ui::themes::TerminalTheme &theme);
    void agentConfigChanged();

  private slots:
    void onCategoryChanged(QTreeWidgetItem *current, QTreeWidgetItem *previous);
    void onCloseClicked();
    void onSaveClicked();

  private:
    void savePage(QWidget *page);
    void setupUI();
    QWidget *buildThemePage();
    QWidget *buildScriptsEditorPage();
    QWidget *buildScriptsExecutionPage();
    QWidget *buildMacrosPage();
    QWidget *buildAgentPanelPage();
    QWidget *buildProviderPage();
    QWidget *buildInstructionsPage();
    QWidget *buildApprovalsPage();
    QWidget *buildMcpServerPage();
    QWidget *buildToolsPage();
    void onToolsTableSelectionChanged();
    void updateToolDescription(int row, const QString &description);
    void ensureThemesLoaded();
    void onAgentProviderChanged(int index);
    void onAgentAuthTypeChanged(int index);
    void onAgentTestClicked();
    void onDiscoverModelsClicked();
    void cancelModelDiscovery();
    void finishAgentTest();
    bool validateLocalProvider();
    agent::LocalProviderConfig localConfigFromFields() const;
    void scheduleLocalApiDetection();
    void cancelLocalApiDetection();
    void startLocalApiDetection();
    void updateLocalApiLabel(bool checking = false);
    void saveProviderSettings();
    void saveApprovals();
    void onOAuthSignInClicked();
    void onOAuthSignOutClicked();
    void finishOAuthSignIn(bool deferDeletion = false);
    void updateOAuthStatus();
    agent::OAuthConfig oauthFields() const;
    bool savedTokenMatchesOAuthFields(const QString &providerId, QDateTime &expiresAt) const;
    void onMacrosSaveClicked();
    void saveScriptEditorSettings();
    void saveScriptExecutionSettings();
    void onMcpSaveClicked();

    QSplitter *m_splitter;
    QTreeWidget *m_categoryTree;
    QStackedWidget *m_pages;
    QLabel *m_pageTitle;

    // Application Theme page widgets
    QWidget *m_themePage;
    QComboBox *m_themeCombo;

    // 5250 Theme page (embedded SessionSettingsDialog)
    SessionSettingsDialog *m_terminalThemePage;

    // Bottom bar
    QPushButton *m_saveBtn;

    // Script editor and execution pages
    QWidget *m_scriptsEditorPage;
    QWidget *m_scriptsExecutionPage;
    QSpinBox *m_defaultTimeoutSpin;
    QSpinBox *m_defaultDelaySpin;
    QSpinBox *m_defaultJitterMinSpin;
    QSpinBox *m_defaultJitterMaxSpin;
    QCheckBox *m_confirmDeleteCheck;
    QComboBox *m_scriptEditorCombo;

    // Scripts Recording page widgets (formerly Macros)
    QWidget *m_macrosPage;
    QCheckBox *m_recordTimingsCheck;

    // Agent Panel
    QWidget *m_agentPanelPage;
    QCheckBox *m_showAgentPanelCheck;

    // Provider
    QWidget *m_providerPage;
    QTreeWidgetItem *m_providerItem;
    QComboBox *m_agentProviderCombo;
    QComboBox *m_agentModelCombo;
    QPushButton *m_discoverModelsBtn;
    QLabel *m_discoveredModelsStatus;
    QNetworkAccessManager *m_modelNetwork;
    QNetworkReply *m_modelReply = nullptr;
    QSpinBox *m_agentResponseTokenLimitSpin;
    QCheckBox *m_streamResponsesCheck;
    QLabel *m_localServerUrlLabel;
    QLineEdit *m_localServerUrlEdit;
    QLabel *m_localProviderError;
    QLabel *m_localApiFlavorLabel;
    QComboBox *m_localApiFlavorCombo;
    QTimer *m_localProbeTimer;
    QObject *m_localProbe = nullptr;
    QUrl m_localKeyOrigin;
    agent::LocalApiFlavor m_localDetectedFlavor = agent::LocalApiFlavor::Auto;
    QPushButton *m_agentTestBtn;
    agent::Provider *m_agentTestProvider = nullptr;
    QComboBox *m_agentAuthTypeCombo;
    QWidget *m_agentAuthLabel;
    QWidget *m_apiKeyPage;
    QWidget *m_oauthPage;

    QLineEdit *m_agentApiKeyEdit;
    QLabel *m_agentApiKeyLabel;

    QLineEdit *m_oauthClientIdEdit;
    QLineEdit *m_oauthAuthEndpointEdit;
    QLineEdit *m_oauthTokenEndpointEdit;
    QLineEdit *m_oauthScopeEdit;
    QPushButton *m_oauthSignInBtn;
    QPushButton *m_oauthSignOutBtn;
    QLabel *m_oauthStatusLabel;
    QLabel *m_oauthNote;
    agent::OAuthAuth *m_activeOAuth = nullptr;
    QSet<QString> m_oauthTokenChanges;

    struct ProviderDraft {
        QString apiKey;
        QString model;
        agent::AuthType authType = agent::AuthType::ApiKey;
        agent::OAuthConfig oauth;
        QString serverUrl;
        agent::LocalApiFlavor localFlavor = agent::LocalApiFlavor::Auto;
        agent::LocalApiFlavor localDetected = agent::LocalApiFlavor::Auto;

        bool operator==(const ProviderDraft &other) const;
    };
    ProviderDraft savedProviderDraft(const QString &providerId) const;
    void rememberProviderDraft();
    QMap<QString, ProviderDraft> m_providerDrafts;
    QString m_currentProviderId;

    // Instructions
    QWidget *m_instructionsPage;
    QTextEdit *m_agentSystemPromptEdit;

    // Approvals
    QWidget *m_approvalsPage;
    QCheckBox *m_autoAcceptToolCallsCheck;
    QListWidget *m_allowedFileFolders;

    // MCP Server page widgets
    QWidget *m_mcpPage;
    QCheckBox *m_mcpAutoStartCheck;
    QSpinBox *m_mcpPortSpin;
    QLineEdit *m_mcpBearerTokenEdit;
    QPushButton *m_mcpCopyBearerToken;

    // Tools page (unified)
    QWidget *m_toolsPage;
    QTableWidget *m_toolsTable;
    QLabel *m_toolDetailDefaultDesc;
    QTextEdit *m_toolDetailCustomDesc;
    QLabel *m_toolDetailParams;

    QSet<QWidget *> m_visitedPages; // pages shown since the dialog opened
};
