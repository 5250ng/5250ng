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

#include "settings_dialog.h"
#include "script_editor_window.h"
#include "agent/config.h"
#include "agent/tool_definitions.h"
#include "core/macro_config.h"
#include "core/script_config.h"
#include "ui/themes/app_theme_setting.h"
#include "agent/auth/oauth_auth.h"
#include "agent/auth/token_storage.h"
#include "agent/providers/anthropic_provider.h"
#include "agent/providers/openai_provider.h"
#include <utility>
#include <QTimer>
#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QListWidget>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QUrl>
#include <QUrlQuery>
#include <QtUiStyle/StyledMessageBox.h>
#include <QGroupBox>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <limits>

SettingsDialog::SettingsDialog(QWidget *parent) : qt_ui_style::BaseFramelessDialog(parent) {
    setupUI();
    ensureThemesLoaded();
}

SettingsDialog::~SettingsDialog() {}

void SettingsDialog::setTerminalTheme(const ui::themes::TerminalTheme &theme) {
    if (m_terminalThemePage) {
        m_terminalThemePage->setTheme(theme);
    }
}

void SettingsDialog::setMcpBearerToken(const QByteArray &token) {
    m_mcpBearerTokenEdit->setText(QString::fromLatin1(token));
    m_mcpCopyBearerToken->setEnabled(!token.isEmpty());
}

void SettingsDialog::setupUI() {
    setWindowTitle("Settings");
    resize(850, 650);

    QVBoxLayout *rootLayout = contentLayout();
    rootLayout->setContentsMargins(8, 8, 8, 8);
    rootLayout->setSpacing(6);
    m_splitter = new QSplitter(Qt::Horizontal, this);

    m_categoryTree = new QTreeWidget(this);
    m_categoryTree->setHeaderHidden(true);
    m_categoryTree->setAccessibleName("Settings categories");
    m_pages = new QStackedWidget(this);
    m_pageTitle = new QLabel(this);
    QFont titleFont = m_pageTitle->font();
    titleFont.setBold(true);
    if (titleFont.pointSizeF() > 0)
        titleFont.setPointSizeF(titleFont.pointSizeF() + 2);
    m_pageTitle->setFont(titleFont);

    auto addSection = [this](const QString &title) {
        auto *section = new QTreeWidgetItem(m_categoryTree, {title});
        section->setFlags(section->flags() & ~Qt::ItemIsSelectable);
        QFont font = m_categoryTree->font();
        font.setBold(true);
        section->setFont(0, font);
        section->setExpanded(true);
        return section;
    };
    auto addPage = [this](QTreeWidgetItem *section, const QString &title, QWidget *page) {
        auto *item = new QTreeWidgetItem(section, {title});
        item->setData(0, Qt::UserRole, m_pages->addWidget(page));
        return item;
    };

    agent::AgentConfig::instance().load();
    core::ScriptConfig::instance().load();
    auto *appearance = addSection("Appearance");
    m_themePage = buildThemePage();
    auto *firstPage = addPage(appearance, "Application", m_themePage);

    m_terminalThemePage = new SessionSettingsDialog(this);
    m_terminalThemePage->setWindowFlags(Qt::Widget);
    m_terminalThemePage->setWindowTitle(QString());
    m_terminalThemePage->setEmbeddedMode(true);
    addPage(appearance, "Terminal", m_terminalThemePage);

    auto *scripts = addSection("Scripts");
    addPage(scripts, "Editor & Library", m_scriptsEditorPage = buildScriptsEditorPage());
    addPage(scripts, "Execution", m_scriptsExecutionPage = buildScriptsExecutionPage());
    addPage(scripts, "Recording", m_macrosPage = buildMacrosPage());

    auto *ai = addSection("AI");
    addPage(ai, "Agent Panel", m_agentPanelPage = buildAgentPanelPage());
    m_providerItem = addPage(ai, "Provider", m_providerPage = buildProviderPage());
    addPage(ai, "Instructions", m_instructionsPage = buildInstructionsPage());
    addPage(ai, "Approvals", m_approvalsPage = buildApprovalsPage());

    addPage(ai, "Tools", m_toolsPage = buildToolsPage());

    auto *integrations = addSection("Integrations");
    addPage(integrations, "MCP Server", m_mcpPage = buildMcpServerPage());

    // Forward the embedded editor's signals
    connect(m_terminalThemePage, &SessionSettingsDialog::applyToAllRequested,
            this, &SettingsDialog::terminalThemeApplyToAllRequested);

    QFrame *pagesFrame = new QFrame(this);
    pagesFrame->setFrameShape(QFrame::StyledPanel);
    pagesFrame->setFrameShadow(QFrame::Sunken);
    QVBoxLayout *pagesFrameLayout = new QVBoxLayout(pagesFrame);
    pagesFrameLayout->setContentsMargins(0, 0, 0, 0);
    m_pageTitle->setContentsMargins(12, 10, 12, 2);
    pagesFrameLayout->addWidget(m_pageTitle);
    pagesFrameLayout->addWidget(m_pages, 1);

    m_splitter->addWidget(m_categoryTree);
    m_splitter->addWidget(pagesFrame);
    m_splitter->setChildrenCollapsible(false);
    m_splitter->setStretchFactor(1, 1);
    m_splitter->setSizes({180, 650});

    rootLayout->addWidget(m_splitter, 1);

    // Bottom buttons
    QHBoxLayout *btnLayout = new QHBoxLayout();
    btnLayout->addStretch();
    m_saveBtn = new QPushButton("Save", this);
    m_saveBtn->setObjectName("settingsSaveButton");
    connect(m_saveBtn, &QPushButton::clicked, this,
            &SettingsDialog::onSaveClicked);
    btnLayout->addWidget(m_saveBtn);
    QPushButton *closeBtn = new QPushButton("Close", this);
    connect(closeBtn, &QPushButton::clicked, this,
            &SettingsDialog::onCloseClicked);
    btnLayout->addWidget(closeBtn);
    rootLayout->addLayout(btnLayout);

    connect(m_categoryTree, &QTreeWidget::currentItemChanged, this,
            &SettingsDialog::onCategoryChanged);
    // Remember every page shown, so Save writes all of them
    m_categoryTree->setCurrentItem(firstPage);
}

QWidget *SettingsDialog::buildThemePage() {
    QWidget *page = new QWidget(this);
    QVBoxLayout *v = new QVBoxLayout(page);
    QLabel *label = new QLabel("Application theme:", page);
    m_themeCombo = new QComboBox(page);
    label->setBuddy(m_themeCombo);
    v->addWidget(label);
    v->addWidget(m_themeCombo);
    v->addStretch();

    // Populated by ensureThemesLoaded() which runs immediately after setupUI()
    // Theme is applied only when the user clicks Save (via onSaveClicked)

    return page;
}

