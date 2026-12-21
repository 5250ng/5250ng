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

#include "connect_dialog.h"
#include "ui/widgets/QScriptEditorWidget/ScriptSyntaxHighlighter.h"
#include "5250script/script_parser.h"
#include "5250script/script_utils.h"
#include "core/codepage.h"
#include "core/script_library.h"
#include "script_editor_dialog.h"
#include "script_editor_window.h"
#include "session/manager.h"
#include "ui/themes/terminal_theme_manager.h"
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include "core/read_text_file.h"
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFrame>
#include <QJsonDocument>
#include <QRegularExpressionValidator>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QGroupBox>
#include <QSplitter>
#include <QUrl>
#include <QtUiStyle/StyledFileDialog.h>
#include <QtUiStyle/StyledInputDialog.h>
#include <QtUiStyle/StyledMessageBox.h>

namespace {

class StartupScriptPreview : public QPlainTextEdit {
  public:
    explicit StartupScriptPreview(QWidget *parent)
        : QPlainTextEdit(parent), m_highlighter(new ui::widgets::ScriptSyntaxHighlighter(document())) {
        syncPalette();
    }

  protected:
    void changeEvent(QEvent *event) override {
        QPlainTextEdit::changeEvent(event);
        if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)
            syncPalette();
    }

  private:
    void syncPalette() {
        m_highlighter->setDarkPalette(palette().color(QPalette::Base).lightness() < 128);
    }

    ui::widgets::ScriptSyntaxHighlighter *m_highlighter;
};

} // namespace

// A custom device type that names a known model cannot show a larger screen
// than that model supports (issue #411). Warns and returns false when the
// configured size is too large for it.
static bool deviceSupportsScreenSize(QWidget *parent, const QString &title,
                                     const session::SessionConfig &config) {
    const auto *dev = tn5250::devices::findSupportedDevice(config.deviceType().trimmed());
    if (!dev || (config.screenRows() <= dev->lines && config.screenCols() <= dev->columns))
        return true;
    qt_ui_style::StyledMessageBox::warning(
        parent, title,
        QString("%1 supports a screen of at most %2x%3, but the screen size is %4x%5.\n"
                "Choose a device that supports this size, or reduce the screen size.")
            .arg(dev->model).arg(dev->lines).arg(dev->columns)
            .arg(config.screenRows()).arg(config.screenCols()));
    return false;
}

ConnectDialog::ConnectDialog(QWidget *parent) : qt_ui_style::BaseFramelessDialog(parent) {
    setupUI();
    updateUI();
}

ConnectDialog::~ConnectDialog() {}