QWidget *SettingsDialog::buildProviderPage() {
    const auto &cfg = agent::AgentConfig::instance();

    QWidget *page = new QWidget(this);
    QVBoxLayout *layout = new QVBoxLayout(page);
    layout->setSpacing(12);

    auto *providerForm = new QFormLayout();
    m_agentProviderCombo = new QComboBox(page);
    m_agentProviderCombo->setObjectName("agentProvider");
    m_agentProviderCombo->addItem("OpenAI", "openai");
    m_agentProviderCombo->addItem("Claude (Anthropic)", "anthropic");
    m_agentProviderCombo->addItem(tr("Local AI"), agent::kLocalProviderId);
    providerForm->addRow("Provider:", m_agentProviderCombo);
    m_localServerUrlEdit = new QLineEdit(page);
    m_localServerUrlEdit->setObjectName("localAgentServerUrl");
    m_localServerUrlEdit->setPlaceholderText("http://localhost:11434/v1");
    m_localServerUrlLabel = new QLabel("Server URL:", page);
    m_localServerUrlLabel->setBuddy(m_localServerUrlEdit);
    providerForm->addRow(m_localServerUrlLabel, m_localServerUrlEdit);
    m_localApiFlavorCombo = new QComboBox(page);
    m_localApiFlavorCombo->setObjectName("localAgentApiFlavor");
    for (auto flavor : {agent::LocalApiFlavor::Auto, agent::LocalApiFlavor::ChatCompletions,
                        agent::LocalApiFlavor::Responses, agent::LocalApiFlavor::Messages,
                        agent::LocalApiFlavor::Ollama}) {
        m_localApiFlavorCombo->addItem(agent::localApiName(flavor), int(flavor));
    }
    m_localApiFlavorLabel = new QLabel(tr("API flavour"), page);
    m_localApiFlavorLabel->setBuddy(m_localApiFlavorCombo);
    providerForm->addRow(m_localApiFlavorLabel, m_localApiFlavorCombo);
    m_localProviderError = new QLabel(page);
    m_localProviderError->setObjectName("localAgentProviderError");
    m_localProviderError->setWordWrap(true);
    m_localProviderError->hide();
    providerForm->addRow(m_localProviderError);

    m_localProbeTimer = new QTimer(page);
    m_localProbeTimer->setSingleShot(true);
    m_localProbeTimer->setInterval(300);
    connect(m_localProbeTimer, &QTimer::timeout, this, &SettingsDialog::startLocalApiDetection);

    m_agentModelCombo = new QComboBox(page);
    m_agentModelCombo->setObjectName("agentModel");
    m_agentModelCombo->setInsertPolicy(QComboBox::NoInsert);
    m_agentModelCombo->setEditable(true);
    m_discoverModelsBtn = new QPushButton("Refresh Models", page);
    m_discoverModelsBtn->setObjectName("refreshAgentModels");
    auto *modelRow = new QHBoxLayout();
    modelRow->addWidget(m_agentModelCombo, 1);
    modelRow->addWidget(m_discoverModelsBtn);
    auto *modelLabel = new QLabel("&Model", page);
    modelLabel->setBuddy(m_agentModelCombo);
    providerForm->addRow(modelLabel, modelRow);
    m_discoveredModelsStatus = new QLabel(page);
    m_discoveredModelsStatus->setObjectName("discoveredAgentModelStatus");
    m_discoveredModelsStatus->setTextFormat(Qt::PlainText);
    m_discoveredModelsStatus->setWordWrap(true);
    m_discoveredModelsStatus->hide();
    providerForm->addRow(m_discoveredModelsStatus);
    m_modelNetwork = new QNetworkAccessManager(page);
    m_agentResponseTokenLimitSpin = new QSpinBox(page);
    m_agentResponseTokenLimitSpin->setObjectName("agentResponseTokenLimit");
    m_agentResponseTokenLimitSpin->setRange(0, std::numeric_limits<int>::max());
    m_agentResponseTokenLimitSpin->setSpecialValueText("Default");
    m_agentResponseTokenLimitSpin->setValue(cfg.responseTokenLimit());
    providerForm->addRow("Response token limit", m_agentResponseTokenLimitSpin);
    m_streamResponsesCheck = new QCheckBox("Stream responses", page);
    m_streamResponsesCheck->setObjectName("agentStreamResponses");
    m_streamResponsesCheck->setChecked(cfg.streamResponses());
    m_streamResponsesCheck->setToolTip("Show replies as the provider sends them.");
    providerForm->addRow(m_streamResponsesCheck);
    m_agentAuthTypeCombo = new QComboBox(page);
    m_agentAuthTypeCombo->addItem("API Key", static_cast<int>(agent::AuthType::ApiKey));
    m_agentAuthTypeCombo->addItem("OAuth (Browser Sign-in)", static_cast<int>(agent::AuthType::OAuth));
    providerForm->addRow("Authentication:", m_agentAuthTypeCombo);
    m_agentAuthLabel = providerForm->labelForField(m_agentAuthTypeCombo);
    layout->addLayout(providerForm);

    auto *apiKeyPage = m_apiKeyPage = new QWidget(page);
    auto *apiKeyLayout = new QFormLayout(apiKeyPage);
    apiKeyLayout->setContentsMargins(0, 0, 0, 0);
    m_agentApiKeyEdit = new QLineEdit(apiKeyPage);
    m_agentApiKeyEdit->setObjectName("agentApiKey");
    m_agentApiKeyEdit->setEchoMode(QLineEdit::Password);
    m_agentApiKeyLabel = new QLabel(apiKeyPage);
    m_agentApiKeyLabel->setBuddy(m_agentApiKeyEdit);
    apiKeyLayout->addRow(m_agentApiKeyLabel, m_agentApiKeyEdit);
    layout->addWidget(apiKeyPage);

    auto *oauthPage = m_oauthPage = new QWidget(page);
    QVBoxLayout *oauthLayout = new QVBoxLayout(oauthPage);
    oauthLayout->setContentsMargins(0, 0, 0, 0);

    auto *oauthForm = new QFormLayout();
    m_oauthClientIdEdit = new QLineEdit(oauthPage);
    oauthForm->addRow("Client ID:", m_oauthClientIdEdit);
    m_oauthAuthEndpointEdit = new QLineEdit(oauthPage);
    oauthForm->addRow("Authorization URL:", m_oauthAuthEndpointEdit);
    m_oauthTokenEndpointEdit = new QLineEdit(oauthPage);
    m_oauthTokenEndpointEdit->setObjectName("oauthTokenEndpoint");
    oauthForm->addRow("Token URL:", m_oauthTokenEndpointEdit);
    m_oauthScopeEdit = new QLineEdit(oauthPage);
    oauthForm->addRow("Scope:", m_oauthScopeEdit);
    oauthLayout->addLayout(oauthForm);

    m_oauthNote = new QLabel(oauthPage);
    m_oauthNote->setWordWrap(true);
    m_oauthNote->setText("Anthropic OAuth requires a registered client ID and is restricted to first-party applications.");
    oauthLayout->addWidget(m_oauthNote);

    QHBoxLayout *oauthBtnRow = new QHBoxLayout();
    m_oauthSignInBtn = new QPushButton("Sign In with Browser", oauthPage);
    m_oauthSignOutBtn = new QPushButton("Sign Out", oauthPage);
    m_oauthStatusLabel = new QLabel("Not signed in", oauthPage);
    m_oauthStatusLabel->setObjectName("oauthStatus");
    m_oauthStatusLabel->setStyleSheet("color: gray; font-style: italic;");
    oauthBtnRow->addWidget(m_oauthSignInBtn);
    oauthBtnRow->addWidget(m_oauthSignOutBtn);
    oauthBtnRow->addWidget(m_oauthStatusLabel, 1);
    oauthLayout->addLayout(oauthBtnRow);

    layout->addWidget(oauthPage);

    m_agentTestBtn = new QPushButton("Test Connection", page);
    layout->addWidget(m_agentTestBtn, 0, Qt::AlignLeft);
    layout->addStretch();

    const int savedProviderIndex = m_agentProviderCombo->findData(cfg.activeProviderId());
    const int providerIdx = qMax(0, savedProviderIndex);
    m_agentProviderCombo->setCurrentIndex(providerIdx);
    onAgentProviderChanged(providerIdx);

    connect(m_agentProviderCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &SettingsDialog::onAgentProviderChanged);
    connect(m_agentAuthTypeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &SettingsDialog::onAgentAuthTypeChanged);
    connect(m_agentTestBtn, &QPushButton::clicked, this, &SettingsDialog::onAgentTestClicked);
    connect(m_discoverModelsBtn, &QPushButton::clicked, this, &SettingsDialog::onDiscoverModelsClicked);
    for (auto *input : {m_localServerUrlEdit, m_agentApiKeyEdit, m_oauthClientIdEdit, m_oauthTokenEndpointEdit})
        connect(input, &QLineEdit::textChanged, this, &SettingsDialog::cancelModelDiscovery);
    connect(m_localServerUrlEdit, &QLineEdit::textChanged, this, [this] {
        finishAgentTest();
        const auto origin = agent::localServerUrl(m_localServerUrlEdit->text());
        if (!origin.isEmpty()) {
            if (!m_localKeyOrigin.isEmpty() && !agent::sameLocalOrigin(origin, m_localKeyOrigin)) {
                const QSignalBlocker credentialSignal(m_agentApiKeyEdit);
                m_agentApiKeyEdit->clear();
            }
            m_localKeyOrigin = origin;
        }
        m_localDetectedFlavor = agent::LocalApiFlavor::Auto;
        scheduleLocalApiDetection();
    });
    connect(m_localApiFlavorCombo, &QComboBox::currentIndexChanged, this, [this] {
        cancelModelDiscovery();
        finishAgentTest();
        scheduleLocalApiDetection();
    });
    connect(m_agentApiKeyEdit, &QLineEdit::textChanged, this, [this] {
        finishAgentTest();
        if (m_currentProviderId != agent::kLocalProviderId)
            return;
        const auto config = localConfigFromFields();
        const auto server = agent::localServerUrl(config.serverUrl);
        m_localKeyOrigin = server;
        const auto saved = agent::localServerUrl(agent::AgentConfig::instance().localProvider().serverUrl);
        if (config.flavor == agent::LocalApiFlavor::Auto && agent::sameLocalOrigin(server, saved) &&
            agent::isProbeableLocalUrl(server)) {
            m_localDetectedFlavor = agent::LocalApiFlavor::Auto;
            scheduleLocalApiDetection();
        }
    });
    connect(m_agentModelCombo, &QComboBox::editTextChanged, m_localProviderError, &QLabel::hide);
    connect(m_oauthSignInBtn, &QPushButton::clicked, this, &SettingsDialog::onOAuthSignInClicked);
    connect(m_oauthSignOutBtn, &QPushButton::clicked, this, &SettingsDialog::onOAuthSignOutClicked);
    connect(m_oauthClientIdEdit, &QLineEdit::textChanged, this, &SettingsDialog::updateOAuthStatus);
    connect(m_oauthTokenEndpointEdit, &QLineEdit::textChanged, this, &SettingsDialog::updateOAuthStatus);

    auto *scroll = new QScrollArea(this);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(page);
    return scroll;
}

QWidget *SettingsDialog::buildAgentPanelPage() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    m_showAgentPanelCheck = new QCheckBox("Show the agent panel when opening a terminal session", page);
    m_showAgentPanelCheck->setChecked(agent::AgentConfig::instance().showPanelForNewSessions());
    layout->addWidget(m_showAgentPanelCheck);
    auto *hint = new QLabel("Use View → Agent Panel to show or hide it in the current tab.", page);
    hint->setWordWrap(true);
    layout->addWidget(hint);
    layout->addStretch();
    return page;
}

QWidget *SettingsDialog::buildInstructionsPage() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    auto *label = new QLabel("System prompt:", page);
    m_agentSystemPromptEdit = new QTextEdit(page);
    m_agentSystemPromptEdit->setAcceptRichText(false);
    m_agentSystemPromptEdit->setPlainText(agent::AgentConfig::instance().systemPrompt());
    label->setBuddy(m_agentSystemPromptEdit);
    layout->addWidget(label);
    layout->addWidget(m_agentSystemPromptEdit, 1);
    return page;
}

QWidget *SettingsDialog::buildApprovalsPage() {
    const auto &cfg = agent::AgentConfig::instance();
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    // Auto-accept settings
    QGroupBox *dangerGroup = new QGroupBox("Allow without confirmation", page);
    QVBoxLayout *dangerLayout = new QVBoxLayout(dangerGroup);

    QLabel *autoAcceptWarning = new QLabel(dangerGroup);
    autoAcceptWarning->setWordWrap(true);
    autoAcceptWarning->setText(
        "This option lets the agent send input and run scripts immediately. "
        "Automatic actions can change a live session or cause data loss.");
    dangerLayout->addWidget(autoAcceptWarning);

    m_autoAcceptToolCallsCheck = new QCheckBox("Terminal actions and scripts", dangerGroup);
    m_autoAcceptToolCallsCheck->setChecked(cfg.autoAcceptToolCalls());
    dangerLayout->addWidget(m_autoAcceptToolCallsCheck);
    layout->addWidget(dangerGroup);

    auto *filesGroup = new QGroupBox("Allowed folders", page);
    auto *filesLayout = new QVBoxLayout(filesGroup);
    auto *hint = new QLabel("The agent asks before reading, listing, or writing files. "
                            "Add folders to limit where it can request access. "
                            "An empty list allows requests for any folder.", filesGroup);
    hint->setWordWrap(true);
    filesLayout->addWidget(hint);

    m_allowedFileFolders = new QListWidget(filesGroup);
    m_allowedFileFolders->setObjectName("agentAllowedFileFolders");
    m_allowedFileFolders->setAccessibleName("Allowed folders for AI file tools");
    m_allowedFileFolders->addItems(cfg.allowedFileFolders());
    filesLayout->addWidget(m_allowedFileFolders, 1);
    auto *actions = new QHBoxLayout();
    auto *add = new QPushButton("Add Folder…", filesGroup);
    auto *remove = new QPushButton("Remove Folder", filesGroup);
    remove->setEnabled(false);
    actions->addWidget(add);
    actions->addWidget(remove);
    actions->addStretch();
    filesLayout->addLayout(actions);
    connect(add, &QPushButton::clicked, this, [this] {
        const QString selected = QFileDialog::getExistingDirectory(this, "Select a Folder",
                                                                   QDir::homePath());
        if (selected.isEmpty())
            return;
        const QString canonical = QFileInfo(selected).canonicalFilePath();
        if (!canonical.isEmpty() && m_allowedFileFolders->findItems(canonical, Qt::MatchExactly).isEmpty()) {
            m_allowedFileFolders->addItem(canonical);
            m_allowedFileFolders->setCurrentRow(m_allowedFileFolders->count() - 1);
        }
    });
    connect(m_allowedFileFolders, &QListWidget::currentRowChanged, remove,
            [remove](int row) { remove->setEnabled(row >= 0); });
    connect(remove, &QPushButton::clicked, this, [this] {
        delete m_allowedFileFolders->takeItem(m_allowedFileFolders->currentRow());
    });
    layout->addWidget(filesGroup, 1);

    return page;
}

QWidget *SettingsDialog::buildToolsPage() {
    auto &cfg = agent::AgentConfig::instance();

    QWidget *page = new QWidget(this);
    QVBoxLayout *layout = new QVBoxLayout(page);
    layout->setSpacing(8);

    // Toolbar
    QHBoxLayout *toolbar = new QHBoxLayout();
    QPushButton *enableAllBtn = new QPushButton("Enable All", page);
    QPushButton *disableAllBtn = new QPushButton("Disable All", page);
    toolbar->addWidget(enableAllBtn);
    toolbar->addWidget(disableAllBtn);
    toolbar->addStretch();
    layout->addLayout(toolbar);

    connect(enableAllBtn, &QPushButton::clicked, this, [this]() {
        for (int r = 0; r < m_toolsTable->rowCount(); ++r)
            m_toolsTable->item(r, 0)->setCheckState(Qt::Checked);
    });
    connect(disableAllBtn, &QPushButton::clicked, this, [this]() {
        for (int r = 0; r < m_toolsTable->rowCount(); ++r)
            m_toolsTable->item(r, 0)->setCheckState(Qt::Unchecked);
    });

    // Table
    const auto &tools = agent::providerToolDefinitions();
    m_toolsTable = new QTableWidget(tools.size(), 4, page);
    m_toolsTable->setAccessibleName("Agent tools");
    m_toolsTable->setHorizontalHeaderLabels({"Enabled", "Tool", "Description", "Parameters"});
    m_toolsTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_toolsTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_toolsTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_toolsTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_toolsTable->verticalHeader()->setVisible(false);
    m_toolsTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_toolsTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_toolsTable->setEditTriggers(QAbstractItemView::NoEditTriggers);

    for (int i = 0; i < tools.size(); ++i) {
        const auto &tool = tools[i];
        const QString &name = tool.name;
        agent::ToolConfig tc = cfg.toolConfig(name);

        // Enabled checkbox item
        auto *checkItem = new QTableWidgetItem();
        checkItem->setCheckState(tc.enabled ? Qt::Checked : Qt::Unchecked);
        m_toolsTable->setItem(i, 0, checkItem);

        // Tool name (bold)
        auto *nameItem = new QTableWidgetItem(name);
        QFont boldFont = nameItem->font();
        boldFont.setBold(true);
        nameItem->setFont(boldFont);
        m_toolsTable->setItem(i, 1, nameItem);

        m_toolsTable->setItem(i, 2, new QTableWidgetItem);
        updateToolDescription(i, tc.customDescription);

        // Parameters summary
        QJsonObject schema = tool.schema();
        QJsonObject props = schema["properties"].toObject();
        QJsonArray required = schema["required"].toArray();
        QStringList paramList;
        for (auto it = props.begin(); it != props.end(); ++it) {
            QString p = it.key();
            if (required.contains(p)) p += "*";
            paramList << p;
        }
        auto *paramsItem = new QTableWidgetItem(
            paramList.isEmpty() ? "(none)" : paramList.join(", "));
        if (paramList.isEmpty())
            paramsItem->setForeground(QColor(128, 128, 128));
        m_toolsTable->setItem(i, 3, paramsItem);
    }

    layout->addWidget(m_toolsTable, 1);

    // Detail panel
    QGroupBox *detailGroup = new QGroupBox("Tool Details", page);
    QVBoxLayout *detailLayout = new QVBoxLayout(detailGroup);

    m_toolDetailDefaultDesc = new QLabel(page);
    m_toolDetailDefaultDesc->setWordWrap(true);
    m_toolDetailDefaultDesc->setStyleSheet("color: gray;");
    detailLayout->addWidget(new QLabel("<b>Default Description:</b>", page));
    detailLayout->addWidget(m_toolDetailDefaultDesc);

    detailLayout->addWidget(new QLabel("<b>Custom Description</b> (overrides default when set):", page));
    m_toolDetailCustomDesc = new QTextEdit(page);
    m_toolDetailCustomDesc->setAcceptRichText(false);
    m_toolDetailCustomDesc->setMaximumHeight(80);
    m_toolDetailCustomDesc->setPlaceholderText("Leave empty to use default description");
    detailLayout->addWidget(m_toolDetailCustomDesc);

    m_toolDetailParams = new QLabel(page);
    m_toolDetailParams->setWordWrap(true);
    m_toolDetailParams->setTextFormat(Qt::RichText);
    detailLayout->addWidget(new QLabel("<b>Parameters:</b>", page));
    detailLayout->addWidget(m_toolDetailParams);

    layout->addWidget(detailGroup);

    connect(m_toolsTable, &QTableWidget::currentCellChanged,
            this, [this](int, int, int, int) { onToolsTableSelectionChanged(); });

    connect(m_toolDetailCustomDesc, &QTextEdit::textChanged, this, [this]() {
        const int row = m_toolsTable->currentRow();
        if (row >= 0)
            updateToolDescription(row, m_toolDetailCustomDesc->toPlainText());
    });

    m_toolsTable->setCurrentCell(0, 1);

    return page;
}