void ConnectDialog::setupUI() {
    setWindowTitle("Connect to Server");
    setModal(true);
    resize(850, 600);

    QVBoxLayout *mainLayout = contentLayout();
    mainLayout->setContentsMargins(8, 8, 8, 8);
    mainLayout->setSpacing(6);

    QSplitter *splitter = new QSplitter(Qt::Horizontal, this);

    // Match the Settings dialog: categories on the left, one focused page on
    // the right. Parent categories select their first page as well.
    m_categoryTree = new QTreeWidget(this);
    m_categoryTree->setObjectName("sessionCategoryTree");
    m_categoryTree->setHeaderHidden(true);
    m_categoryTree->setRootIsDecorated(true);

    m_pages = new QStackedWidget(this);
    m_pages->setObjectName("sessionPages");

    auto addPage = [this](QWidget *contents) {
        QWidget *page = new QWidget(this);
        QVBoxLayout *layout = new QVBoxLayout(page);
        layout->setContentsMargins(12, 12, 12, 12);
        layout->addWidget(contents);
        layout->addStretch();
        return m_pages->addWidget(page);
    };

    // Session management group
    QGroupBox *sessionGroup = new QGroupBox("Saved Sessions", this);
    QVBoxLayout *sessionLayout = new QVBoxLayout(sessionGroup);

    m_sessionCombo = new QComboBox(this);
    m_sessionCombo->setEditable(false);
    m_sessionCombo->addItem("(New Session)");

    session::SessionManager *sessionManager = new session::SessionManager(this);
    QStringList sessions = sessionManager->listSessions();
    m_sessionCombo->addItems(sessions);

    sessionLayout->addWidget(m_sessionCombo);

    QHBoxLayout *sessionButtonsLayout = new QHBoxLayout();
    m_loadSessionButton = new QPushButton("Load Session", this);
    m_deleteSessionButton = new QPushButton("Delete Session", this);
    sessionButtonsLayout->addWidget(m_loadSessionButton);
    sessionButtonsLayout->addWidget(m_deleteSessionButton);
    sessionLayout->addLayout(sessionButtonsLayout);
    auto *transferLayout = new QHBoxLayout();
    auto *importSessionButton = new QPushButton("Import Profile...", this);
    m_exportSessionButton = new QPushButton("Export Profile...", this);
    m_exportSessionButton->setEnabled(false);
    transferLayout->addWidget(importSessionButton);
    transferLayout->addWidget(m_exportSessionButton);
    sessionLayout->addLayout(transferLayout);
    connect(importSessionButton, &QPushButton::clicked, this, &ConnectDialog::onImportSessionClicked);
    connect(m_exportSessionButton, &QPushButton::clicked, this, &ConnectDialog::onExportSessionClicked);


    sessionGroup->setLayout(sessionLayout);
    const int savedSessionsPage = addPage(sessionGroup);

    // Connection settings group
    QGroupBox *connectionGroup = new QGroupBox("Connection Settings", this);
    QFormLayout *formLayout = new QFormLayout(connectionGroup);

    m_hostnameEdit = new QLineEdit(this);
    m_hostnameEdit->setPlaceholderText("hostname or IP address");
    formLayout->addRow("Hostname:", m_hostnameEdit);

    m_portSpin = new QSpinBox(this);
    m_portSpin->setRange(1, 65535);
    m_portSpin->setValue(23);
    formLayout->addRow("Port:", m_portSpin);

    m_tlsCheck = new QCheckBox("Use TLS/SSL", this);
    formLayout->addRow("", m_tlsCheck);

    m_allowInvalidCertsCheck = new QCheckBox("Allow invalid TLS certificates (insecure)", this);
    m_allowInvalidCertsCheck->setToolTip(
        "When enabled, self-signed, expired, or hostname-mismatched TLS "
        "certificates are accepted. Leave off unless you trust the host.");
    formLayout->addRow("", m_allowInvalidCertsCheck);

    // Emulated device dropdown
    m_deviceCombo = new QComboBox(this);
    // Populate supported devices
    for (const auto &dev : tn5250::devices::supportedDevices()) {
        m_supported.append(dev);
        m_deviceCombo->addItem(dev.model);
    }
    m_customDeviceIndex = m_deviceCombo->count();
    m_deviceCombo->addItem("Custom device");
    connect(m_deviceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &ConnectDialog::onDeviceComboChanged);
    formLayout->addRow("Emulated Device:", m_deviceCombo);
    // Custom device type field (enabled only when "Custom device" is selected)
    m_customDeviceEdit = new QLineEdit(this);
    m_customDeviceEdit->setPlaceholderText("e.g., IBM-3179-2");
    m_customDeviceEdit->setEnabled(false);
    m_customDeviceLabel = new QLabel("Device Type:");
    formLayout->addRow(m_customDeviceLabel, m_customDeviceEdit);
    m_customDeviceLabel->setVisible(false);
    m_customDeviceEdit->setVisible(false);

    // Device name (workstation identifier sent as DEVNAME; empty = auto-assigned)
    m_deviceNameEdit = new QLineEdit(this);
    m_deviceNameEdit->setPlaceholderText("(auto-assigned by server)");
    m_deviceNameEdit->setMaxLength(10); // IBM i device names max 10 chars
    formLayout->addRow("Device Name:", m_deviceNameEdit);
    m_associatedPrinterEdit = new QLineEdit(this);
    m_associatedPrinterEdit->setMaxLength(10);
    m_associatedPrinterEdit->setToolTip(tr("Optional printer device that already exists on the host"));
    formLayout->addRow(tr("Associated printer"), m_associatedPrinterEdit);

    // Try the connection (TCP + TLS) with the settings from every page
    QHBoxLayout *testLayout = new QHBoxLayout();
    m_testConnectionButton = new QPushButton("Test Connection", this);
    m_testConnectionButton->setToolTip(
        "Open a TCP connection (and TLS handshake) with the current settings, "
        "then close it without signing on");
    m_testConnectionResult = new QLabel(this);
    m_testConnectionResult->setWordWrap(true);
    m_testConnectionResult->setTextInteractionFlags(Qt::TextSelectableByMouse);
    testLayout->addWidget(m_testConnectionButton);
    testLayout->addWidget(m_testConnectionResult, 1);
    formLayout->addRow("", testLayout);

    connectionGroup->setLayout(formLayout);
    const int connectionPage = addPage(connectionGroup);

    auto *signOnGroup = new QGroupBox(tr("Automatic sign-on"), this);
    auto *signOnLayout = new QFormLayout(signOnGroup);
    m_kerberosCheck = new QCheckBox(tr("Sign on with Kerberos (IBM i EIM)"), signOnGroup);
    m_kerberosCheck->setObjectName("kerberosSignOn");
    m_kerberosCheck->setToolTip(tr("Use your existing Kerberos credentials. Enable TLS with certificate verification."));
    signOnLayout->addRow(m_kerberosCheck);
    m_usernameEdit = new QLineEdit(signOnGroup);
    m_usernameEdit->setPlaceholderText(tr("Optional"));
    signOnLayout->addRow(tr("Username"), m_usernameEdit);
    m_passwordEdit = new QLineEdit(signOnGroup);
    m_passwordEdit->setPlaceholderText(tr("Optional"));
    m_passwordEdit->setEchoMode(QLineEdit::Password);
    signOnLayout->addRow(tr("Password"), m_passwordEdit);

    using tn5250::client::PasswordSubstitute;
    m_passwordSubstituteCombo = new QComboBox(signOnGroup);
    m_passwordSubstituteCombo->setObjectName("passwordSubstitute");
    m_passwordSubstituteCombo->addItem(tr("DES (QPWDLVL 0 or 1)"), int(PasswordSubstitute::Des));
    m_passwordSubstituteCombo->addItem(tr("SHA-1 (QPWDLVL 2 or 3)"), int(PasswordSubstitute::Sha1));
    m_passwordSubstituteCombo->addItem(tr("SHA-512 (QPWDLVL 4)"), int(PasswordSubstitute::Sha512));
    m_passwordSubstituteCombo->setToolTip(tr("Choose the password level configured on the IBM i host."));
    signOnLayout->addRow(tr("Password substitute"), m_passwordSubstituteCombo);
    connect(m_kerberosCheck, &QCheckBox::toggled, this, [this](bool enabled) {
        m_usernameEdit->setEnabled(!enabled);
        m_passwordEdit->setEnabled(!enabled);
        m_passwordSubstituteCombo->setEnabled(!enabled);
    });

    auto addStartupField = [&](const QString &label, const char *name) {
        auto *edit = new QLineEdit(signOnGroup);
        edit->setObjectName(QString::fromLatin1(name));
        edit->setMaxLength(10);
        edit->setValidator(new QRegularExpressionValidator(QRegularExpression("[ -~]{0,10}"), edit));
        edit->setPlaceholderText(tr("Host default"));
        signOnLayout->addRow(label, edit);
        return edit;
    };
    m_currentLibraryEdit = addStartupField(tr("Current library"), "currentLibrary");
    m_initialMenuEdit = addStartupField(tr("Initial menu"), "initialMenu");
    m_initialProgramEdit = addStartupField(tr("Initial program"), "initialProgram");

    m_mcpAllowedCheck = new QCheckBox(tr("Allow MCP clients to open this session"), signOnGroup);
    m_mcpAllowedCheck->setToolTip(tr("Allow MCP clients to open this saved session using its sign-on settings."));
    signOnLayout->addRow(m_mcpAllowedCheck);
    const int signOnPage = addPage(signOnGroup);

    // TLS certificates
    QGroupBox *tlsGroup = new QGroupBox("TLS Certificates", this);
    QFormLayout *tlsLayout = new QFormLayout(tlsGroup);
    QLabel *tlsNote = new QLabel(
        "Used when \"Use TLS/SSL\" is enabled on the Server page. Leave empty "
        "to rely on the system certificate store and no client certificate.", this);
    tlsNote->setWordWrap(true);
    tlsLayout->addRow(tlsNote);
    // The certificate rows and the invalid-certificate option only apply with TLS on
    QList<QWidget *> tlsInputs{m_allowInvalidCertsCheck};
    auto addFileRow = [this, tlsLayout, &tlsInputs](const QString &label, const QString &placeholder,
                                        const QString &tooltip, const QString &filter) {
        QLineEdit *edit = new QLineEdit(this);
        edit->setPlaceholderText(placeholder);
        edit->setToolTip(tooltip);
        QPushButton *browse = new QPushButton("Browse...", this);
        connect(browse, &QPushButton::clicked, this, [this, edit, label, filter]() {
            const QString path = QFileDialog::getOpenFileName(
                this, label, edit->text().isEmpty() ? QDir::homePath() : edit->text(), filter);
            if (!path.isEmpty())
                edit->setText(path);
        });
        QHBoxLayout *row = new QHBoxLayout();
        row->addWidget(edit, 1);
        row->addWidget(browse);
        tlsLayout->addRow(label + ":", row);
        tlsInputs << edit << browse << tlsLayout->labelForField(row);
        return edit;
    };
    const QString certFilter = "Certificates (*.pem *.crt *.cer *.der);;All Files (*)";
    m_tlsCaFileEdit = addFileRow(
        "CA certificate", "(system store only)",
        "Extra CA certificate(s) to trust for this host, in addition to the system store. "
        "Use this for hosts with a certificate from a private CA.",
        certFilter);
    m_tlsClientCertEdit = addFileRow(
        "Client certificate", "(none)",
        "Certificate presented to the host during the TLS handshake (PEM or DER).",
        certFilter);
    m_tlsClientKeyEdit = addFileRow(
        "Client private key", "(read from the certificate file)",
        "Unencrypted private key for the client certificate. Leave empty when the "
        "certificate file also contains the key.",
        "Private keys (*.pem *.key *.der);;All Files (*)");
    tlsGroup->setLayout(tlsLayout);
    auto setTlsInputsEnabled = [tlsInputs](bool enabled) {
        for (QWidget *w : tlsInputs)
            if (w) w->setEnabled(enabled);
    };
    setTlsInputsEnabled(m_tlsCheck->isChecked());
    connect(m_tlsCheck, &QCheckBox::toggled, this, setTlsInputsEnabled);
    const int tlsPage = addPage(tlsGroup);

    // Timeouts and automatic reconnect
    QGroupBox *reliabilityGroup = new QGroupBox("Timeouts && Reconnect", this);
    QFormLayout *reliabilityLayout = new QFormLayout(reliabilityGroup);
    m_connectTimeoutSpin = new QSpinBox(this);
    m_connectTimeoutSpin->setRange(session::SessionConfig::kMinConnectTimeoutSeconds,
                                   session::SessionConfig::kMaxConnectTimeoutSeconds);
    m_connectTimeoutSpin->setSuffix(" s");
    m_connectTimeoutSpin->setToolTip("Timeout for TCP/TLS setup and, separately, for Telnet negotiation");
    reliabilityLayout->addRow("Connect timeout:", m_connectTimeoutSpin);

    m_keepaliveSpin = new QSpinBox(this);
    m_keepaliveSpin->setRange(0, session::SessionConfig::kMaxKeepaliveIntervalSeconds);
    m_keepaliveSpin->setSuffix(" s");
    m_keepaliveSpin->setSpecialValueText("Off");
    m_keepaliveSpin->setToolTip(
        "Send a telnet NOP this often while connected, so firewalls and the host "
        "do not drop an idle session");
    reliabilityLayout->addRow("Keep-alive interval:", m_keepaliveSpin);

    m_autoReconnectCheck = new QCheckBox("Reconnect automatically when the connection drops", this);
    m_autoReconnectCheck->setToolTip(
        "Applies to sessions that were connected and then lost the connection. "
        "Disconnecting from the menu never reconnects.");
    reliabilityLayout->addRow("", m_autoReconnectCheck);

    m_reconnectDelaySpin = new QSpinBox(this);
    m_reconnectDelaySpin->setRange(session::SessionConfig::kMinAutoReconnectDelaySeconds,
                                   session::SessionConfig::kMaxAutoReconnectDelaySeconds);
    m_reconnectDelaySpin->setSuffix(" s");
    reliabilityLayout->addRow("Delay between attempts:", m_reconnectDelaySpin);

    m_reconnectAttemptsSpin = new QSpinBox(this);
    m_reconnectAttemptsSpin->setRange(0, session::SessionConfig::kMaxAutoReconnectMaxAttempts);
    m_reconnectAttemptsSpin->setSpecialValueText("Unlimited");
    reliabilityLayout->addRow("Maximum attempts:", m_reconnectAttemptsSpin);
    connect(m_autoReconnectCheck, &QCheckBox::toggled, m_reconnectDelaySpin, &QWidget::setEnabled);
    connect(m_autoReconnectCheck, &QCheckBox::toggled, m_reconnectAttemptsSpin, &QWidget::setEnabled);
    reliabilityGroup->setLayout(reliabilityLayout);
    const int reliabilityPage = addPage(reliabilityGroup);

    // Display settings group
    m_displayGroup = new QGroupBox("Display Settings", this);
    QFormLayout *displayLayout = new QFormLayout(m_displayGroup);

    // Rows/Columns in a single horizontal line
    QWidget *dimsRow = new QWidget(this);
    QHBoxLayout *dimsLayout = new QHBoxLayout(dimsRow);
    dimsLayout->setContentsMargins(0, 0, 0, 0);
    dimsLayout->setSpacing(8);
    QLabel *rowsLabel = new QLabel("Rows:", this);
    m_rowsSpin = new QSpinBox(this);
    m_rowsSpin->setRange(1, 132);
    m_rowsSpin->setValue(24);
    QLabel *colsLabel = new QLabel("Columns:", this);
    m_colsSpin = new QSpinBox(this);
    m_colsSpin->setRange(1, 200);
    m_colsSpin->setValue(80);
    // Make four equal parts within the hbox
    rowsLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    m_rowsSpin->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    colsLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    m_colsSpin->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    dimsLayout->addWidget(rowsLabel, /*stretch*/ 1);
    dimsLayout->addWidget(m_rowsSpin, /*stretch*/ 1);
    dimsLayout->addWidget(colsLabel, /*stretch*/ 1);
    dimsLayout->addWidget(m_colsSpin, /*stretch*/ 1);
    displayLayout->addRow(dimsRow);

    m_displayGroup->setLayout(displayLayout);
    const int displayPage = addPage(m_displayGroup);

    // Code page group
    QGroupBox *codePageGroup = new QGroupBox("Code Page", this);
    QFormLayout *codePageLayout = new QFormLayout(codePageGroup);
    m_codePageCombo = new QComboBox(this);
    for (auto cpId : core::CodePage::supportedCodePages()) {
        m_codePageCombo->addItem(core::CodePage::codepageName(cpId),
                                 static_cast<int>(cpId));
    }
    codePageLayout->addRow("EBCDIC Code Page:", m_codePageCombo);
    m_keyboardTypeEdit = new QLineEdit(this);
    m_keyboardTypeEdit->setObjectName("keyboardType");
    m_keyboardTypeEdit->setMaxLength(3);
    m_keyboardTypeEdit->setValidator(new QRegularExpressionValidator(QRegularExpression("[A-Za-z0-9]{0,3}"),
                                                                     m_keyboardTypeEdit));
    m_keyboardTypeEdit->setPlaceholderText(tr("Automatic from code page"));
    m_keyboardTypeEdit->setToolTip(tr("Enter the three-character IBM keyboard type sent to the host."));
    codePageLayout->addRow(tr("Keyboard type"), m_keyboardTypeEdit);
    codePageGroup->setLayout(codePageLayout);
    const int codePage = addPage(codePageGroup);

    // PC Command Execution (STRPCCMD) — three-way policy. Off by default
    // because this is the mechanism behind CVE-2005-0868: the host can ask
    // the client to run any command its user can run.
    QGroupBox *pcCmdGroup = new QGroupBox("PC Command Execution (STRPCCMD)", this);
    QVBoxLayout *pcCmdLayout = new QVBoxLayout(pcCmdGroup);
    QLabel *pcCmdWarning = new QLabel(
        "Controls whether this host can ask 5250ng to run a command on your PC. "
        "STRPCCMD is the mechanism behind CVE-2005-0868 — leave on \"Deny\" "
        "unless you trust this host.",
        this);
    pcCmdWarning->setWordWrap(true);
    pcCmdLayout->addWidget(pcCmdWarning);

    m_pcCmdDenyRadio = new QRadioButton(
        "Deny silently: refuse all PC commands (recommended)", this);
    m_pcCmdDenyAlertRadio = new QRadioButton(
        "Deny and alert: refuse, but show a notification when the host attempts a command", this);
    m_pcCmdPromptRadio = new QRadioButton(
        "Allow with confirmation: prompt before running each command", this);
    m_pcCmdAllowAlwaysRadio = new QRadioButton(
        "Allow without prompting: run every command silently (insecure)", this);
    m_pcCmdDenyRadio->setToolTip(
        "Default. The host's STRPCCMD requests are silently refused; the host "
        "still receives an ENTER reply so its CL program continues.");
    m_pcCmdDenyAlertRadio->setToolTip(
        "The host's STRPCCMD requests are refused, but a notification dialog "
        "is shown each time so you know the host attempted to run something. "
        "Useful when you want to monitor a host without trusting it.");
    m_pcCmdPromptRadio->setToolTip(
        "Each STRPCCMD shows a modal with the command string and Allow/Deny "
        "before anything runs.");
    m_pcCmdAllowAlwaysRadio->setToolTip(
        "Every STRPCCMD runs immediately with no user confirmation. Anything "
        "the host sends will execute as you. Only use on hosts you fully "
        "control.");
    pcCmdLayout->addWidget(m_pcCmdDenyRadio);
    pcCmdLayout->addWidget(m_pcCmdDenyAlertRadio);
    pcCmdLayout->addWidget(m_pcCmdPromptRadio);
    pcCmdLayout->addWidget(m_pcCmdAllowAlwaysRadio);
    // Default selection mirrors the SessionConfig default (DenyAndAlert).
    m_pcCmdDenyAlertRadio->setChecked(true);
    m_linkOpenConfirmCheck = new QCheckBox(tr("Confirm before opening terminal links"), pcCmdGroup);
    m_linkOpenConfirmCheck->setObjectName("linkOpenConfirm");
    m_linkOpenConfirmCheck->setToolTip(tr("Applies when Tools > Highlight links is enabled."));
    pcCmdLayout->addWidget(m_linkOpenConfirmCheck);
    pcCmdGroup->setLayout(pcCmdLayout);
    const int pcCommandsPage = addPage(pcCmdGroup);

    // Terminal theme group
    QGroupBox *themeGroup = new QGroupBox("Terminal Theme", this);
    QFormLayout *themeLayout = new QFormLayout(themeGroup);
    m_themeCombo = new QComboBox(this);
    auto &themeMgr = ui::themes::TerminalThemeManager::instance();
    const auto refreshThemes = [this, &themeMgr] {
        const auto selected = m_themeCombo->currentData();
        const QSignalBlocker blocker(m_themeCombo);
        m_themeCombo->clear();
        for (const QString &id : themeMgr.availableThemes()) {
            const auto theme = themeMgr.theme(id);
            const QString label = theme.builtin ? theme.displayName + " (built-in)" : theme.displayName;
            m_themeCombo->addItem(label, id);
        }
        const int index = m_themeCombo->findData(selected);
        if (index >= 0)
            m_themeCombo->setCurrentIndex(index);
    };
    refreshThemes();
    connect(&themeMgr, &ui::themes::TerminalThemeManager::themeRegistered, this, refreshThemes);
    themeLayout->addRow("Theme:", m_themeCombo);
    themeGroup->setLayout(themeLayout);
    const int themePage = addPage(themeGroup);

    // Startup script group
    QGroupBox *scriptGroup = new QGroupBox("Startup Script", this);
    QFormLayout *scriptLayout = new QFormLayout(scriptGroup);

    // Library scripts plus whatever is currently attached
    m_scriptCombo = new QComboBox(this);
    m_scriptCombo->setToolTip(QString("Scripts in %1").arg(core::scriptsDirectory()));
    scriptLayout->addRow("Script:", m_scriptCombo);

    QHBoxLayout *scriptButtonsLayout = new QHBoxLayout();
    m_browseScriptButton = new QPushButton("Browse...", this);
    m_browseScriptButton->setToolTip("Attach a script file from anywhere on disk");
    m_newScriptButton = new QPushButton("New...", this);
    m_newScriptButton->setToolTip("Create a script in the library, attach it and open it for editing");
    m_editScriptButton = new QPushButton("Edit...", this);
    m_editScriptButton->setToolTip("Edit the attached script using the editor selected in Settings > Scripts > Editor & Library");
    m_reloadScriptButton = new QPushButton("Reload", this);
    m_reloadScriptButton->setToolTip("Re-read the attached script file into this session");
    scriptButtonsLayout->addWidget(m_browseScriptButton);
    scriptButtonsLayout->addWidget(m_newScriptButton);
    scriptButtonsLayout->addWidget(m_editScriptButton);
    scriptButtonsLayout->addWidget(m_reloadScriptButton);
    scriptButtonsLayout->addStretch();
    scriptLayout->addRow("", scriptButtonsLayout);

    m_scriptSourceLabel = new QLabel(this);
    m_scriptSourceLabel->setWordWrap(true);
    m_scriptSourceLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    scriptLayout->addRow("Source:", m_scriptSourceLabel);

    m_scriptLinkedCheck = new QCheckBox("Re-read the script file every time the session connects", this);
    m_scriptLinkedCheck->setToolTip(
        "When enabled, edits to the script file apply on the next connect. "
        "When disabled, the session keeps the copy taken when the script was attached. "
        "The saved copy is still used if the file is missing.");
    scriptLayout->addRow("", m_scriptLinkedCheck);

    m_scriptTriggerCombo = new QComboBox(this);
    m_scriptTriggerCombo->addItem("Shortly after connecting",
                                  static_cast<int>(session::StartupScriptTrigger::AfterConnect));
    m_scriptTriggerCombo->addItem("When the first input screen is ready",
                                  static_cast<int>(session::StartupScriptTrigger::FirstScreen));
    m_scriptTriggerCombo->setToolTip(
        "\"First input screen\" waits until the host has sent a screen with input "
        "fields (usually the sign-on screen) and unlocked the keyboard.");
    scriptLayout->addRow("Run:", m_scriptTriggerCombo);

    m_scriptOnReconnectCheck = new QCheckBox("Run again when the session is reconnected", this);
    m_scriptOnReconnectCheck->setChecked(true);
    scriptLayout->addRow("", m_scriptOnReconnectCheck);

    m_scriptPreview = new StartupScriptPreview(this);
    m_scriptPreview->setObjectName("startupScriptPreview");
    m_scriptPreview->setAccessibleName("Startup script preview");
    m_scriptPreview->setReadOnly(true);
    m_scriptPreview->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_scriptPreview->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_scriptPreview->setPlaceholderText("No startup script attached.");
    m_scriptPreview->setMinimumHeight(140);
    scriptLayout->addRow(m_scriptPreview);
    scriptGroup->setLayout(scriptLayout);

    // Script variables group (dynamic, initially hidden)
    m_scriptVarsGroup = new QGroupBox("Script Variables", this);
    m_scriptVarsLayout = new QFormLayout(m_scriptVarsGroup);
    m_scriptVarsGroup->setLayout(m_scriptVarsLayout);
    m_scriptVarsGroup->setVisible(false);

    QWidget *scriptPageContents = new QWidget(this);
    QVBoxLayout *scriptPageLayout = new QVBoxLayout(scriptPageContents);
    scriptPageLayout->setContentsMargins(0, 0, 0, 0);
    scriptPageLayout->addWidget(scriptGroup);
    scriptPageLayout->addWidget(m_scriptVarsGroup);
    const int scriptPage = addPage(scriptPageContents);

    auto addCategory = [this](QTreeWidgetItem *parent, const QString &label,
                              int pageIndex) {
        QTreeWidgetItem *item = parent
            ? new QTreeWidgetItem(parent, QStringList() << label)
            : new QTreeWidgetItem(m_categoryTree, QStringList() << label);
        item->setData(0, Qt::UserRole, pageIndex);
        return item;
    };

    QTreeWidgetItem *sessionCategory = addCategory(nullptr, "Session", savedSessionsPage);
    addCategory(sessionCategory, "Saved Sessions", savedSessionsPage);
    addCategory(sessionCategory, "Startup Script", scriptPage);
    sessionCategory->setExpanded(true);

    QTreeWidgetItem *connectionCategory = addCategory(nullptr, "Connection", connectionPage);
    QTreeWidgetItem *serverItem = addCategory(connectionCategory, "Server", connectionPage);
    addCategory(connectionCategory, tr("Sign-on"), signOnPage);
    addCategory(connectionCategory, "TLS Certificates", tlsPage);
    addCategory(connectionCategory, "Timeouts & Reconnect", reliabilityPage);
    addCategory(connectionCategory, "PC Commands", pcCommandsPage);
    connectionCategory->setExpanded(true);

    QTreeWidgetItem *terminalCategory = addCategory(nullptr, "Terminal", displayPage);
    addCategory(terminalCategory, "Display", displayPage);
    addCategory(terminalCategory, "Code Page", codePage);
    addCategory(terminalCategory, "Theme", themePage);
    terminalCategory->setExpanded(true);

    connect(m_categoryTree, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem *current, QTreeWidgetItem *) {
                if (current)
                    m_pages->setCurrentIndex(current->data(0, Qt::UserRole).toInt());
            });
    m_categoryTree->setCurrentItem(serverItem);

    QFrame *pagesFrame = new QFrame(this);
    pagesFrame->setFrameShape(QFrame::StyledPanel);
    pagesFrame->setFrameShadow(QFrame::Sunken);
    QVBoxLayout *pagesFrameLayout = new QVBoxLayout(pagesFrame);
    pagesFrameLayout->setContentsMargins(0, 0, 0, 0);
    pagesFrameLayout->addWidget(m_pages);

    splitter->addWidget(m_categoryTree);
    splitter->addWidget(pagesFrame);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 4);
    splitter->setSizes({170, 680});
    mainLayout->addWidget(splitter, 1);

    // Buttons - saving lives here so it is reachable from every page
    QHBoxLayout *buttonLayout = new QHBoxLayout();
    m_saveSessionButton = new QPushButton("Save", this);
    m_saveSessionButton->setToolTip("Save changes to the loaded session, or save as a new session");
    m_saveSessionAsButton = new QPushButton("Save As...", this);
    m_saveSessionAsButton->setToolTip("Save these settings as a new named session");
    m_connectButton = new QPushButton("Connect", this);
    m_connectButton->setDefault(true);
    m_cancelButton = new QPushButton("Cancel", this);
    buttonLayout->addWidget(m_saveSessionButton);
    buttonLayout->addWidget(m_saveSessionAsButton);
    buttonLayout->addStretch();
    buttonLayout->addWidget(m_connectButton);
    buttonLayout->addWidget(m_cancelButton);
    mainLayout->addLayout(buttonLayout);

    // Connect signals
    connect(m_connectButton, &QPushButton::clicked, this, &ConnectDialog::onConnectClicked);
    connect(m_cancelButton, &QPushButton::clicked, this, &ConnectDialog::onCancelClicked);
    connect(m_testConnectionButton, &QPushButton::clicked, this, &ConnectDialog::onTestConnectionClicked);
    connect(m_saveSessionButton, &QPushButton::clicked, this, &ConnectDialog::onSaveSessionClicked);
    connect(m_saveSessionAsButton, &QPushButton::clicked, this, &ConnectDialog::onSaveSessionAsClicked);
    connect(m_loadSessionButton, &QPushButton::clicked, this, &ConnectDialog::onLoadSessionClicked);
    connect(m_deleteSessionButton, &QPushButton::clicked, this, &ConnectDialog::onDeleteSessionClicked);
    connect(m_scriptCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &ConnectDialog::onScriptComboChanged);
    connect(m_browseScriptButton, &QPushButton::clicked, this, &ConnectDialog::onBrowseScriptClicked);
    connect(m_newScriptButton, &QPushButton::clicked, this, &ConnectDialog::onNewScriptClicked);
    connect(m_editScriptButton, &QPushButton::clicked, this, &ConnectDialog::onEditScriptClicked);
    connect(m_reloadScriptButton, &QPushButton::clicked, this, &ConnectDialog::onReloadScriptClicked);
    connect(m_sessionCombo, QOverload<const QString &>::of(&QComboBox::currentTextChanged), this, &ConnectDialog::onSessionComboChanged);
    // Initial state: disable delete for "(New Session)"
    m_deleteSessionButton->setEnabled(false);
}