void SettingsDialog::updateToolDescription(int row, const QString &description) {
    auto *item = m_toolsTable->item(row, 2);
    const bool usesDefault = description.trimmed().isEmpty();
    const QString displayText = usesDefault
        ? agent::providerToolDefinitions()[row].defaultDescription
        : description;
    item->setData(Qt::UserRole, description);
    item->setText(displayText);
    item->setToolTip(displayText);
    QFont font = item->font();
    font.setItalic(usesDefault);
    item->setFont(font);
}

void SettingsDialog::onToolsTableSelectionChanged() {
    const QSignalBlocker blockEditor(m_toolDetailCustomDesc);
    const int row = m_toolsTable->currentRow();
    m_toolDetailCustomDesc->setEnabled(row >= 0);
    if (row < 0) {
        m_toolDetailDefaultDesc->clear();
        m_toolDetailCustomDesc->clear();
        m_toolDetailParams->clear();
        return;
    }

    const auto &tool = agent::providerToolDefinitions()[row];
    m_toolDetailDefaultDesc->setText(tool.defaultDescription);
    m_toolDetailCustomDesc->setPlainText(m_toolsTable->item(row, 2)->data(Qt::UserRole).toString());

    // Build parameters detail
    QJsonObject schema = tool.schema();
    QJsonObject props = schema["properties"].toObject();
    QJsonArray required = schema["required"].toArray();
    if (props.isEmpty()) {
        m_toolDetailParams->setText("<i>No parameters</i>");
    } else {
        QStringList lines;
        for (auto it = props.begin(); it != props.end(); ++it) {
            QJsonObject prop = it.value().toObject();
            bool isReq = required.contains(it.key());
            lines << QString("<b>%1</b> (%2)%3 — %4")
                .arg(it.key(), prop["type"].toString(),
                     isReq ? " <i>required</i>" : "",
                     prop["description"].toString());
        }
        m_toolDetailParams->setText(lines.join("<br>"));
    }
}

QWidget *SettingsDialog::buildScriptsEditorPage() {
    QWidget *page = new QWidget(this);
    QVBoxLayout *layout = new QVBoxLayout(page);
    layout->setSpacing(12);

    auto *libraryGroup = new QGroupBox("Library", page);
    auto *libraryLayout = new QFormLayout(libraryGroup);
    auto *dirLayout = new QHBoxLayout();
    auto *scriptsDirEdit = new QLineEdit(libraryGroup);
    auto *dirLabel = new QLabel("Scripts folder:", libraryGroup);
    dirLabel->setBuddy(scriptsDirEdit);
    QString scriptsPath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                          + "/scripts";
    scriptsDirEdit->setText(QDir::toNativeSeparators(scriptsPath));
    scriptsDirEdit->setReadOnly(true);
    dirLayout->addWidget(scriptsDirEdit, 1);
    QPushButton *openDirBtn = new QPushButton("Open Folder", libraryGroup);
    connect(openDirBtn, &QPushButton::clicked, this, [scriptsPath]() {
        QDir().mkpath(scriptsPath);
        QDesktopServices::openUrl(QUrl::fromLocalFile(scriptsPath));
    });
    dirLayout->addWidget(openDirBtn);
    libraryLayout->addRow(dirLabel, dirLayout);
    m_confirmDeleteCheck = new QCheckBox("Confirm before deleting scripts", libraryGroup);
    m_confirmDeleteCheck->setChecked(core::ScriptConfig::instance().confirmDelete());
    libraryLayout->addRow(m_confirmDeleteCheck);

    // Editor used by Scripts > Edit, New Script and the Connect dialog
    QGroupBox *editorGroup = new QGroupBox("Editor", page);
    QFormLayout *editorLayout = new QFormLayout(editorGroup);
    m_scriptEditorCombo = new QComboBox(editorGroup);
    m_scriptEditorCombo->addItem("Built-in script editor",
                                 static_cast<int>(ScriptEditorWindow::EditorPreference::BuiltIn));
    m_scriptEditorCombo->addItem("System default application",
                                 static_cast<int>(ScriptEditorWindow::EditorPreference::External));
    m_scriptEditorCombo->setCurrentIndex(m_scriptEditorCombo->findData(
        static_cast<int>(ScriptEditorWindow::editorPreference())));
    m_scriptEditorCombo->setToolTip(
        "The built-in editor colours 5250script, completes keywords, labels and "
        "variables, and lists problems as you type.");
    editorLayout->addRow("Edit scripts with:", m_scriptEditorCombo);
    layout->addWidget(editorGroup);

    layout->addWidget(libraryGroup);
    layout->addStretch();
    return page;
}

QWidget *SettingsDialog::buildScriptsExecutionPage() {
    const auto &scriptCfg = core::ScriptConfig::instance();
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    QGroupBox *execGroup = new QGroupBox("Defaults", page);
    QFormLayout *execLayout = new QFormLayout(execGroup);

    m_defaultTimeoutSpin = new QSpinBox(execGroup);
    m_defaultTimeoutSpin->setRange(core::ScriptConfig::kMinExpectTimeoutMs,
                                   core::ScriptConfig::kMaxExpectTimeoutMs);
    m_defaultTimeoutSpin->setSingleStep(1000);
    m_defaultTimeoutSpin->setSuffix(" ms");
    m_defaultTimeoutSpin->setValue(scriptCfg.expectTimeoutMs());
    m_defaultTimeoutSpin->setToolTip(
        "Default timeout for EXPECT commands.\n"
        "Scripts can override this with GLOBAL EXPECT_TIMEOUT.");
    execLayout->addRow("EXPECT timeout:", m_defaultTimeoutSpin);

    m_defaultDelaySpin = new QSpinBox(execGroup);
    m_defaultDelaySpin->setRange(0, core::ScriptConfig::kMaxDelayMs);
    m_defaultDelaySpin->setSingleStep(50);
    m_defaultDelaySpin->setSuffix(" ms");
    m_defaultDelaySpin->setValue(scriptCfg.actionDelayMs());
    m_defaultDelaySpin->setToolTip(
        "Fixed delay between script actions.\n"
        "Scripts can override this with GLOBAL DELAY.");
    execLayout->addRow("Action delay:", m_defaultDelaySpin);

    QHBoxLayout *jitterRow = new QHBoxLayout();
    m_defaultJitterMinSpin = new QSpinBox(execGroup);
    m_defaultJitterMinSpin->setRange(0, core::ScriptConfig::kMaxDelayMs);
    m_defaultJitterMinSpin->setSingleStep(50);
    m_defaultJitterMinSpin->setSuffix(" ms");
    m_defaultJitterMinSpin->setValue(scriptCfg.jitterMinMs());
    m_defaultJitterMaxSpin = new QSpinBox(execGroup);
    m_defaultJitterMaxSpin->setRange(0, core::ScriptConfig::kMaxDelayMs);
    m_defaultJitterMaxSpin->setSingleStep(50);
    m_defaultJitterMaxSpin->setSuffix(" ms");
    m_defaultJitterMaxSpin->setValue(scriptCfg.jitterMaxMs());
    // Keep the range ordered: the maximum can't go below the minimum
    m_defaultJitterMaxSpin->setMinimum(m_defaultJitterMinSpin->value());
    connect(m_defaultJitterMinSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            m_defaultJitterMaxSpin, &QSpinBox::setMinimum);
    jitterRow->addWidget(m_defaultJitterMinSpin);
    jitterRow->addWidget(new QLabel("to", execGroup));
    jitterRow->addWidget(m_defaultJitterMaxSpin);
    jitterRow->addStretch();
    execLayout->addRow("Jitter range:", jitterRow);

    QLabel *execHint = new QLabel(execGroup);
    execHint->setWordWrap(true);
    execHint->setText("These defaults apply to all scripts. Individual scripts can override "
                      "them with GLOBAL EXPECT_TIMEOUT, GLOBAL DELAY, and GLOBAL JITTER commands.");
    execLayout->addRow(execHint);

    layout->addWidget(execGroup);

    layout->addStretch();
    return page;
}