void ConnectDialog::updateUI() {
    m_hostnameEdit->setText(m_currentConfig.hostname());
    m_portSpin->setValue(m_currentConfig.port());
    m_tlsCheck->setChecked(m_currentConfig.useTLS());
    m_allowInvalidCertsCheck->setChecked(m_currentConfig.allowInvalidCertificates());
    m_linkOpenConfirmCheck->setChecked(m_currentConfig.linkOpenConfirm());
    switch (m_currentConfig.pcCommandPolicy()) {
    case session::PcCommandPolicy::Deny:
        m_pcCmdDenyRadio->setChecked(true);
        break;
    case session::PcCommandPolicy::DenyAndAlert:
        m_pcCmdDenyAlertRadio->setChecked(true);
        break;
    case session::PcCommandPolicy::AllowWithPrompt:
        m_pcCmdPromptRadio->setChecked(true);
        break;
    case session::PcCommandPolicy::AllowAlways:
        m_pcCmdAllowAlwaysRadio->setChecked(true);
        break;
    }
    m_usernameEdit->setText(m_currentConfig.username());
    m_connectTimeoutSpin->setValue(m_currentConfig.connectTimeoutSeconds());
    m_keepaliveSpin->setValue(m_currentConfig.keepaliveIntervalSeconds());
    m_autoReconnectCheck->setChecked(m_currentConfig.autoReconnect());
    m_reconnectDelaySpin->setValue(m_currentConfig.autoReconnectDelaySeconds());
    m_reconnectAttemptsSpin->setValue(m_currentConfig.autoReconnectMaxAttempts());
    m_reconnectDelaySpin->setEnabled(m_currentConfig.autoReconnect());
    m_reconnectAttemptsSpin->setEnabled(m_currentConfig.autoReconnect());
    m_tlsCaFileEdit->setText(m_currentConfig.tlsCaCertificateFile());
    m_tlsClientCertEdit->setText(m_currentConfig.tlsClientCertificateFile());
    m_tlsClientKeyEdit->setText(m_currentConfig.tlsClientKeyFile());
    m_passwordEdit->setText(m_currentConfig.password());
    const auto &signOn = m_currentConfig.signOnOptions();
    m_kerberosCheck->setChecked(signOn.kerberos);
    m_passwordSubstituteCombo->setCurrentIndex(qMax(0, m_passwordSubstituteCombo->findData(int(signOn.passwordSubstitute))));
    m_currentLibraryEdit->setText(signOn.currentLibrary);
    m_initialMenuEdit->setText(signOn.initialMenu);
    m_initialProgramEdit->setText(signOn.initialProgram);
    m_keyboardTypeEdit->setText(signOn.keyboardType);
    m_mcpAllowedCheck->setChecked(m_currentConfig.mcpAllowed());
    // Select device type in combo if supported
    int idx = m_deviceCombo->findText(m_currentConfig.deviceType());
    if (idx >= 0) {
        m_deviceCombo->setCurrentIndex(idx);
        const auto *dev =
            tn5250::devices::findSupportedDevice(m_currentConfig.deviceType());
        if (dev) {
            m_rowsSpin->setValue(dev->lines);
            m_colsSpin->setValue(dev->columns);
        }
        m_customDeviceEdit->setText(m_currentConfig.deviceType());
        m_customDeviceEdit->setEnabled(false);
        m_customDeviceLabel->setVisible(false);
        m_customDeviceEdit->setVisible(false);
        m_displayGroup->setEnabled(false);
    } else {
        // Custom device type
        m_deviceCombo->setCurrentIndex(m_customDeviceIndex);
        m_customDeviceEdit->setText(m_currentConfig.deviceType());
        m_customDeviceEdit->setEnabled(true);
        m_customDeviceLabel->setVisible(true);
        m_customDeviceEdit->setVisible(true);
        m_rowsSpin->setValue(m_currentConfig.screenRows());
        m_colsSpin->setValue(m_currentConfig.screenCols());
        m_displayGroup->setEnabled(true);
    }

    // Device name (workstation identifier)
    m_deviceNameEdit->setText(m_currentConfig.deviceName());
    m_associatedPrinterEdit->setText(m_currentConfig.associatedPrinter());

    // Code page
    int cpIdx = m_codePageCombo->findData(static_cast<int>(m_currentConfig.codePage()));
    if (cpIdx >= 0) {
        m_codePageCombo->setCurrentIndex(cpIdx);
    }

    // Terminal theme
    int themeIdx = m_themeCombo->findData(m_currentConfig.terminalThemeId());
    if (themeIdx < 0)
        themeIdx = m_themeCombo->findData(ui::themes::TerminalThemeManager::defaultThemeId());
    m_themeCombo->setCurrentIndex(themeIdx);

    // Startup script. A linked script picks up edits made to its file since
    // the session was saved; a missing or broken file keeps the saved copy.
    if (m_currentConfig.startupScriptLinked() && !m_currentConfig.startupScriptPath().isEmpty()) {
        // Reset the variable fields to this config first so the reload does
        // not carry over values typed for a previously loaded session.
        rebuildScriptVariableFields();
        attachScriptFromFile(m_currentConfig.startupScriptPath(), /*quiet*/ true);
    }
    m_scriptLinkedCheck->setChecked(m_currentConfig.startupScriptLinked());
    int triggerIdx = m_scriptTriggerCombo->findData(
        static_cast<int>(m_currentConfig.startupScriptTrigger()));
    m_scriptTriggerCombo->setCurrentIndex(triggerIdx >= 0 ? triggerIdx : 0);
    m_scriptOnReconnectCheck->setChecked(m_currentConfig.startupScriptOnReconnect());
    populateScriptCombo();
    updateScriptControls();
    rebuildScriptVariableFields();
}

session::SessionConfig ConnectDialog::getSessionConfig() const {
    session::SessionConfig config;
    config.setName(m_savedSessionName.isEmpty() ? QStringLiteral("Current Session")
                                                : m_savedSessionName);
    config.setHostname(m_hostnameEdit->text());
    config.setPort(static_cast<quint16>(m_portSpin->value()));
    config.setUseTLS(m_tlsCheck->isChecked());
    config.setAllowInvalidCertificates(m_allowInvalidCertsCheck->isChecked());
    config.setLinkOpenConfirm(m_linkOpenConfirmCheck->isChecked());
    if (m_pcCmdAllowAlwaysRadio->isChecked()) {
        config.setPcCommandPolicy(session::PcCommandPolicy::AllowAlways);
    } else if (m_pcCmdPromptRadio->isChecked()) {
        config.setPcCommandPolicy(session::PcCommandPolicy::AllowWithPrompt);
    } else if (m_pcCmdDenyAlertRadio->isChecked()) {
        config.setPcCommandPolicy(session::PcCommandPolicy::DenyAndAlert);
    } else {
        config.setPcCommandPolicy(session::PcCommandPolicy::Deny);
    }
    config.setConnectTimeoutSeconds(m_connectTimeoutSpin->value());
    config.setKeepaliveIntervalSeconds(m_keepaliveSpin->value());
    config.setAutoReconnect(m_autoReconnectCheck->isChecked());
    config.setAutoReconnectDelaySeconds(m_reconnectDelaySpin->value());
    config.setAutoReconnectMaxAttempts(m_reconnectAttemptsSpin->value());
    config.setTlsCaCertificateFile(m_tlsCaFileEdit->text().trimmed());
    config.setTlsClientCertificateFile(m_tlsClientCertEdit->text().trimmed());
    config.setTlsClientKeyFile(m_tlsClientKeyEdit->text().trimmed());
    if (m_deviceCombo->currentIndex() == m_customDeviceIndex) {
        config.setDeviceType(m_customDeviceEdit->text());
    } else {
        config.setDeviceType(m_deviceCombo->currentText());
    }
    config.setDeviceName(m_deviceNameEdit->text().trimmed());
    config.setAssociatedPrinter(m_associatedPrinterEdit->text());
    config.setScreenRows(m_rowsSpin->value());
    config.setScreenCols(m_colsSpin->value());
    tn5250::client::SignOnOptions signOn;
    signOn.kerberos = m_kerberosCheck->isChecked();
    if (!signOn.kerberos) {
        config.setUsername(m_usernameEdit->text());
        config.setPassword(m_passwordEdit->text());
    }
    signOn.passwordSubstitute = static_cast<tn5250::client::PasswordSubstitute>(m_passwordSubstituteCombo->currentData().toInt());
    signOn.currentLibrary = m_currentLibraryEdit->text().trimmed();
    signOn.initialMenu = m_initialMenuEdit->text().trimmed();
    signOn.initialProgram = m_initialProgramEdit->text().trimmed();
    signOn.keyboardType = m_keyboardTypeEdit->text().trimmed().toUpper();
    config.setSignOnOptions(signOn);
    config.setMcpAllowed(m_mcpAllowedCheck->isChecked());
    config.setCodePage(static_cast<core::CodePage::ID>(
        m_codePageCombo->currentData().toInt()));
    config.setTerminalThemeId(m_themeCombo->currentData().toString());
    config.setStartupScriptSource(m_currentConfig.startupScriptSource());
    config.setStartupScriptName(m_currentConfig.startupScriptName());
    config.setStartupScriptPath(m_currentConfig.startupScriptPath());
    // Match & Replace has no field here: keep the loaded session's rules,
    // or Connect and Save would drop them (#462)
    config.setTerminalZoomPercent(m_currentConfig.terminalZoomPercent());
    config.setMatchReplaceEnabled(m_currentConfig.matchReplaceEnabled());
    config.setMatchReplaceRules(m_currentConfig.matchReplaceRules());
    config.setViewOptions(m_currentConfig.viewOptions());
    config.setStartupScriptLinked(m_scriptLinkedCheck->isChecked());
    config.setStartupScriptTrigger(static_cast<session::StartupScriptTrigger>(
        m_scriptTriggerCombo->currentData().toInt()));
    config.setStartupScriptOnReconnect(m_scriptOnReconnectCheck->isChecked());
    // A blank field leaves the variable undefined, so the script's
    // "IF NOT ISSET $SESSION_..." fallback (for example an INPUT prompt) runs.
    QHash<QString, QString> vars;
    for (auto it = m_scriptVarEdits.constBegin(); it != m_scriptVarEdits.constEnd(); ++it) {
        if (!it.value()->text().isEmpty())
            vars[it.key()] = it.value()->text();
    }
    config.setSessionVariables(vars);
    return config;
}