QWidget *SettingsDialog::buildMacrosPage() {
    auto &cfg = core::MacroConfig::instance();
    cfg.load();

    QWidget *page = new QWidget(this);
    QVBoxLayout *layout = new QVBoxLayout(page);
    layout->setSpacing(12);

    // Recording section
    QGroupBox *recordingGroup = new QGroupBox("Recording", page);
    QVBoxLayout *recordingLayout = new QVBoxLayout(recordingGroup);

    m_recordTimingsCheck = new QCheckBox("Record timings between keystrokes", recordingGroup);
    m_recordTimingsCheck->setChecked(cfg.recordTimings());
    m_recordTimingsCheck->setToolTip(
        "When enabled, recorded scripts will preserve the timing of each keystroke.\n"
        "When disabled (default), consecutive keystrokes are combined into a single TYPE command.");
    recordingLayout->addWidget(m_recordTimingsCheck);

    QLabel *hint = new QLabel(recordingGroup);
    hint->setWordWrap(true);
    hint->setText(
        "Combined (default):  TYPE \"go main\"\n"
        "With timings:  TYPE \"g\" / WAIT 155 / TYPE \"o\" / WAIT 163 / ...");
    recordingLayout->addWidget(hint);

    layout->addWidget(recordingGroup);

    layout->addStretch();

    return page;
}

void SettingsDialog::saveScriptEditorSettings() {
    ScriptEditorWindow::setEditorPreference(static_cast<ScriptEditorWindow::EditorPreference>(
        m_scriptEditorCombo->currentData().toInt()));
    auto &cfg = core::ScriptConfig::instance();
    cfg.setConfirmDelete(m_confirmDeleteCheck->isChecked());
    cfg.save();
}

void SettingsDialog::saveScriptExecutionSettings() {
    auto &cfg = core::ScriptConfig::instance();
    cfg.setExpectTimeoutMs(m_defaultTimeoutSpin->value());
    cfg.setActionDelayMs(m_defaultDelaySpin->value());
    cfg.setJitterRange(m_defaultJitterMinSpin->value(), m_defaultJitterMaxSpin->value());
    cfg.save();
}

void SettingsDialog::onMacrosSaveClicked() {
    auto &cfg = core::MacroConfig::instance();
    cfg.setRecordTimings(m_recordTimingsCheck->isChecked());
    cfg.save();
}

QWidget *SettingsDialog::buildMcpServerPage() {
    const auto &cfg = agent::AgentConfig::instance();

    QWidget *page = new QWidget(this);
    QVBoxLayout *layout = new QVBoxLayout(page);
    layout->setSpacing(12);

    // Auto-start section
    QGroupBox *startupGroup = new QGroupBox("Startup", page);
    QVBoxLayout *startupLayout = new QVBoxLayout(startupGroup);

    m_mcpAutoStartCheck = new QCheckBox("Automatically start MCP server on launch", startupGroup);
    m_mcpAutoStartCheck->setChecked(cfg.mcpAutoStart());
    m_mcpAutoStartCheck->setToolTip("When enabled, the MCP server will start automatically each time the application launches.");
    startupLayout->addWidget(m_mcpAutoStartCheck);

    layout->addWidget(startupGroup);

    // Network section
    QGroupBox *networkGroup = new QGroupBox("Network", page);
    QVBoxLayout *networkLayout = new QVBoxLayout(networkGroup);

    auto *portForm = new QFormLayout();
    portForm->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);
    m_mcpPortSpin = new QSpinBox(networkGroup);
    m_mcpPortSpin->setRange(1024, 65535);
    m_mcpPortSpin->setValue(cfg.mcpServerPort());
    portForm->addRow("Port:", m_mcpPortSpin);
    networkLayout->addLayout(portForm);

    QLabel *hint = new QLabel(networkGroup);
    hint->setWordWrap(true);
    hint->setTextFormat(Qt::PlainText);
    hint->setText("MCP clients connect to http://localhost:<port>/mcp. "
                  "Port changes take effect the next time the server starts.");
    networkLayout->addWidget(hint);

    layout->addWidget(networkGroup);

    auto *authGroup = new QGroupBox("Authentication", page);
    auto *authLayout = new QFormLayout(authGroup);
    auto *tokenRow = new QHBoxLayout();
    m_mcpBearerTokenEdit = new QLineEdit(authGroup);
    m_mcpBearerTokenEdit->setObjectName("mcpBearerToken");
    m_mcpBearerTokenEdit->setReadOnly(true);
    m_mcpBearerTokenEdit->setPlaceholderText("Token unavailable");
    tokenRow->addWidget(m_mcpBearerTokenEdit, 1);
    m_mcpCopyBearerToken = new QPushButton("Copy token", authGroup);
    m_mcpCopyBearerToken->setObjectName("mcpCopyBearerToken");
    m_mcpCopyBearerToken->setEnabled(false);
    tokenRow->addWidget(m_mcpCopyBearerToken);
    auto *tokenLabel = new QLabel("Access token:", authGroup);
    tokenLabel->setBuddy(m_mcpBearerTokenEdit);
    authLayout->addRow(tokenLabel, tokenRow);
    auto *authHint = new QLabel("Use this bearer token in your MCP client. "
                               "Generated tokens change each time 5250ng launches.", authGroup);
    authHint->setWordWrap(true);
    authLayout->addRow(authHint);
    connect(m_mcpCopyBearerToken, &QPushButton::clicked, this, [this] {
        QApplication::clipboard()->setText(m_mcpBearerTokenEdit->text());
    });
    layout->addWidget(authGroup);

    layout->addStretch();
    return page;
}

void SettingsDialog::onMcpSaveClicked() {
    auto &cfg = agent::AgentConfig::instance();
    cfg.setMcpAutoStart(m_mcpAutoStartCheck->isChecked());
    cfg.setMcpServerPort(static_cast<quint16>(m_mcpPortSpin->value()));
    cfg.save();
}

bool SettingsDialog::ProviderDraft::operator==(const ProviderDraft &other) const {
    return apiKey == other.apiKey && model == other.model && authType == other.authType &&
        serverUrl == other.serverUrl && localFlavor == other.localFlavor && localDetected == other.localDetected &&
        oauth.clientId == other.oauth.clientId &&
        oauth.authorizationEndpoint == other.oauth.authorizationEndpoint &&
        oauth.tokenEndpoint == other.oauth.tokenEndpoint && oauth.scope == other.oauth.scope;
}

SettingsDialog::ProviderDraft SettingsDialog::savedProviderDraft(const QString &providerId) const {
    const auto &cfg = agent::AgentConfig::instance();
    if (providerId == agent::kLocalProviderId) {
        const auto local = cfg.localProvider();
        return {local.apiKey, local.model, agent::AuthType::ApiKey, {}, local.serverUrl,
                local.flavor, local.detectedFlavor};
    }
    if (providerId == "anthropic")
        return {cfg.anthropicApiKey(), cfg.anthropicModel(), cfg.anthropicAuthType(), cfg.anthropicOAuthConfig(), {}};
    return {cfg.openaiApiKey(), cfg.openaiModel(), cfg.openaiAuthType(), cfg.openaiOAuthConfig(), {}};
}

void SettingsDialog::rememberProviderDraft() {
    if (m_currentProviderId.isEmpty())
        return;
    auto &draft = m_providerDrafts[m_currentProviderId];
    draft.apiKey = m_agentApiKeyEdit->text();
    draft.model = m_agentModelCombo->currentText();
    if (m_currentProviderId == agent::kLocalProviderId) {
        const auto local = localConfigFromFields();
        draft.serverUrl = local.serverUrl;
        draft.apiKey = local.apiKey;
        draft.localFlavor = local.flavor;
        draft.localDetected = local.detectedFlavor;
        return;
    }
    draft.authType = static_cast<agent::AuthType>(m_agentAuthTypeCombo->currentData().toInt());
    draft.oauth.clientId = m_oauthClientIdEdit->text();
    draft.oauth.authorizationEndpoint = m_oauthAuthEndpointEdit->text();
    draft.oauth.tokenEndpoint = m_oauthTokenEndpointEdit->text();
    draft.oauth.scope = m_oauthScopeEdit->text();
}

void SettingsDialog::onAgentProviderChanged(int index) {
    rememberProviderDraft();
    cancelLocalApiDetection();
    finishAgentTest();
    finishOAuthSignIn();
    cancelModelDiscovery();
    m_currentProviderId = m_agentProviderCombo->itemData(index).toString();
    const bool openAi = m_currentProviderId == "openai";
    const bool local = m_currentProviderId == agent::kLocalProviderId;

    m_localProviderError->hide();
    m_localServerUrlLabel->setVisible(local);
    m_localServerUrlEdit->setVisible(local);
    m_localApiFlavorLabel->setVisible(local);
    m_localApiFlavorCombo->setVisible(local);
    m_agentAuthLabel->setVisible(!local);
    m_agentAuthTypeCombo->setVisible(!local);
    m_agentApiKeyLabel->setText(local ? "API key (optional):" : "API key:");

    m_agentModelCombo->clear();
    if (openAi) {
        agent::OpenAiProvider provider;
        m_agentModelCombo->addItems(provider.availableModels());
    } else if (!local) {
        agent::AnthropicProvider provider;
        m_agentModelCombo->addItems(provider.availableModels());
    }

    auto draft = m_providerDrafts.constFind(m_currentProviderId);
    if (draft == m_providerDrafts.cend()) {
        m_providerDrafts.insert(m_currentProviderId, savedProviderDraft(m_currentProviderId));
        draft = m_providerDrafts.constFind(m_currentProviderId);
    }
    if (local) {
        const QSignalBlocker urlSignal(m_localServerUrlEdit);
        const QSignalBlocker flavorSignal(m_localApiFlavorCombo);
        m_localServerUrlEdit->setText(draft->serverUrl);
        m_localApiFlavorCombo->setCurrentIndex(m_localApiFlavorCombo->findData(int(draft->localFlavor)));
        m_localDetectedFlavor = draft->localDetected;
        m_localKeyOrigin = agent::localServerUrl(draft->serverUrl);
    }
    if (!draft->model.isEmpty() && m_agentModelCombo->findText(draft->model) < 0)
        m_agentModelCombo->addItem(draft->model);
    m_agentModelCombo->setCurrentText(draft->model);

    {
        const QSignalBlocker credentialSignal(m_agentApiKeyEdit);
        m_agentApiKeyEdit->setText(draft->apiKey);
    }
    const int authIndex = m_agentAuthTypeCombo->findData(int(draft->authType));
    {
        const QSignalBlocker authSignal(m_agentAuthTypeCombo);
        m_agentAuthTypeCombo->setCurrentIndex(authIndex);
    }
    onAgentAuthTypeChanged(authIndex);
    m_oauthClientIdEdit->setText(draft->oauth.clientId);
    m_oauthAuthEndpointEdit->setText(draft->oauth.authorizationEndpoint);
    m_oauthTokenEndpointEdit->setText(draft->oauth.tokenEndpoint);
    m_oauthScopeEdit->setText(draft->oauth.scope);
    m_oauthNote->setVisible(!openAi && !local);
    if (local)
        scheduleLocalApiDetection();
    else
        updateOAuthStatus();
}

void SettingsDialog::onAgentAuthTypeChanged(int index) {
    cancelModelDiscovery();
    const bool usesOAuth = m_currentProviderId != agent::kLocalProviderId &&
        m_agentAuthTypeCombo->itemData(index).toInt() == int(agent::AuthType::OAuth);
    m_apiKeyPage->setVisible(!usesOAuth);
    m_oauthPage->setVisible(usesOAuth);
}

agent::LocalProviderConfig SettingsDialog::localConfigFromFields() const {
    const QString url = m_localServerUrlEdit->text().trimmed();
    const QString key = agent::sameLocalOrigin(agent::localServerUrl(url), m_localKeyOrigin)
        ? m_agentApiKeyEdit->text().trimmed() : QString();
    return {url, m_agentModelCombo->currentText().trimmed(), key,
            static_cast<agent::LocalApiFlavor>(m_localApiFlavorCombo->currentData().toInt()),
            m_localDetectedFlavor};
}

void SettingsDialog::cancelLocalApiDetection() {
    m_localProbeTimer->stop();
    delete std::exchange(m_localProbe, nullptr);
}

void SettingsDialog::scheduleLocalApiDetection() {
    cancelLocalApiDetection();
    m_localProviderError->hide();
    using agent::LocalApiFlavor;
    const auto config = localConfigFromFields();
    const auto server = agent::localServerUrl(config.serverUrl);
    const auto fromPath = agent::localFlavorFromPath(server);
    if (fromPath != LocalApiFlavor::Auto)
        m_localDetectedFlavor = fromPath;

    if (m_currentProviderId == agent::kLocalProviderId && config.flavor == LocalApiFlavor::Auto &&
        m_localDetectedFlavor == LocalApiFlavor::Auto && agent::isProbeableLocalUrl(server)) {
        updateLocalApiLabel(true);
        m_localProbeTimer->start();
    } else {
        updateLocalApiLabel();
    }
}

void SettingsDialog::startLocalApiDetection() {
    const auto config = localConfigFromFields();
    const auto server = agent::localServerUrl(config.serverUrl);
    const auto saved = agent::localServerUrl(agent::AgentConfig::instance().localProvider().serverUrl);
    const QString key = agent::sameLocalOrigin(server, saved) ? config.apiKey : QString();
    m_localProbe = agent::probeLocalApi(server, key, this, [this](agent::LocalApiFlavor flavor) {
        m_localProbe = nullptr;
        m_localDetectedFlavor = flavor;
        updateLocalApiLabel();
    });
}

void SettingsDialog::updateLocalApiLabel(bool checking) {
    QString text;
    if (checking)
        text = tr("Auto-detect (checking…)");
    else if (m_localDetectedFlavor == agent::LocalApiFlavor::Auto)
        text = tr("Auto-detect (not detected)");
    else
        text = tr("Auto-detect (detected: %1)").arg(agent::localApiName(m_localDetectedFlavor));
    m_localApiFlavorCombo->setItemText(0, text);
}

bool SettingsDialog::validateLocalProvider() {
    const auto config = localConfigFromFields();
    const auto server = agent::localServerUrl(config.serverUrl);
    const auto flavor = config.flavor == agent::LocalApiFlavor::Auto ? config.detectedFlavor : config.flavor;
    QWidget *field = nullptr;
    QString error;
    if (server.isEmpty()) {
        field = m_localServerUrlEdit;
        error = tr("Enter an HTTP or HTTPS server URL without credentials, a query, or a fragment.");
    } else if (flavor == agent::LocalApiFlavor::Auto) {
        field = m_localApiFlavorCombo;
        error = m_localProbe || m_localProbeTimer->isActive()
            ? tr("Wait for API detection or choose an API flavour.")
            : tr("Choose an API flavour for this server.");
    } else if (config.model.isEmpty()) {
        field = m_agentModelCombo->lineEdit();
        error = tr("Enter the model name served by your local AI server.");
    }
    if (!field) {
        m_localProviderError->hide();
        return true;
    }
    m_categoryTree->setCurrentItem(m_providerItem);
    m_localProviderError->setText(error);
    m_localProviderError->show();
    field->setFocus();
    return false;
}

void SettingsDialog::onDiscoverModelsClicked() {
    cancelModelDiscovery();
    const auto showStatus = [this](const QString &status) {
        m_discoveredModelsStatus->setText(status);
        m_discoveredModelsStatus->show();
    };

    const QString providerId = m_currentProviderId;
    const bool local = providerId == agent::kLocalProviderId;
    const bool anthropic = providerId == QLatin1String("anthropic");
    QUrl endpoint;
    const auto localConfig = localConfigFromFields();
    const auto localFlavor = localConfig.flavor == agent::LocalApiFlavor::Auto
        ? localConfig.detectedFlavor : localConfig.flavor;
    const bool localMessages = local && localFlavor == agent::LocalApiFlavor::Messages;
    if (local) {
        endpoint = agent::localModelEndpoint(agent::localServerUrl(localConfig.serverUrl), localFlavor);
        if (endpoint.isEmpty()) {
            showStatus(tr("Enter a valid server URL and choose an API flavour to refresh models."));
            return;
        }
    } else if (anthropic) {
        endpoint = QUrl(QStringLiteral("https://api.anthropic.com/v1/models"));
        QUrlQuery query;
        query.addQueryItem("limit", "1000");
        endpoint.setQuery(query);
    } else {
        endpoint = QUrl(QStringLiteral("https://api.openai.com/v1/models"));
    }

    QNetworkRequest request(endpoint);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);
    request.setTransferTimeout(15000);
    if (anthropic || localMessages)
        request.setRawHeader("anthropic-version", "2023-06-01");
    const auto authType = static_cast<agent::AuthType>(m_agentAuthTypeCombo->currentData().toInt());
    const QString apiKey = local ? localConfig.apiKey : m_agentApiKeyEdit->text().trimmed();
    if (!local && authType == agent::AuthType::OAuth) {
        QDateTime expiresAt;
        if (!savedTokenMatchesOAuthFields(providerId, expiresAt) ||
            expiresAt <= QDateTime::currentDateTimeUtc()) {
            showStatus(QStringLiteral("Sign in to refresh models."));
            return;
        }
        agent::OAuthAuth auth(oauthFields(), providerId);
        auth.loadFromStorage(/*enableRefresh*/ false);
        auth.applyAuth(request);
    } else if (!apiKey.isEmpty()) {
        if (anthropic || localMessages)
            request.setRawHeader("x-api-key", apiKey.toUtf8());
        else
            request.setRawHeader("Authorization", ("Bearer " + apiKey).toUtf8());
    } else if (!local) {
        showStatus(QStringLiteral("Enter an API key to refresh models."));
        return;
    }

    m_discoverModelsBtn->setEnabled(false);
    showStatus(QStringLiteral("Refreshing models…"));
    auto *reply = m_modelNetwork->get(request);
    m_modelReply = reply;
    constexpr qint64 maxResponseBytes = 4 * 1024 * 1024;
    connect(reply, &QNetworkReply::readyRead, this, [reply] {
        if (reply->bytesAvailable() > maxResponseBytes)
            reply->abort();
    });
    const bool ollama = local && localFlavor == agent::LocalApiFlavor::Ollama;
    connect(reply, &QNetworkReply::finished, this, [this, reply, showStatus, ollama] {
        m_modelReply = nullptr;
        m_discoverModelsBtn->setEnabled(true);
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            showStatus(QStringLiteral("Could not refresh models. %1").arg(reply->errorString()));
            return;
        }
        const auto body = QJsonDocument::fromJson(reply->readAll()).object();
        const auto data = body.value(ollama ? "models" : "data").toArray();
        QStringList models;
        for (const auto &entry : data) {
            const auto id = entry.toObject().value(ollama ? "model" : "id").toString().trimmed();
            if (!id.isEmpty())
                models.append(id);
        }
        models.removeDuplicates();
        if (models.isEmpty()) {
            showStatus(QStringLiteral("The provider returned no model names."));
            return;
        }
        const QString selected = m_agentModelCombo->currentText();
        m_agentModelCombo->clear();
        m_agentModelCombo->addItems(models);
        if (!selected.isEmpty() && !models.contains(selected))
            m_agentModelCombo->addItem(selected);
        m_agentModelCombo->setCurrentText(selected.isEmpty() ? models.first() : selected);
        showStatus(QStringLiteral("Loaded %1 models.").arg(models.size()));
    });
}