void ConnectDialog::setSessionConfig(const session::SessionConfig &config) {
    m_currentConfig = config;
    updateUI();
}

void ConnectDialog::prepareToEditSavedSessions(const QString &preferredName) {
    setWindowTitle("Edit Saved Sessions");
    m_connectButton->hide();
    m_cancelButton->setText("Close");
    m_cancelButton->setDefault(true);
    const int preferred = m_sessionCombo->findText(preferredName);
    if (preferred > 0)
        m_sessionCombo->setCurrentIndex(preferred);
    else if (m_sessionCombo->count() > 1)
        m_sessionCombo->setCurrentIndex(1);
}

void ConnectDialog::loadSession(const QString &sessionName) {
    if (sessionName.isEmpty() || sessionName == "(New Session)") {
        return;
    }

    session::SessionManager sessionManager(this);
    session::SessionConfig config;
    if (sessionManager.loadSession(sessionName, config)) {
        m_savedSessionName = sessionName;
        setSessionConfig(config);
        emit sessionSelected(sessionName);
    } else {
        qt_ui_style::StyledMessageBox::warning(
            this, "Load Session",
            QString("Failed to load session: %1").arg(sessionName)
        );
    }
}

bool ConnectDialog::isSavedSessionName(const QString &name) {
    return !name.isEmpty() && name != "Current Session"
        && name != "Command Line Session" && name != "(New Session)";
}

bool ConnectDialog::promptSaveSessionAs(QWidget *parent, session::SessionConfig &config,
                                        std::optional<QByteArray> profileSnapshot) {
    if (config.hostname().isEmpty()) {
        qt_ui_style::StyledMessageBox::warning(parent, "Save Session",
                                               "Hostname is required to save a session.");
        return false;
    }

    const QString currentName = config.name();
    const QString suggested = session::SessionManager().sessionExists(currentName)
        ? currentName
        : QString("%1:%2").arg(config.hostname()).arg(config.port());
    bool ok = false;
    const QString sessionName = qt_ui_style::StyledInputDialog::getText(
        parent, "Save Session", "Session name:", QLineEdit::Normal,
        suggested, &ok
    ).trimmed();
    if (!ok || sessionName.isEmpty()) {
        return false;
    }
    if (!isSavedSessionName(sessionName)) {
        qt_ui_style::StyledMessageBox::warning(
            parent, "Save Session",
            QString("'%1' is a reserved name. Please choose another.").arg(sessionName));
        return false;
    }

    // The profile library may have changed while the name prompt was open.
    session::SessionManager sessionManager;
    QString confirmation;
    if (sessionManager.sessionExists(sessionName)) {
        if (sessionName != currentName) {
            confirmation = QString("A session named '%1' already exists. Overwrite it?").arg(sessionName);
        } else if (profileSnapshot) {
            session::SessionConfig saved;
            if (!sessionManager.loadSession(sessionName, saved)
                || QJsonDocument(saved.toJson()).toJson(QJsonDocument::Compact) != *profileSnapshot) {
                confirmation = QString("The saved session '%1' was changed since this tab opened it.\n\n"
                                       "Replace it with this tab's settings? The other changes will be lost.")
                    .arg(sessionName);
            }
        }
    }
    if (!confirmation.isEmpty()
        && qt_ui_style::StyledMessageBox::question(parent, "Save Session", confirmation)
            != qt_ui_style::StyledMessageBox::Yes) {
        return false;
    }

    session::SessionConfig toSave = config;
    toSave.setName(sessionName);
    if (!toSave.isValid() || !sessionManager.saveSession(toSave)) {
        qt_ui_style::StyledMessageBox::warning(parent, "Save Session", "Failed to save session.");
        return false;
    }
    config.setName(sessionName);
    return true;
}

void ConnectDialog::saveCurrentSession() {
    if (m_savedSessionName.isEmpty()) {
        saveCurrentAsSession();
        return;
    }

    session::SessionConfig config = getSessionConfig();
    if (config.hostname().isEmpty()) {
        qt_ui_style::StyledMessageBox::warning(this, "Save Session",
                                               "Hostname is required to save a session.");
        return;
    }
    if (!deviceSupportsScreenSize(this, "Save Session", config))
        return;
    session::SessionManager sessionManager(this);
    if (!config.isValid() || !sessionManager.saveSession(config)) {
        qt_ui_style::StyledMessageBox::warning(this, "Save Session", "Failed to save session.");
        return;
    }
    m_currentConfig = config;
    qt_ui_style::StyledMessageBox::information(
        this, "Save Session",
        QString("Session '%1' saved successfully.").arg(m_savedSessionName)
    );
}

void ConnectDialog::saveCurrentAsSession() {
    session::SessionConfig config = getSessionConfig();
    if (!deviceSupportsScreenSize(this, "Save Session", config))
        return;
    if (!promptSaveSessionAs(this, config)) {
        return;
    }
    const QString sessionName = config.name();
    m_savedSessionName = sessionName;
    m_currentConfig = config;

    // Select the saved entry without reloading it over the form
    {
        QSignalBlocker blocker(m_sessionCombo);
        if (m_sessionCombo->findText(sessionName) == -1) {
            m_sessionCombo->addItem(sessionName);
        }
        m_sessionCombo->setCurrentText(sessionName);
    }
    m_deleteSessionButton->setEnabled(true);
    m_exportSessionButton->setEnabled(true);
    qt_ui_style::StyledMessageBox::information(
        this, "Save Session",
        QString("Session '%1' saved successfully.").arg(sessionName)
    );
}

QStringList ConnectDialog::availableSessions() const {
    session::SessionManager sessionManager;
    return sessionManager.listSessions();
}

void ConnectDialog::onConnectClicked() {
    session::SessionConfig config = getSessionConfig();

    if (!config.isValid()) {
        qt_ui_style::StyledMessageBox::warning(this, "Connect", "Please fill in all required fields.\n"
                                              "Hostname is required.");
        return;
    }
    if (!deviceSupportsScreenSize(this, "Connect", config))
        return;

    emit connectRequested(config);
    accept();
}

void ConnectDialog::onCancelClicked() { reject(); }