void SettingsDialog::cancelModelDiscovery() {
    m_discoveredModelsStatus->hide();
    if (!m_modelReply)
        return;
    auto *reply = m_modelReply;
    m_modelReply = nullptr;
    reply->disconnect(this);
    reply->abort();
    reply->deleteLater();
    m_discoverModelsBtn->setEnabled(true);
}

void SettingsDialog::onAgentTestClicked() {
    const QString providerId = m_agentProviderCombo->currentData().toString();
    const bool local = providerId == agent::kLocalProviderId;
    if (local && !validateLocalProvider())
        return;

    const auto authType = static_cast<agent::AuthType>(m_agentAuthTypeCombo->currentData().toInt());
    const auto localConfig = localConfigFromFields();
    const QString apiKey = local ? localConfig.apiKey : m_agentApiKeyEdit->text().trimmed();
    if (!local && authType == agent::AuthType::ApiKey && apiKey.isEmpty()) {
        qt_ui_style::StyledMessageBox::warning(this, "Test Connection", "Please enter an API key first.");
        return;
    }

    agent::Provider *provider;
    if (local) {
        provider = agent::createConfiguredLocalProvider(localConfig, this);
    } else if (providerId == "openai") {
        provider = new agent::OpenAiProvider(this);
    } else {
        provider = new agent::AnthropicProvider(this);
    }
    const QString model = m_agentModelCombo->currentText();
    provider->setModel(local ? model.trimmed() : model);

    if (!local && authType == agent::AuthType::OAuth) {
        // A connection test uses the saved access token and never refreshes it.
        QDateTime expiresAt;
        if (!savedTokenMatchesOAuthFields(providerId, expiresAt) ||
            expiresAt <= QDateTime::currentDateTimeUtc()) {
            delete provider;
            qt_ui_style::StyledMessageBox::warning(
                this, "Test Connection", "Please sign in with OAuth first.");
            return;
        }
        auto *auth = new agent::OAuthAuth(oauthFields(), providerId, provider);
        auth->loadFromStorage(/*enableRefresh*/ false);
        provider->setAuthMethod(auth);
    } else {
        provider->setApiKey(apiKey);
    }

    m_agentTestProvider = provider;
    m_agentTestBtn->setEnabled(false);
    m_agentTestBtn->setText("Testing...");

    const QPointer<agent::Provider> attempt(provider);
    // Providers can emit partial text and then report a failure during the
    // same reply. Allow that error to settle this test before showing success.
    const QString flavorName = local ? agent::localApiName(provider->localApiFlavor()) : QString();
    connect(provider, &agent::Provider::responseReceived, this, [this, attempt, flavorName](const QString &) {
        if (!attempt || m_agentTestProvider != attempt)
            return;
        finishAgentTest();
        qt_ui_style::StyledMessageBox::information(this, "Test Connection", flavorName.isEmpty()
            ? tr("Connection successful!") : tr("Connection successful!\nAPI flavour: %1").arg(flavorName));
    }, Qt::QueuedConnection);
    const auto showError = [this, attempt, flavorName](const QString &error) {
        if (!attempt || m_agentTestProvider != attempt)
            return;
        finishAgentTest();
        qt_ui_style::StyledMessageBox::warning(this, "Test Connection", flavorName.isEmpty()
            ? tr("Connection failed:\n%1").arg(error)
            : tr("Connection failed using %1:\n%2").arg(flavorName, error));
    };
    connect(provider, &agent::Provider::responseError, this, showError);
    connect(provider, &agent::Provider::toolCallReceived, this, [showError](const agent::ToolCall &) {
        showError("The provider returned a tool call during the connection test.");
    });

    if (local)
        provider->testLocalConnection();
    else
        provider->sendMessage("Say OK.", "Reply with only the word OK.");
}

void SettingsDialog::finishAgentTest() {
    if (!m_agentTestProvider)
        return;

    disconnect(m_agentTestProvider, nullptr, this, nullptr);
    m_agentTestProvider->cancel();
    m_agentTestProvider->deleteLater();
    m_agentTestProvider = nullptr;
    m_agentTestBtn->setEnabled(true);
    m_agentTestBtn->setText("Test Connection");
}

void SettingsDialog::saveProviderSettings() {
    auto &cfg = agent::AgentConfig::instance();
    const QString previousProvider = cfg.activeProviderId();
    const auto previousSettings = savedProviderDraft(m_currentProviderId);
    rememberProviderDraft();
    cfg.setActiveProviderId(m_currentProviderId);
    cfg.setResponseTokenLimit(m_agentResponseTokenLimitSpin->value());
    cfg.setStreamResponses(m_streamResponsesCheck->isChecked());
    for (auto it = m_providerDrafts.cbegin(); it != m_providerDrafts.cend(); ++it) {
        const auto &draft = it.value();
        if (it.key() == agent::kLocalProviderId) {
            cfg.setLocalProvider({draft.serverUrl.trimmed(), draft.model.trimmed(), draft.apiKey.trimmed(),
                                  draft.localFlavor, draft.localDetected});
            continue;
        }
        auto oauth = draft.oauth;
        oauth.clientId = oauth.clientId.trimmed();
        oauth.authorizationEndpoint = oauth.authorizationEndpoint.trimmed();
        oauth.tokenEndpoint = oauth.tokenEndpoint.trimmed();
        oauth.scope = oauth.scope.trimmed();
        const auto oldOAuth = it.key() == "openai" ? cfg.openaiOAuthConfig() : cfg.anthropicOAuthConfig();
        if (!oldOAuth.sameTokenTarget(oauth)) {
            auto &storage = agent::TokenStorage::instance();
            QString access, refresh;
            QDateTime expiry;
            agent::OAuthConfig binding;
            if (storage.loadTokens(it.key(), access, refresh, expiry, &binding) &&
                (!binding.hasTokenTarget() || !binding.sameTokenTarget(oauth)))
                storage.clearTokens(it.key());
        }
        if (it.key() == "openai") {
            cfg.setOpenaiApiKey(draft.apiKey.trimmed());
            cfg.setOpenaiModel(draft.model);
            cfg.setOpenaiAuthType(draft.authType);
            cfg.setOpenaiOAuthConfig(oauth);
        } else {
            cfg.setAnthropicApiKey(draft.apiKey.trimmed());
            cfg.setAnthropicModel(draft.model);
            cfg.setAnthropicAuthType(draft.authType);
            cfg.setAnthropicOAuthConfig(oauth);
        }
    }
    cfg.save();
    const auto currentSettings = savedProviderDraft(m_currentProviderId);
    const bool newOAuthToken = m_oauthTokenChanges.remove(m_currentProviderId) &&
        currentSettings.authType == agent::AuthType::OAuth;
    if (previousProvider != m_currentProviderId || !(previousSettings == currentSettings) || newOAuthToken)
        emit agentConfigChanged();
}

void SettingsDialog::saveApprovals() {
    auto &cfg = agent::AgentConfig::instance();
    // Handle auto-accept with confirmation when enabling terminal actions.
    bool wantToolCalls = m_autoAcceptToolCallsCheck->isChecked();
    if (wantToolCalls && !cfg.autoAcceptToolCalls()) {
        auto result = qt_ui_style::StyledMessageBox::question(this, "Enable Auto-Accept",
            "Are you sure you want to enable auto-accept?\n\n"
            "The agent will perform the selected actions on your live AS/400 "
            "session without asking for confirmation. This can result in data "
            "loss or unintended system changes.\n\n"
            "Do you want to proceed?");
        if (result != qt_ui_style::StyledMessageBox::Yes) {
            m_autoAcceptToolCallsCheck->setChecked(cfg.autoAcceptToolCalls());
            wantToolCalls = cfg.autoAcceptToolCalls();
        }
    }
    cfg.setAutoAcceptToolCalls(wantToolCalls);
    QStringList folders;
    for (int row = 0; row < m_allowedFileFolders->count(); ++row)
        folders.append(m_allowedFileFolders->item(row)->text());
    cfg.setAllowedFileFolders(folders);
    cfg.save();
}