void ConnectDialog::onTestConnectionClicked() {
    if (m_testClient)
        return;
    const session::SessionConfig config = getSessionConfig();
    if (config.hostname().isEmpty()) {
        finishConnectionTest("Enter a hostname first.", false);
        return;
    }

    using tn5250::client::TN5250Client;
    m_testClient = new TN5250Client(this);
    m_testClient->setAllowInvalidCertificates(config.allowInvalidCertificates());
    m_testClient->setConnectTimeout(config.connectTimeoutSeconds() * 1000);
    m_testClient->setTlsCaCertificateFile(config.tlsCaCertificateFile());
    m_testClient->setTlsClientCertificate(config.tlsClientCertificateFile(),
                                          config.tlsClientKeyFile());

    const QString target = QString("%1:%2").arg(config.hostname()).arg(config.port());
    const bool tls = config.useTLS();
    // Negotiating means TCP is up and, for TLS, the handshake succeeded.
    // Stop there so the host never creates a device for the test.
    connect(m_testClient, &TN5250Client::stateChanged, this,
        [this, target, tls](TN5250Client::ConnectionState state) {
            if (state == TN5250Client::ConnectionState::Negotiating)
                finishConnectionTest(tls ? QString("OK - %1 reachable, TLS handshake succeeded.").arg(target)
                                         : QString("OK - %1 reachable.").arg(target),
                                     true);
        });
    connect(m_testClient, &TN5250Client::errorOccurred, this,
        [this, target](const QString &error) {
            finishConnectionTest(QString("Failed - %1: %2").arg(target, error), false);
        });

    m_testConnectionButton->setEnabled(false);
    m_testConnectionResult->setText(QString("Connecting to %1...").arg(target));
    m_testConnectionResult->setStyleSheet(QString());
    m_testClient->connectToHost(config.hostname(), config.port(), tls);
}

void ConnectDialog::finishConnectionTest(const QString &message, bool ok) {
    if (m_testClient) {
        // We are inside one of the client's signals: detach and delete later;
        // its destructor closes the socket.
        m_testClient->disconnect(this);
        m_testClient->deleteLater();
        m_testClient = nullptr;
    }
    m_testConnectionButton->setEnabled(true);
    m_testConnectionResult->setText(message);
    m_testConnectionResult->setStyleSheet(ok ? "color: #2e9d4f;" : "color: #d9534f;");
}

void ConnectDialog::onSaveSessionClicked() { saveCurrentSession(); }

void ConnectDialog::onSaveSessionAsClicked() { saveCurrentAsSession(); }

void ConnectDialog::onLoadSessionClicked() {
    QString sessionName = m_sessionCombo->currentText();
    loadSession(sessionName);
}

void ConnectDialog::onImportSessionClicked() {
    const QString title = "Import Session Profile";
    const QString path = qt_ui_style::StyledFileDialog::getOpenFileName(
        this, title, QString(), "Session profiles (*.json);;All files (*)");
    if (path.isEmpty())
        return;

    session::SessionConfig config;
    QString error;
    QStringList dependencies;
    if (!session::SessionManager::readImportedSession(path, config, dependencies, error)) {
        qt_ui_style::StyledMessageBox::warning(this, title, error);
        return;
    }
    if (!deviceSupportsScreenSize(this, title, config))
        return;

    if (!isSavedSessionName(config.name()) || session::SessionManager().sessionExists(config.name())) {
        bool ok = false;
        const QString name = qt_ui_style::StyledInputDialog::getText(
            this, title, "This name is in use or reserved. Choose a new profile name.",
            QLineEdit::Normal, config.name() + " (imported)", &ok).trimmed();
        if (!ok || name.isEmpty())
            return;
        config.setName(name);
    }

    session::SessionManager manager;
    if (!isSavedSessionName(config.name()) || manager.sessionExists(config.name())) {
        qt_ui_style::StyledMessageBox::warning(this, title, "That profile name is in use or reserved.");
        return;
    }
    if (!manager.saveSession(config)) {
        qt_ui_style::StyledMessageBox::warning(this, title, "Could not save the imported profile.");
        return;
    }

    if (m_sessionCombo->findText(config.name()) < 0)
        m_sessionCombo->addItem(config.name());
    m_sessionCombo->setCurrentText(config.name());

    QString message = QString("Imported profile \"%1\".").arg(config.name());
    if (!dependencies.isEmpty()) {
        message += "\n\nConfigure these files on this workstation before connecting:\n";
        message += dependencies.join('\n');
    }
    // The dependency paths come from the file and must render as plain text.
    qt_ui_style::StyledMessageBox::information(
        this, title, "<p>" + message.toHtmlEscaped().replace('\n', "<br>") + "</p>");
}

void ConnectDialog::onExportSessionClicked() {
    const QString name = m_sessionCombo->currentText();
    if (!isSavedSessionName(name))
        return;

    const QString title = "Export Session Profile";
    const QString path = qt_ui_style::StyledFileDialog::getSaveFileName(
        this, title, QDir::home().filePath("5250ng-session.json"), "Session profiles (*.json)");
    if (path.isEmpty())
        return;

    session::SessionManager manager;
    QString error;
    if (!manager.exportSession(name, path, error)) {
        qt_ui_style::StyledMessageBox::warning(this, title, error);
        return;
    }
    qt_ui_style::StyledMessageBox::information(this, title,
        "Profile exported. Credentials, session variables, and startup script contents are excluded.");
}

void ConnectDialog::onSessionComboChanged(const QString &sessionName) {
    m_exportSessionButton->setEnabled(isSavedSessionName(sessionName));
    if (sessionName != "(New Session)") {
        loadSession(sessionName);
        m_deleteSessionButton->setEnabled(true);
    } else {
        // Keep connection settings for the new session. Sign-on credentials
        // are specific to the saved profile and must be entered again.
        m_savedSessionName.clear();
        m_currentConfig.setUsername({});
        m_currentConfig.setPassword({});
        m_usernameEdit->clear();
        m_passwordEdit->clear();
        m_deleteSessionButton->setEnabled(false);
    }
}

void ConnectDialog::onDeviceComboChanged(int index) {
    if (index == m_customDeviceIndex) {
        // Show and enable custom device type field
        m_customDeviceLabel->setVisible(true);
        m_customDeviceEdit->setVisible(true);
        m_customDeviceEdit->setEnabled(true);
        m_displayGroup->setEnabled(true);
        m_customDeviceEdit->clear();
    } else if (index >= 0 && index < m_customDeviceIndex) {
        // Hide custom device type field for predefined devices
        m_customDeviceLabel->setVisible(false);
        m_customDeviceEdit->setVisible(false);
        m_customDeviceEdit->setEnabled(false);
        m_displayGroup->setEnabled(false);
        const auto &dev = m_supported[index];
        m_rowsSpin->setValue(dev.lines);
        m_colsSpin->setValue(dev.columns);
        m_customDeviceEdit->setText(dev.model);
    }
}

bool ConnectDialog::attachScriptFromFile(const QString &filePath, bool quiet) {
    QString error;
    const auto source = core::readToolTextFile(filePath, QStringLiteral("UTF-8"), error);
    if (!source) {
        if (!quiet)
            qt_ui_style::StyledMessageBox::warning(this, "Attach Script",
                QString("Failed to read script file:\n%1\n%2").arg(filePath, error));
        return false;
    }

    // Parse script and check for errors
    core::scripting::ScriptParser parser;
    auto result = parser.parse(*source);
    if (result.hasErrors()) {
        if (!quiet) {
            QStringList msgs;
            for (const auto &err : result.errors)
                msgs << QString("Line %1: %2").arg(err.line).arg(err.message);
            qt_ui_style::StyledMessageBox::warning(
                this, "Script Error",
                QString("The script contains errors:\n\n%1").arg(msgs.join("\n")));
        }
        return false;
    }

    // Keep values already typed into the variable fields
    QHash<QString, QString> vars = m_currentConfig.sessionVariables();
    for (auto it = m_scriptVarEdits.constBegin(); it != m_scriptVarEdits.constEnd(); ++it)
        vars[it.key()] = it.value()->text();
    m_currentConfig.setSessionVariables(vars);

    m_currentConfig.setStartupScriptSource(*source);
    m_currentConfig.setStartupScriptName(QFileInfo(filePath).fileName());
    m_currentConfig.setStartupScriptPath(QFileInfo(filePath).absoluteFilePath());
    rebuildScriptVariableFields();
    updateScriptControls();
    return true;
}

void ConnectDialog::detachScript() {
    m_currentConfig.setStartupScriptSource(QString());
    m_currentConfig.setStartupScriptName(QString());
    m_currentConfig.setStartupScriptPath(QString());
    m_currentConfig.setSessionVariables({});
    m_scriptLinkedCheck->setChecked(false);
    rebuildScriptVariableFields();
    updateScriptControls();
}

void ConnectDialog::populateScriptCombo() {
    QSignalBlocker blocker(m_scriptCombo);
    m_scriptCombo->clear();
    m_scriptCombo->addItem("(None)", QString());

    const QString attachedPath = m_currentConfig.startupScriptPath();
    const bool attached = !m_currentConfig.startupScriptSource().isEmpty();
    int selected = 0;
    for (const QFileInfo &fi : core::listLibraryScripts()) {
        m_scriptCombo->addItem(fi.fileName(), fi.absoluteFilePath());
        if (attached && fi.absoluteFilePath() == attachedPath)
            selected = m_scriptCombo->count() - 1;
    }

    // An attached script outside the library (or one saved without a path)
    // still needs an entry so the combo reflects what will run.
    if (attached && selected == 0) {
        const QString label = attachedPath.isEmpty()
            ? QString("%1 (saved copy)").arg(m_currentConfig.startupScriptName())
            : QFileInfo(attachedPath).fileName() + " (external)";
        m_scriptCombo->addItem(label, attachedPath);
        selected = m_scriptCombo->count() - 1;
    }
    m_scriptCombo->setCurrentIndex(selected);
}

void ConnectDialog::updateScriptControls() {
    const bool attached = !m_currentConfig.startupScriptSource().isEmpty();
    const QString path = m_currentConfig.startupScriptPath();
    const bool hasFile = attached && !path.isEmpty() && QFileInfo::exists(path);

    // A script attached as a saved copy (no file) can still be edited
    m_editScriptButton->setEnabled(attached);
    m_reloadScriptButton->setEnabled(hasFile);
    m_scriptLinkedCheck->setEnabled(attached && !path.isEmpty());
    m_scriptTriggerCombo->setEnabled(attached);
    m_scriptOnReconnectCheck->setEnabled(attached);

    if (!attached) {
        m_scriptSourceLabel->setText("(None)");
    } else if (path.isEmpty()) {
        m_scriptSourceLabel->setText("Saved copy only - no file is linked to this session.");
    } else if (!hasFile) {
        m_scriptSourceLabel->setText(QString("%1 (file not found - the saved copy will be used)").arg(path));
    } else {
        m_scriptSourceLabel->setText(path);
    }
    m_scriptPreview->setPlainText(m_currentConfig.startupScriptSource());
}

void ConnectDialog::onScriptComboChanged(int index) {
    if (index <= 0) {
        detachScript();
        return;
    }
    const QString path = m_scriptCombo->itemData(index).toString();
    if (path.isEmpty() || path == m_currentConfig.startupScriptPath())
        return;
    attachScriptFromFile(path, /*quiet*/ false);
    // Re-sync the combo: on failure this restores the previous selection
    populateScriptCombo();
}

void ConnectDialog::onBrowseScriptClicked() {
    QString filePath = QFileDialog::getOpenFileName(
        this, "Attach Startup Script", core::scriptsDirectory(),
        "5250 Scripts (*.5250script);;All Files (*)");
    if (filePath.isEmpty())
        return;
    attachScriptFromFile(filePath, /*quiet*/ false);
    populateScriptCombo();
}

void ConnectDialog::onNewScriptClicked() {
    bool ok = false;
    const QString name = qt_ui_style::StyledInputDialog::getText(
        this, "New Script", "Script name:", QLineEdit::Normal, "startup", &ok).trimmed();
    if (!ok || name.isEmpty())
        return;
    const QString path = core::createScriptFromTemplate(name);
    if (path.isEmpty()) {
        qt_ui_style::StyledMessageBox::warning(this, "New Script", "Failed to create the script file.");
        return;
    }
    const bool attached = attachScriptFromFile(path, /*quiet*/ false);
    if (attached) {
        // The user is about to edit the file, so pick up those edits on connect
        m_scriptLinkedCheck->setChecked(true);
    }
    populateScriptCombo();
    if (attached)
        onEditScriptClicked();
}

void ConnectDialog::onEditScriptClicked() {
    if (m_currentConfig.startupScriptSource().isEmpty())
        return;
    const QString path = m_currentConfig.startupScriptPath();
    const bool hasFile = !path.isEmpty() && QFileInfo::exists(path);
    if (hasFile && ScriptEditorWindow::editorPreference() == ScriptEditorWindow::EditorPreference::External) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
        return;
    }

    // Edit in a modal dialog: a separate editor window would be blocked by
    // this modal dialog until it closes
    QString text = m_currentConfig.startupScriptSource();
    if (hasFile) {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly | QIODevice::Text))
            text = QString::fromUtf8(file.readAll());
    }
    const QString title = hasFile ? QString("Edit %1").arg(QFileInfo(path).fileName())
                                  : QString("Edit Startup Script (saved copy)");
    if (!ScriptEditorDialog::edit(this, title, text))
        return;

    if (hasFile) {
        // flush() before commit(): commit() does not see an error from the
        // final buffered write (Qt 6.4) and would rename a truncated file.
        QSaveFile file(path);
        const QByteArray data = text.toUtf8();
        if (!file.open(QIODevice::WriteOnly | QIODevice::Text)
            || file.write(data) != data.size() || !file.flush() || !file.commit()) {
            qt_ui_style::StyledMessageBox::warning(this, "Edit Script",
                QString("Failed to save %1:\n%2").arg(path, file.errorString()));
            return;
        }
        // Re-attach so the saved copy, preview and variables follow the file
        attachScriptFromFile(path, /*quiet*/ false);
        return;
    }

    core::scripting::ScriptParser parser;
    const auto result = parser.parse(text);
    if (result.hasErrors()) {
        QStringList msgs;
        for (const auto &err : result.errors)
            msgs << QString("Line %1: %2").arg(err.line).arg(err.message);
        qt_ui_style::StyledMessageBox::warning(this, "Script Error",
            QString("The script was not updated because it contains errors:\n\n%1").arg(msgs.join("\n")));
        return;
    }
    m_currentConfig.setStartupScriptSource(text);
    rebuildScriptVariableFields();
    updateScriptControls();
}

void ConnectDialog::onReloadScriptClicked() {
    const QString path = m_currentConfig.startupScriptPath();
    if (!path.isEmpty())
        attachScriptFromFile(path, /*quiet*/ false);
}

void ConnectDialog::rebuildScriptVariableFields() {
    // Clear existing fields
    while (m_scriptVarsLayout->count() > 0) {
        QLayoutItem *item = m_scriptVarsLayout->takeAt(0);
        if (item->widget())
            item->widget()->deleteLater();
        delete item;
    }
    m_scriptVarEdits.clear();

    QStringList varNames = core::scripting::extractSessionVariables(
        m_currentConfig.startupScriptSource());

    if (varNames.isEmpty()) {
        m_scriptVarsGroup->setVisible(false);
        return;
    }

    QHash<QString, QString> savedVars = m_currentConfig.sessionVariables();
    for (const QString &varName : varNames) {
        // Derive label from variable name: $SESSION_USERNAME -> "USERNAME"
        QString label = varName.mid(9); // skip "$SESSION_"

        QLineEdit *edit = new QLineEdit(m_scriptVarsGroup);
        edit->setText(savedVars.value(varName));
        m_scriptVarsLayout->addRow(label, edit);
        m_scriptVarEdits[varName] = edit;
    }
    m_scriptVarsGroup->setVisible(true);
}

void ConnectDialog::onDeleteSessionClicked() {
    QString sessionName = m_sessionCombo->currentText();
    if (sessionName.isEmpty() || sessionName == "(New Session)") {
        return;
    }
    auto reply = qt_ui_style::StyledMessageBox::question(
        this, "Delete Session", QString("Delete session '%1'?").arg(sessionName));
    if (reply != qt_ui_style::StyledMessageBox::Yes) {
        return;
    }
    session::SessionManager mgr(this);
    if (mgr.deleteSession(sessionName)) {
        {
            // Removing the current entry makes the combo select its
            // neighbour, which would load that session into the form and
            // then leave it there as an unsaved new session.
            QSignalBlocker blocker(m_sessionCombo);
            int idx = m_sessionCombo->findText(sessionName);
            if (idx >= 0) {
                m_sessionCombo->removeItem(idx);
            }
            m_sessionCombo->setCurrentIndex(m_sessionCombo->findText("(New Session)"));
            m_exportSessionButton->setEnabled(false);
        }
        // Start a new session from defaults rather than the deleted values
        m_currentConfig = session::SessionConfig();
        updateUI();
        m_savedSessionName.clear();
        m_deleteSessionButton->setEnabled(false);
        qt_ui_style::StyledMessageBox::information(this, "Delete Session", QString("Session '%1' deleted.").arg(sessionName));
    } else {
        qt_ui_style::StyledMessageBox::warning(
            this, "Delete Session",
            QString("Failed to delete session '%1'.").arg(sessionName)
        );
    }
}