agent::OAuthConfig SettingsDialog::oauthFields() const {
    agent::OAuthConfig config;
    config.clientId = m_oauthClientIdEdit->text().trimmed();
    config.authorizationEndpoint = m_oauthAuthEndpointEdit->text().trimmed();
    config.tokenEndpoint = m_oauthTokenEndpointEdit->text().trimmed();
    config.scope = m_oauthScopeEdit->text().trimmed();
    return config;
}

bool SettingsDialog::savedTokenMatchesOAuthFields(const QString &providerId, QDateTime &expiresAt) const {
    QString accessToken, refreshToken;
    agent::OAuthConfig binding;
    if (!agent::TokenStorage::instance().loadTokens(
            providerId, accessToken, refreshToken, expiresAt, &binding))
        return false;
    if (!binding.hasTokenTarget())
        binding = savedProviderDraft(providerId).oauth;
    return binding.sameTokenTarget(oauthFields());
}

void SettingsDialog::onOAuthSignInClicked() {
    cancelModelDiscovery();
    if (m_activeOAuth) {
        finishOAuthSignIn();
        updateOAuthStatus();
        return;
    }

    const auto oauthCfg = oauthFields();
    if (!oauthCfg.hasTokenTarget() || oauthCfg.authorizationEndpoint.isEmpty()) {
        qt_ui_style::StyledMessageBox::warning(this, "OAuth Sign In",
                             "Enter the client ID, authorization URL, and token URL.");
        return;
    }

    QString providerId = m_agentProviderCombo->currentData().toString();

    m_activeOAuth = new agent::OAuthAuth(oauthCfg, providerId, this);

    m_oauthSignInBtn->setText("Cancel Sign In");
    m_oauthStatusLabel->setText("Waiting for browser…");

    connect(m_activeOAuth, &agent::AuthMethod::authenticationSucceeded, this, [this, providerId]() {
        finishOAuthSignIn(/*deferDeletion=*/true);
        updateOAuthStatus();
        // Keep the new token and edited OAuth endpoints together when applying them to open tabs.
        m_oauthTokenChanges.insert(providerId);
        qt_ui_style::StyledMessageBox::information(this, "OAuth", "Successfully signed in!");
    });
    connect(m_activeOAuth, &agent::AuthMethod::authenticationFailed, this, [this](const QString &error) {
        finishOAuthSignIn(/*deferDeletion=*/true);
        m_oauthStatusLabel->setText("Not signed in");
        m_oauthStatusLabel->setStyleSheet("color: red; font-style: italic;");
        qt_ui_style::StyledMessageBox::warning(this, "OAuth", "Sign in failed:\n" + error);
    });

    m_activeOAuth->authenticate();
}

void SettingsDialog::onOAuthSignOutClicked() {
    cancelModelDiscovery();
    QString providerId = m_agentProviderCombo->currentData().toString();
    finishOAuthSignIn();
    agent::TokenStorage::instance().signOut(providerId);
    m_oauthTokenChanges.remove(providerId);
    updateOAuthStatus();
    emit agentConfigChanged();
    qt_ui_style::StyledMessageBox::information(this, "OAuth", "Signed out.");
}

void SettingsDialog::finishOAuthSignIn(bool deferDeletion) {
    if (!m_activeOAuth)
        return;

    m_activeOAuth->disconnect(this);
    if (deferDeletion)
        m_activeOAuth->deleteLater();
    else
        delete m_activeOAuth;
    m_activeOAuth = nullptr;
    m_oauthSignInBtn->setEnabled(true);
    m_oauthSignInBtn->setText("Sign In with Browser");
}

void SettingsDialog::updateOAuthStatus() {
    QString providerId = m_agentProviderCombo->currentData().toString();
    QDateTime expiresAt;
    if (savedTokenMatchesOAuthFields(providerId, expiresAt)) {
        if (QDateTime::currentDateTimeUtc() < expiresAt) {
            m_oauthStatusLabel->setText("Signed in (expires " +
                                        expiresAt.toLocalTime().toString("yyyy-MM-dd hh:mm") + ")");
            m_oauthStatusLabel->setStyleSheet("color: green; font-style: italic;");
        } else {
            m_oauthStatusLabel->setText("Token expired - please sign in again");
            m_oauthStatusLabel->setStyleSheet("color: orange; font-style: italic;");
        }
    } else {
        m_oauthStatusLabel->setText("Not signed in");
        m_oauthStatusLabel->setStyleSheet("color: gray; font-style: italic;");
    }
}

void SettingsDialog::ensureThemesLoaded() {
    auto &mgr = ui::themes::ThemeManager::instance();
    if (mgr.availableThemes().isEmpty()) {
        mgr.loadBuiltinThemes();
    }
    // Populate combo: visible text = displayName, user data = internal name
    m_themeCombo->blockSignals(true);
    m_themeCombo->clear();
    m_themeCombo->addItem(tr("Automatic (follow system)"), ui::themes::automaticAppTheme());
    for (const QString &name : mgr.availableThemes()) {
        m_themeCombo->addItem(mgr.theme(name).displayName, name);
    }
    const int selected = m_themeCombo->findData(ui::themes::savedAppTheme());
    m_themeCombo->setCurrentIndex(selected >= 0 ? selected : 0);
    m_themeCombo->blockSignals(false);
}

void SettingsDialog::onCategoryChanged(QTreeWidgetItem *current,
                                       QTreeWidgetItem *previous) {
    Q_UNUSED(previous);
    if (!current)
        return;
    const auto pageIndex = current->data(0, Qt::UserRole);
    if (!pageIndex.isValid())
        return;
    m_pages->setCurrentIndex(pageIndex.toInt());
    m_pageTitle->setText(current->text(0));
    m_visitedPages.insert(m_pages->currentWidget());
}

void SettingsDialog::onSaveClicked() {
    if (m_currentProviderId == agent::kLocalProviderId && m_visitedPages.contains(m_providerPage) &&
        !validateLocalProvider())
        return;

    // Save every page the user opened in this dialog, not only the one on
    // screen; pages never opened keep their stored values as they are.
    for (int i = 0; i < m_pages->count(); ++i) {
        QWidget *page = m_pages->widget(i);
        if (!m_visitedPages.contains(page))
            continue;
        // The Terminal page applies its theme to every open session;
        // only do that when it is the page on screen, as before, not
        // because the user looked at it earlier
        if (page == m_terminalThemePage && page != m_pages->currentWidget())
            continue;
        savePage(page);
    }
    qt_ui_style::StyledMessageBox::information(this, "Settings", "Settings saved.");
}

void SettingsDialog::savePage(QWidget *currentPage) {
    if (currentPage == m_toolsPage) {
        auto &cfg = agent::AgentConfig::instance();
        for (int i = 0; i < m_toolsTable->rowCount(); ++i) {
            agent::ToolConfig tc;
            tc.enabled = m_toolsTable->item(i, 0)->checkState() == Qt::Checked;
            tc.customDescription = m_toolsTable->item(i, 2)->data(Qt::UserRole).toString().trimmed();
            cfg.setToolConfig(m_toolsTable->item(i, 1)->text(), tc);
        }
        cfg.save();
        return;
    }

    if (currentPage == m_themePage) {
        const QString name = m_themeCombo->currentData().toString();
        if (ui::themes::ThemeManager::instance().setCurrentTheme(name)) {
            ui::themes::saveAppTheme(name);
        }
    } else if (currentPage == m_terminalThemePage) {
        m_terminalThemePage->onApplyToAll();
    } else if (currentPage == m_macrosPage) {
        onMacrosSaveClicked();
    } else if (currentPage == m_scriptsEditorPage) {
        saveScriptEditorSettings();
    } else if (currentPage == m_scriptsExecutionPage) {
        saveScriptExecutionSettings();
    } else if (currentPage == m_mcpPage) {
        onMcpSaveClicked();
    } else if (currentPage == m_providerPage) {
        saveProviderSettings();
    } else if (currentPage == m_agentPanelPage) {
        auto &cfg = agent::AgentConfig::instance();
        cfg.setShowPanelForNewSessions(m_showAgentPanelCheck->isChecked());
        cfg.save();
    } else if (currentPage == m_approvalsPage) {
        saveApprovals();
    } else if (currentPage == m_instructionsPage) {
        auto &cfg = agent::AgentConfig::instance();
        cfg.setSystemPrompt(m_agentSystemPromptEdit->toPlainText());
        cfg.save();
    }
}

void SettingsDialog::onCloseClicked() { accept(); }
