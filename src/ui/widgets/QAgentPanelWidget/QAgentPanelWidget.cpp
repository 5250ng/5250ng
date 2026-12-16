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

#include "QAgentPanelWidget.h"
#include <5250script/script_compiler.h>
#include "mcp/script_escape.h"
#include "collapsible_preview.h"
#include "agent/agent_script_runner.h"
#include "agent/auth/oauth_auth.h"
#include "agent/config.h"
#include "agent/markdown_converter.h"
#include "agent/transcript_code_area.h"
#include "agent/screen_context.h"
#include "agent/script_generator.h"
#include "agent/tool_definitions.h"
#include "core/ebcdic.h"
#include "core/read_text_file.h"
#include "core/script_config.h"
#include "ui/themes/color_contrast.h"
#include "ui/themes/manager.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include "ui/widgets/Q5250ScreenWidget/screen_buffer.h"
#include "ui/widgets/QScriptEditorWidget/ScriptSyntaxHighlighter.h"
#include <algorithm>
#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QTextTable>
#include <QFileInfo>
#include <QFile>
#include <QPainter>
#include <QSvgRenderer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointer>
#include <QScopeGuard>
#include <QSaveFile>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStyle>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextList>
#include <QTextDocumentFragment>
#include <QUuid>
#include <numeric>
#include <utility>

namespace ui::widgets {

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static QRegularExpressionMatchIterator sendKeyItems(const QString &keys) {
    static const QRegularExpression tokenPattern(QStringLiteral(R"keys("([^"]*)"|\S+)keys"));
    return tokenPattern.globalMatch(keys);
}

static QString toolChipsHtml(const QStringList &items, const QColor &background, const QColor &text) {
    const int endpoint = background.lightness() < 128 ? 255 : 0;
    const auto channel = [endpoint](int value) { return qRound(value + (endpoint - value) * 0.22); };
    const QColor chipBackground(channel(background.red()), channel(background.green()), channel(background.blue()));
    const auto chipText = themes::readableTextColor(text, chipBackground).name();
    QStringList chips;
    for (const auto &item : items) {
        chips.append(QStringLiteral(
            "<span style='font-family:monospace; white-space:pre-wrap; background-color:%1; color:%2;'>"
            "&nbsp;%3&nbsp;</span>").arg(chipBackground.name(), chipText, item.toHtmlEscaped()));
    }
    return chips.join(QLatin1Char(' '));
}

static auto preserveTranscriptScroll(QTextBrowser *browser) {
    QPointer<QScrollBar> scrollBar(browser->verticalScrollBar());
    const int position = scrollBar->value();
    const bool followEnd = position == scrollBar->maximum();
    return qScopeGuard([scrollBar, position, followEnd] {
        if (scrollBar)
            scrollBar->setValue(followEnd ? scrollBar->maximum() : position);
    });
}

static void appendHtml(QTextBrowser *browser, const QString &html) {
    const auto scroll = preserveTranscriptScroll(browser);
    QTextCursor cursor(browser->document());
    cursor.movePosition(QTextCursor::End);
    if (!browser->document()->isEmpty()) {
        cursor.insertBlock();
        QTextBlockFormat spacer;
        spacer.setTopMargin(6);
        spacer.setBottomMargin(6);
        cursor.setBlockFormat(spacer);
    }
    cursor.insertHtml(html);
}

class AgentTranscriptBrowser : public QTextBrowser {
  public:
    explicit AgentTranscriptBrowser(QWidget *parent) : QTextBrowser(parent) {
        connect(this, &QTextBrowser::anchorClicked, this, [this] { m_anchorActivated = true; });
    }

  protected:
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) {
            m_pressPosition = event->pos();
            m_pressedLink = headerLinkAt(m_pressPosition);
            m_plainPress = event->modifiers() == Qt::NoModifier;
            m_headerDragged = false;
        }
        QTextBrowser::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override {
        QTextBrowser::mouseMoveEvent(event);
        if (!m_pressedLink.isEmpty() && event->pos() != m_pressPosition
            && (movedFromPress(event->pos()) || textCursor().hasSelection())) {
            m_headerDragged = true;
        }
        if (!headerLinkAt(event->pos()).isEmpty())
            viewport()->setCursor(Qt::PointingHandCursor);
        else if (anchorAt(event->pos()).isEmpty())
            viewport()->setCursor(Qt::IBeamCursor);
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        const auto pressed = event->button() == Qt::LeftButton ? std::exchange(m_pressedLink, QUrl()) : QUrl();
        if (!pressed.isEmpty() && (m_headerDragged || movedFromPress(event->pos()))) {
            // Qt can activate a link after a drag returns to the original anchor.
            const QSignalBlocker blockLinks(this);
            QTextBrowser::mouseReleaseEvent(event);
            return;
        }
        const bool headerClick = m_plainPress && !pressed.isEmpty()
            && pressed == headerLinkAt(event->pos()) && event->modifiers() == Qt::NoModifier;
        m_anchorActivated = false;
        QTextBrowser::mouseReleaseEvent(event);
        if (headerClick && !m_anchorActivated && !textCursor().hasSelection())
            emit anchorClicked(pressed);
    }

  private:
    static QUrl cellLink(const QTextTableCell &cell) {
        for (auto fragment = cell.firstCursorPosition().block().begin(); !fragment.atEnd(); ++fragment) {
            const auto href = fragment.fragment().charFormat().anchorHref();
            if (!href.isEmpty())
                return QUrl(href);
        }
        return {};
    }

    QUrl headerLinkAt(const QPoint &point) const {
        const auto cursor = cursorForPosition(point);
        const auto *table = cursor.currentTable();
        if (!table || table->cellAt(cursor).row() != 0)
            return {};
        const int lastColumn = table->columns() - 1;
        const auto toggle = cellLink(table->cellAt(0, lastColumn));
        if (toggle.scheme() != QStringLiteral("toggle"))
            return {};
        const auto first = table->cellAt(0, 0).firstCursorPosition().block().begin().fragment();
        if (!first.charFormat().anchorNames().contains(QStringLiteral("agent-block-") + toggle.path()))
            return {};
        const auto cell = cellLink(table->cellAt(cursor));
        return cell.scheme() == QStringLiteral("agent-copy") ? cell : toggle;
    }

    bool movedFromPress(const QPoint &point) const {
        return (point - m_pressPosition).manhattanLength() >= QApplication::startDragDistance();
    }

    QPoint m_pressPosition;
    QUrl m_pressedLink;
    bool m_anchorActivated = false;
    bool m_headerDragged = false;
    bool m_plainPress = false;
};

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

QAgentPanelWidget::QAgentPanelWidget(QWidget *parent) : QWidget(parent) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // --- Header ---
    auto *headerLayout = new QHBoxLayout();
    headerLayout->setContentsMargins(6, 6, 6, 6);
    headerLayout->setSpacing(4);

    m_headerLabel = new QLabel("Agent", this);
    m_headerLabel->setStyleSheet("font-weight: bold;");
    headerLayout->addWidget(m_headerLabel);

    headerLayout->addStretch();

    m_showSessionButton = new QPushButton(tr("Show session"), this);
    m_showSessionButton->setFixedHeight(22);
    connect(m_showSessionButton, &QPushButton::clicked,
            this, &QAgentPanelWidget::showSessionRequested);
    headerLayout->addWidget(m_showSessionButton);

    m_detachButton = new QPushButton(this);
    m_detachButton->setFixedHeight(22);
    connect(m_detachButton, &QPushButton::clicked, this, [this] {
        emit detachRequested(!m_detached);
    });
    headerLayout->addWidget(m_detachButton);
    setDetached(false);

    m_stopButton = new QPushButton("Stop", this);
    m_stopButton->setFixedHeight(22);
    m_stopButton->setStyleSheet("font-size: 11px; padding: 2px 8px;");
    m_stopButton->setToolTip(tr("Stop the current response and any running tool (Esc)"));
    m_stopButton->setEnabled(false);
    connect(m_stopButton, &QPushButton::clicked, this, [this] {
        cancelActiveWork();
        const QString partial = m_streamedText;
        removeThinkingIndicator();
        if (!partial.isEmpty())
            appendAssistantMessage(partial);
        appendStoppedMarker();
        setInputEnabled(true);
    });
    m_stopShortcut = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    m_stopShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    m_stopShortcut->setEnabled(false);
    m_stopShortcut->setAutoRepeat(false);
    connect(m_stopShortcut, &QShortcut::activated, m_stopButton, &QPushButton::click);
    headerLayout->addWidget(m_stopButton);

    m_clearButton = new QPushButton("Clear", this);
    m_clearButton->setFixedHeight(22);
    m_clearButton->setStyleSheet("font-size: 11px; padding: 2px 8px;");
    connect(m_clearButton, &QPushButton::clicked, this, [this]() {
        m_thinkingBlock = {};
        m_streamedText.clear();
        m_transcriptEntries.clear();
        m_chatHistory->clear();
        // The visible transcript is gone, so the anchors that referenced
        // m_collapsibleBlocks entries are unreachable; release the payloads
        // so the map does not grow monotonically across Clear clicks.
        m_collapsibleBlocks.clear();
        m_copyableContent.clear();
        m_thinkingTimer->stop();
        cancelActiveWork();
        if (m_provider)
            m_provider->clearHistory();
        setInputEnabled(true);
    });
    headerLayout->addWidget(m_clearButton);

    auto *headerWidget = new QWidget(this);
    headerWidget->setLayout(headerLayout);
    headerWidget->setStyleSheet(
        "border-bottom: 1px solid palette(mid);");
    layout->addWidget(headerWidget);

    // --- Chat history ---
    m_chatHistory = new AgentTranscriptBrowser(this);
    m_chatHistory->setReadOnly(true);
    m_chatHistory->document()->setIndentWidth(20);
    m_chatHistory->installEventFilter(this);
    m_chatHistory->viewport()->installEventFilter(this);
    m_chatHistory->setOpenLinks(false);
    m_chatHistory->setOpenExternalLinks(false);
    m_chatHistory->setAccessibleName("Agent transcript");
    connect(m_chatHistory, &QTextBrowser::anchorClicked,
            this, &QAgentPanelWidget::onAnchorClicked);
    m_chatHistory->setFocusPolicy(Qt::StrongFocus);
    m_chatHistory->setTextInteractionFlags(Qt::TextBrowserInteraction | Qt::TextSelectableByKeyboard);
    m_chatHistory->setStyleSheet(
        "QTextBrowser { border: 1px solid transparent; padding: 4px; }"
        "QTextBrowser:focus { border-color: palette(highlight); }");
    layout->addWidget(m_chatHistory, 1);

    // --- Tool call action bar (hidden by default) ---
    m_toolCallBar = new QWidget(this);
    auto *toolBarLayout = new QHBoxLayout(m_toolCallBar);
    toolBarLayout->setContentsMargins(4, 4, 4, 4);
    toolBarLayout->setSpacing(8);

    m_acceptButton = new QPushButton("Run Script", m_toolCallBar);
    const auto updateActionButtonStyle = [this] {
        const auto palette = QApplication::palette();
        const auto &theme = ui::themes::ThemeManager::instance();
        const QColor background(theme.color("agent.tool.success", palette.color(QPalette::Highlight).name()));
        const auto disabled = palette.color(QPalette::Disabled, QPalette::Button);
        const auto foreground = themes::readableTextColor(palette.color(QPalette::ButtonText), background);
        const auto disabledText = themes::readableTextColor(palette.color(QPalette::Disabled, QPalette::ButtonText),
                                                            disabled);
        m_acceptButton->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: %1; color: %2; padding: 6px 16px; font-weight: normal; "
            "border: 1px solid palette(mid); border-radius: 3px; }"
            "QPushButton:disabled { background-color: %3; color: %4; }"
            "QPushButton:enabled:focus, QPushButton:enabled:hover { border-color: %2; }"
            "QPushButton:enabled:pressed { background-color: %2; color: %1; }")
            .arg(background.name(), foreground.name(), disabled.name(), disabledText.name()));
    };
    updateActionButtonStyle();
    toolBarLayout->addWidget(m_acceptButton);

    m_cancelButton = new QPushButton(tr("Cancel"), m_toolCallBar);
    m_cancelButton->setStyleSheet(
        "QPushButton { padding: 6px 16px; }");
    toolBarLayout->addWidget(m_cancelButton);

    toolBarLayout->addStretch();
    m_toolCallBar->setVisible(false);
    layout->addWidget(m_toolCallBar);

    // --- Input area ---
    auto *inputWrapper = new QWidget(this);
    auto *inputWrapperLayout = new QVBoxLayout(inputWrapper);
    inputWrapperLayout->setContentsMargins(4, 4, 4, 4);
    inputWrapperLayout->setSpacing(0);

    m_inputField = new QPlainTextEdit(inputWrapper);
    m_inputField->setPlaceholderText(tr("Type a message... (Enter to send, Shift+Enter for newline)"));
    m_inputField->setMaximumHeight(72);
    m_inputField->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    m_inputField->installEventFilter(this);
    setFocusProxy(m_inputField);
    m_inputField->setTabChangesFocus(true);
    QWidget::setTabOrder(m_inputField, m_chatHistory);
    inputWrapperLayout->addWidget(m_inputField);

    layout->addWidget(inputWrapper);

    // --- Font zoom shortcuts ---
    for (const QKeySequence &sequence :
         QKeySequence::keyBindings(QKeySequence::ZoomIn)) {
        auto *shortcut = new QShortcut(sequence, this);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        shortcut->setWhatsThis(tr("Agent Panel Zoom In"));
        connect(shortcut, &QShortcut::activated, this,
                [this]() { adjustFontSize(1); });
    }
    for (const QKeySequence &sequence :
         QKeySequence::keyBindings(QKeySequence::ZoomOut)) {
        auto *shortcut = new QShortcut(sequence, this);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        shortcut->setWhatsThis(tr("Agent Panel Zoom Out"));
        connect(shortcut, &QShortcut::activated, this,
                [this]() { adjustFontSize(-1); });
    }

    // --- Thinking indicator timer ---
    m_thinkingTimer = new QTimer(this);
    m_thinkingTimer->setInterval(500);
    connect(m_thinkingTimer, &QTimer::timeout, this, [this]() {
        m_thinkingDots = (m_thinkingDots % 3) + 1;
        QString dots = QString(".").repeated(m_thinkingDots);

        if (m_thinkingBlock.isValid()) {
            QTextCursor cursor(m_thinkingBlock);
            cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
            cursor.removeSelectedText();
            auto &tm = ui::themes::ThemeManager::instance();
            QString labelColor = tm.color("agent.assistant.label", "#50c878");
            cursor.insertHtml(
                QStringLiteral("<i style='color:%1;'>Assistant is thinking%2</i>")
                    .arg(labelColor, dots));
        }
    });
    m_toolDurationTimer = new QTimer(this);
    m_toolDurationTimer->setInterval(1000);
    m_toolDurationTimer->setTimerType(Qt::PreciseTimer);
    connect(m_toolDurationTimer, &QTimer::timeout, this, &QAgentPanelWidget::updateToolDuration);

    connect(&ui::themes::ThemeManager::instance(), &ui::themes::ThemeManager::themeChanged,
            this, [this, updateActionButtonStyle] {
                updateActionButtonStyle();
                rebuildTranscript();
            });
}

void QAgentPanelWidget::setDetached(bool detached) {
    m_detached = detached;
    m_showSessionButton->setVisible(detached);
    const auto action = detached ? tr("Attach Agent Panel") : tr("Detach Agent Panel");
    m_detachButton->setAccessibleName(action);
    m_detachButton->setToolTip(action);
    m_detachButton->setIcon(style()->standardIcon(detached ? QStyle::SP_TitleBarNormalButton
                                                         : QStyle::SP_TitleBarMaxButton));
}

void QAgentPanelWidget::focusPanel() {
    QWidget *target = m_inputField->isEnabled()
        ? static_cast<QWidget *>(m_inputField) : m_stopButton;
    target->setFocus();
}

// ---------------------------------------------------------------------------
// Event filter — Enter sends, Shift+Enter inserts newline
// ---------------------------------------------------------------------------

bool QAgentPanelWidget::eventFilter(QObject *obj, QEvent *event) {
    if (m_chatHistory && obj == m_chatHistory->viewport() && event->type() == QEvent::Resize) {
        const auto *resize = static_cast<QResizeEvent *>(event);
        if (resize->oldSize().width() != resize->size().width())
            scheduleCompactTitleLayout();
    }

    if (obj == m_chatHistory &&
        (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)) {
        auto *key = static_cast<QKeyEvent *>(event);
        const bool copy = key->matches(QKeySequence::Copy);
        const bool selectAll = key->matches(QKeySequence::SelectAll);
        if (copy || selectAll) {
            key->accept();
            if (event->type() == QEvent::KeyPress) {
                if (selectAll) {
                    m_chatHistory->selectAll();
                } else if (const auto cursor = m_chatHistory->textCursor(); cursor.hasSelection()) {
                    QApplication::clipboard()->setText(QTextDocumentFragment(cursor).toPlainText());
                }
            }
            return true;
        }
    }

    if (obj == m_inputField && m_inputField->isEnabled() && event->type() == QEvent::KeyPress) {
        auto *ke = static_cast<QKeyEvent *>(event);
        if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter)
            && !(ke->modifiers() & Qt::ShiftModifier)) {
            submitMessage();
            return true;
        }
        if ((ke->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier &&
            (ke->key() == Qt::Key_Up || ke->key() == Qt::Key_Down)) {
            const bool previous = ke->key() == Qt::Key_Up;
            auto cursor = m_inputField->textCursor();
            if (!cursor.movePosition(previous ? QTextCursor::Up : QTextCursor::Down)) {
                const auto count = m_inputHistory.size();
                if (previous && m_inputHistoryIndex > 0) {
                    if (m_inputHistoryIndex == count)
                        m_inputDraft = m_inputField->toPlainText();
                    --m_inputHistoryIndex;
                } else if (!previous && m_inputHistoryIndex < count) {
                    ++m_inputHistoryIndex;
                } else {
                    return QWidget::eventFilter(obj, event);
                }
                m_inputField->setPlainText(m_inputHistoryIndex < count
                    ? m_inputHistory.at(m_inputHistoryIndex) : m_inputDraft);
                m_inputField->moveCursor(QTextCursor::End);
                return true;
            }
        }
    }
    return QWidget::eventFilter(obj, event);
}

// ---------------------------------------------------------------------------
// Submit
// ---------------------------------------------------------------------------

void QAgentPanelWidget::submitMessage() {
    if (!m_inputField->isEnabled()) return;

    QString text = m_inputField->toPlainText().trimmed();
    if (text.isEmpty()) return;

    if (approvalPending()) {
        m_inputField->clear();
        finishApproval(false, text);
        return;
    }

    if (m_inputHistory.isEmpty() || m_inputHistory.constLast() != text)
        m_inputHistory.append(text);
    m_inputHistoryIndex = m_inputHistory.size();
    m_inputDraft.clear();

    appendUserMessage(text);
    m_inputField->clear();
    emit messageSubmitted(text);

    auto *oauth = m_provider ? qobject_cast<agent::OAuthAuth *>(m_provider->authMethod()) : nullptr;
    const bool ready = m_provider && m_provider->isConfigured();
    if (!ready && !(oauth && oauth->canRefresh())) {
        appendError(oauth
            ? "Sign in again in Settings → AI → Provider to use this OAuth provider."
            : "Set up an AI provider in Settings → AI → Provider.");
        return;
    }

    setInputEnabled(false);
    showThinkingIndicator();
    const QString systemContext = agent::AgentConfig::instance().systemPrompt()
        + agent::kUntrustedScreenInstructions + agent::kKeyboardRecoveryInstructions;
    const QString userMessage = agent::userMessageWithScreen(text, terminalScreenSnapshot());
    if (ready) {
        m_provider->sendMessage(userMessage, systemContext);
    } else {
        m_pendingAuthMessage = AuthenticatedMessage{userMessage, systemContext};
        oauth->refreshAccessToken();
    }
}

// ---------------------------------------------------------------------------
// Provider
// ---------------------------------------------------------------------------

void QAgentPanelWidget::setProvider(agent::Provider *provider) {
    if (m_provider == provider)
        return;
    if (m_provider) {
        // Pending work belongs to the provider that issued it.
        disconnect(m_provider, nullptr, this, nullptr);
        m_provider->cancel();
        m_provider->deleteLater();
        cancelToolBox(tr("Cancelled when the provider changed."));
        m_pendingToolCall.reset();
        m_cancelButton->setText(tr("Cancel"));
        m_pendingAuthMessage.reset();
        if (m_scriptRunner && m_scriptRunner->isRunning())
            m_scriptRunner->stop();
        disconnectScriptGeneration();
        if (m_scriptGenerator)
            m_scriptGenerator->cancel();
        m_toolCallBar->hide();
        removeThinkingIndicator();
        updateInputControls(true);
    }
    m_provider = provider;
    if (m_provider) {
        connect(m_provider, &agent::Provider::responseReceived, this, [this](const QString &text) {
            const auto scroll = preserveTranscriptScroll(m_chatHistory);
            removeThinkingIndicator();
            appendAssistantMessage(text);
            setInputEnabled(true);
        });
        connect(m_provider, &agent::Provider::responseError, this, [this](const QString &error) {
            const auto scroll = preserveTranscriptScroll(m_chatHistory);
            removeThinkingIndicator();
            appendError(error);
            setInputEnabled(true);
        });
        connect(m_provider, &agent::Provider::toolCallReceived, this,
                &QAgentPanelWidget::onToolCallReceived);
        connect(m_provider, &agent::Provider::streamingChunk, this,
                &QAgentPanelWidget::showStreamingChunk);
        connect(m_provider, &agent::Provider::tokenRefreshed, this, [this] {
            auto pending = std::exchange(m_pendingAuthMessage, std::nullopt);
            if (pending)
                m_provider->sendMessage(pending->text, pending->context);
        });
        connect(m_provider, &agent::Provider::authenticationFailed, this, [this](const QString &error) {
            const auto scroll = preserveTranscriptScroll(m_chatHistory);
            const bool waiting = m_pendingAuthMessage.has_value();
            if (waiting) {
                m_pendingAuthMessage.reset();
                removeThinkingIndicator();
            }
            appendError(error + " Sign in again in Settings → AI → Provider if the problem persists.");
            if (waiting)
                setInputEnabled(true);
        });
    }
}

void QAgentPanelWidget::refreshProviderSettings() {
    bool retireOAuth = false;
    if (m_provider) {
        if (auto *oauth = qobject_cast<agent::OAuthAuth *>(m_provider->authMethod())) {
            const auto &config = agent::AgentConfig::instance();
            const bool anthropic = m_provider->id() == "anthropic";
            const auto authType = anthropic ? config.anthropicAuthType() : config.openaiAuthType();
            const auto desired = anthropic ? config.anthropicOAuthConfig() : config.openaiOAuthConfig();
            retireOAuth = m_provider->id() != config.activeProviderId() ||
                authType != agent::AuthType::OAuth || !oauth->usesStoredCredentialsFor(desired);
            if (retireOAuth)
                oauth->stopRefreshing();
        }
    }
    if (retireOAuth && m_pendingAuthMessage) {
        const auto scroll = preserveTranscriptScroll(m_chatHistory);
        m_pendingAuthMessage.reset();
        removeThinkingIndicator();
        appendError("Authentication settings changed. Send the message again.");
        updateInputControls(true);
    }
    m_providerSettingsPending = true;
    if (m_inputField->isEnabled() && !m_pendingToolCall)
        applyProviderSettings();
}

void QAgentPanelWidget::applyProviderSettings() {
    if (!m_providerSettingsPending)
        return;

    m_providerSettingsPending = false;
    auto *configured = agent::createConfiguredProvider(agent::AgentConfig::instance(), this);
    if (m_provider && m_provider->id() == configured->id() &&
        m_provider->localApiFlavor() == configured->localApiFlavor() &&
        m_provider->inferenceEndpoint() == configured->inferenceEndpoint()) {
        m_provider->applySettingsFrom(*configured);
        configured->deleteLater();
        return;
    }

    const bool replacing = m_provider != nullptr;
    setProvider(configured);
    if (replacing) {
        appendTranscript(
            QStringLiteral("<i>Started a new conversation with %1.</i>")
                .arg(configured->displayName().toHtmlEscaped()));
    }
}

void QAgentPanelWidget::setDisplayWidget(Q5250ScreenWidget *display) {
    m_displayWidget = display;
}

void QAgentPanelWidget::setTerminalConnected(bool connected) {
    const bool wasConnected = std::exchange(m_terminalConnected, connected);
    if (connected)
        return;
    if (approvalPending()) {
        if (wasConnected) {
            cancelActiveWork();
            setInputEnabled(true);
        }
        return;
    }
    const QString reason = tr("The terminal session disconnected.");
    if (m_scriptRunner && m_scriptRunner->isRunning())
        m_scriptRunner->stop(reason);
    else if (m_activeToolBox && m_pendingToolCall &&
             m_activeToolBox->callId == m_pendingToolCall->call.id &&
             m_pendingToolCall->call.name == agent::kToolRunScript)
        onScriptFinished(false, reason);
}

void QAgentPanelWidget::prepareForReconnect() {
    const auto scroll = preserveTranscriptScroll(m_chatHistory);
    m_terminalConnected = false;
    m_displayWidget = nullptr;

    if (approvalPending())
        finishApproval(false, {}, false);

    std::optional<QString> pendingToolId;
    QString pendingToolName;
    if (m_pendingToolCall) {
        pendingToolId = m_pendingToolCall->call.id;
        pendingToolName = m_pendingToolCall->call.name;
    } else if (m_generationConns[0]) {
        pendingToolId = m_generationToolCallId;
        pendingToolName = agent::kToolGenerateScript;
    }

    const bool waitingForReply = !m_inputField->isEnabled();
    const QString reconnected = tr("The terminal session was reconnected before the tool finished.");
    const bool boxed = m_activeToolBox && pendingToolId && m_activeToolBox->callId == *pendingToolId;
    cancelToolBox(reconnected);
    m_pendingToolCall.reset();
    m_pendingAuthMessage.reset();
    disconnectScriptGeneration();
    if (m_scriptGenerator)
        m_scriptGenerator->cancel();
    if (m_scriptRunner) {
        m_scriptRunner->stop();
        m_scriptRunner->deleteLater();
        m_scriptRunner = nullptr;
    }
    m_toolCallBar->hide();
    removeThinkingIndicator();

    if (m_provider)
        m_provider->cancel();

    if (pendingToolId && m_provider) {
        agent::ToolResult result;
        result.toolCallId = *pendingToolId;
        result.success = false;
        result.output = reconnected;
        if (!boxed)
            appendFailedToolBox(pendingToolName, result.output);
        setInputEnabled(false);
        showThinkingIndicator();
        m_provider->sendToolResult(result);
    } else {
        if (waitingForReply)
            appendError("The pending reply was cancelled when the terminal session reconnected.");
        setInputEnabled(true);
    }
}

static QString screenGeometry(int rows, int cols, int cursorRow, int cursorCol) {
    return QStringLiteral("Screen size: %1 rows, %2 columns (snapshot positions are 1-based)\n"
                          "Cursor: row %3, column %4\n")
        .arg(rows).arg(cols).arg(cursorRow + 1).arg(cursorCol + 1);
}

static QString printableScreenRow(QString row) {
    for (QChar &character : row) {
        if (!character.isPrint())
            character = QLatin1Char(' ');
    }
    return row;
}

static QString numberedScreenRow(int row, QString text) {
    text = printableScreenRow(std::move(text));
    while (text.endsWith(QLatin1Char(' ')))
        text.chop(1);
    return QStringLiteral("%1 | %2\n").arg(row + 1, 2, 10, QLatin1Char('0')).arg(text);
}

QString QAgentPanelWidget::terminalScreenSnapshot() const {
    if (!m_displayWidget)
        return {};
    const auto *screen = m_displayWidget->screenBuffer();
    if (!screen)
        return {};

    const auto cursor = screen->cursorPosition();
    QString state;
    switch (m_displayWidget->keyboardState()) {
    case KeyboardState::Unlocked:      state = QStringLiteral("UNLOCKED"); break;
    case KeyboardState::Locked:        state = QStringLiteral("LOCKED"); break;
    case KeyboardState::ErrorLocked:   state = QStringLiteral("ERRORLOCKED"); break;
    case KeyboardState::SystemRequest: state = QStringLiteral("SYSTEMREQUEST"); break;
    }

    QString snapshot = screenGeometry(screen->rows(), screen->cols(), cursor.y(), cursor.x());
    snapshot += QStringLiteral("Keyboard: %1\n").arg(state);
    if (m_displayWidget->keyboardState() == KeyboardState::ErrorLocked) {
        const int error = m_displayWidget->operatorErrorCode();
        if (error != 0) {
            snapshot += QStringLiteral("Operator error %1: %2.\n")
                .arg(error, 4, 10, QLatin1Char('0')).arg(m_displayWidget->operatorErrorDescription());
        }
        snapshot += QStringLiteral("Press Error Reset (ESC) to clear the operator error.\n");
    }

    snapshot += QStringLiteral("Input fields:\n");
    bool hasFields = false;
    for (const auto &field : screen->fields()) {
        if (field.protected_field)
            continue;
        snapshot += QStringLiteral("- row %1, column %2, length %3\n")
            .arg(field.startRow + 1).arg(field.startCol + 1).arg(field.length);
        hasFields = true;
    }
    if (!hasFields)
        snapshot += QStringLiteral("(none)\n");

    snapshot += QStringLiteral("Screen text (row | characters):\n");
    const auto &codePage = m_displayWidget->codePage();
    for (int row = 0; row < screen->rows(); ++row) {
        QString line;
        line.reserve(screen->cols());
        for (int col = 0; col < screen->cols(); ++col)
            line += codePage.toUnicode(screen->displayedCharacter(row, col));
        snapshot += numberedScreenRow(row, std::move(line));
    }
    return snapshot;
}

// ---------------------------------------------------------------------------
// Message rendering
// ---------------------------------------------------------------------------

void QAgentPanelWidget::appendTranscript(QString html) {
    appendTranscript([html = std::move(html)] { return html; });
}

void QAgentPanelWidget::appendTranscript(std::function<QString()> render) {
    m_transcriptEntries.append(std::move(render));
    appendHtml(m_chatHistory, m_transcriptEntries.last()());
}

void QAgentPanelWidget::scheduleCompactTitleLayout() {
    if (m_compactTitleLayoutQueued ||
        std::none_of(m_collapsibleBlocks.cbegin(), m_collapsibleBlocks.cend(),
                     [](const auto &block) { return block.compactTitle; }))
        return;

    m_compactTitleLayoutQueued = true;
    QTimer::singleShot(0, this, [this] {
        m_compactTitleLayoutQueued = false;
        const auto scroll = preserveTranscriptScroll(m_chatHistory);
        auto *doc = m_chatHistory->document();
        const QFontMetrics metrics(doc->defaultFont());
        const int iconWidth = 19 + metrics.horizontalAdvance(QStringLiteral("  "));
        for (auto it = m_collapsibleBlocks.cbegin(); it != m_collapsibleBlocks.cend(); ++it) {
            if (!it->compactTitle)
                continue;
            auto *table = findCollapsibleTable(it.key());
            if (!table)
                continue;

            const auto cell = table->cellAt(0, 0);
            const auto block = cell.firstCursorPosition().block();
            const auto anchor = QStringLiteral("agent-caption-%1").arg(it.key());
            for (auto fragment = block.begin(); !fragment.atEnd(); ++fragment) {
                if (!fragment.fragment().charFormat().anchorNames().contains(anchor))
                    continue;

                const int width = qFloor(doc->documentLayout()->blockBoundingRect(block).width());
                const auto caption = metrics.elidedText(it->title, Qt::ElideRight, qMax(0, width - iconWidth));
                auto cursor = cell.lastCursorPosition();
                cursor.setPosition(fragment.fragment().position() + 1, QTextCursor::KeepAnchor);
                if (cursor.selectedText() != caption) {
                    QTextCharFormat format;
                    format.setForeground(m_chatHistory->palette().color(QPalette::Text));
                    cursor.insertText(caption, format);
                }
                break;
            }
        }
    });
}

void QAgentPanelWidget::rebuildTranscript() {
    if (m_transcriptEntries.isEmpty())
        return;

    const auto scroll = preserveTranscriptScroll(m_chatHistory);
    const int anchor = m_chatHistory->textCursor().anchor();
    const int position = m_chatHistory->textCursor().position();
    const bool thinking = m_thinkingBlock.isValid();
    const QString streamedText = std::exchange(m_streamedText, {});
    m_thinkingBlock = {};
    m_chatHistory->clear();
    for (const auto &render : std::as_const(m_transcriptEntries))
        appendHtml(m_chatHistory, render());
    if (!streamedText.isEmpty())
        showStreamingChunk(streamedText);
    else if (thinking)
        showThinkingIndicator();

    QTextCursor cursor(m_chatHistory->document());
    const int last = m_chatHistory->document()->characterCount() - 1;
    cursor.setPosition(qMin(anchor, last));
    cursor.setPosition(qMin(position, last), QTextCursor::KeepAnchor);
    m_chatHistory->setTextCursor(cursor);
    updateOrderedListMargins();
}

void QAgentPanelWidget::appendUserMessage(const QString &text) {
    appendTranscript([text] {
        auto &tm = ui::themes::ThemeManager::instance();
        QString bgColor   = tm.color("agent.user.background", "#2a2d3a");
        QString textColor = tm.color("agent.user.text", "#e0e0e0");

        QString normalized = text;
        normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
        const QString escaped = normalized.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br/>"));

        // Right-aligned outer table, inner message cell is 80% width
        QString html = QStringLiteral(
            "<table width='100%' cellpadding='0' cellspacing='0'>"
            "<tr><td width='17%'></td>"
            "<td width='83%'>"
            "<table width='100%' cellpadding='8' cellspacing='0'>"
            "<tr><td style='background-color:%1; color:%2;'>"
            "<span style='white-space:pre-wrap;'>%3</span>"
            "</td></tr></table>"
            "</td></tr></table>")
            .arg(bgColor, textColor, escaped);

        return html;
    });
}

void QAgentPanelWidget::appendAssistantMessage(const QString &text) {
    appendTranscript([this, text, copyLinks = QStringList{}]() mutable {
        auto &theme = ui::themes::ThemeManager::instance();
        const agent::MarkdownColors colors{
            theme.color("agent.code.background", "#1a1a2e"),
            theme.color("agent.code.text", "#d4d4d4"),
            theme.color("agent.accent", palette().color(QPalette::Link).name()),
            theme.color("agent.border", palette().color(QPalette::Mid).name()),
            m_chatHistory->palette().color(QPalette::Base).name(),
        };
        QTextImageFormat icon;
        icon.setName(transcriptIconResource("copy", colors.link).toString());
        icon.setWidth(16);
        icon.setHeight(16);
        icon.setProperty(QTextFormat::ImageTitle, tr("Copy code"));
        icon.setProperty(QTextFormat::ImageAltText, tr("Copy code"));
        qsizetype nextCopy = 0;
        const QString body = agent::markdownToHtml(text, colors, [&](const QString &code) {
            if (nextCopy == copyLinks.size())
                copyLinks.append(registerCopyLink(code));
            return copyLinks.at(nextCopy++);
        }, icon);
        return QStringLiteral("<div style='text-align:justify;'>%1</div>").arg(body);
    });
    updateOrderedListMargins();
}

void QAgentPanelWidget::updateOrderedListMargins() {
    auto *document = m_chatHistory->document();
    QHash<QTextList *, qreal> margins;
    for (QTextBlock block = document->begin(); block.isValid(); block = block.next()) {
        auto *list = block.textList();
        if (!list || list->format().style() > QTextListFormat::ListDecimal)
            continue;
        const QFont font = block.charFormat().font().resolve(document->defaultFont());
        const QFontMetricsF metrics(font);
        const qreal markerWidth = metrics.horizontalAdvance(list->itemText(block) + QLatin1Char(' '));
        const qreal room = document->documentMargin() + document->indentWidth() * list->format().indent();
        auto &margin = margins[list];
        margin = qMax(margin, qreal(qCeil(markerWidth - room)));
    }

    const auto scroll = preserveTranscriptScroll(m_chatHistory);
    for (auto it = margins.cbegin(); it != margins.cend(); ++it) {
        auto *list = it.key();
        for (int i = 0; i < list->count(); ++i) {
            const auto block = list->item(i);
            auto format = block.blockFormat();
            if (format.leftMargin() != it.value()) {
                format.setLeftMargin(it.value());
                QTextCursor(block).setBlockFormat(format);
            }
        }
    }
}

void QAgentPanelWidget::appendError(const QString &text) {
    appendTranscript([text] {
        auto &tm = ui::themes::ThemeManager::instance();
        QString errorColor = tm.color("agent.error.text", "#ff6b6b");

        QString html = QStringLiteral("<span style='color:%1;'><b>Error:</b> %2</span>")
                           .arg(errorColor, text.toHtmlEscaped());

        return html;
    });
}

void QAgentPanelWidget::appendStoppedMarker() {
    appendTranscript([this] {
        const auto palette = m_chatHistory->palette();
        const auto muted = themes::readableTextColor(palette.color(QPalette::Mid), palette.color(QPalette::Base)).name();
        // Qt inserts an empty paragraph before each rule when appending HTML.
        const auto rule = QStringLiteral(
            "<td valign='middle' style='line-height:0px; -qt-line-height-type:fixed;'>"
            "<hr width='100%' style='background-color:%1;'/></td>").arg(muted);
        // Leave subpixel room for Qt to round the two equally wide rule cells.
        return QStringLiteral(
            "<table width='99.9%' cellspacing='0' cellpadding='0'>"
            "<tr>%1<td width='1' align='center' valign='middle' style='white-space:nowrap;'>"
            "<span style='color:%2; font-size:small;'>&nbsp;%3&nbsp;</span></td>"
            "%1</tr></table>")
            .arg(rule, muted, tr("Stopped").toHtmlEscaped());
    });
}

void QAgentPanelWidget::setToolBoxContent(const QString &content, const QString &details, bool collapsed) {
    if (!m_activeToolBox)
        return;
    auto &block = m_collapsibleBlocks[m_activeToolBox->blockId];
    block.content = content;
    block.details = details;
    block.copyUrl = content.isEmpty() ? QString() : registerCopyLink(content);
    block.collapsed = collapsed;
    replaceCollapsibleBlock(m_activeToolBox->blockId);
}

bool QAgentPanelWidget::finishToolBox(const QString &toolCallId, bool success, const QString &outcome,
                                     const QString &resultText) {
    if (!m_activeToolBox || m_activeToolBox->callId != toolCallId)
        return false;
    const auto active = std::exchange(m_activeToolBox, std::nullopt);
    m_toolDurationTimer->stop();
    auto block = m_collapsibleBlocks.find(active->blockId);
    if (block != m_collapsibleBlocks.end()) {
        if (block->runTimer.isValid()) {
            block->durationSeconds = block->runTimer.elapsed() / 1000;
            block->runTimer.invalidate();
        }
        if (success && block->showResult) {
            block->content = resultText.isEmpty() ? tr("(empty result)") : resultText;
            if (!resultText.isEmpty())
                block->copyUrl = registerCopyLink(resultText);
        }
        block->outcome = outcome;
        block->state = success ? ToolBoxState::Succeeded : ToolBoxState::Failed;
        block->collapsed = true;
        const auto scroll = preserveTranscriptScroll(m_chatHistory);
        replaceCollapsibleBlock(active->blockId);
    }
    return true;
}

void QAgentPanelWidget::cancelToolBox(const QString &reason) {
    if (m_activeToolBox) {
        const QString toolCallId = m_activeToolBox->callId;
        finishToolBox(toolCallId, false, reason);
    }
}

QString QAgentPanelWidget::toolDisplayName(const QString &toolName) {
    static const std::pair<QString, const char *> labels[] = {
        {agent::kToolFindText, QT_TR_NOOP("Find text")},
        {agent::kToolGenerateScript, QT_TR_NOOP("Generate script")},
        {agent::kToolGetCursorPosition, QT_TR_NOOP("Get cursor position")},
        {agent::kToolGetFieldAt, QT_TR_NOOP("Get field")},
        {agent::kToolGetScreenSize, QT_TR_NOOP("Get screen size")},
        {agent::kToolListFiles, QT_TR_NOOP("List folder")},
        {agent::kToolListScreenHistory, QT_TR_NOOP("List screen history")},
        {agent::kToolMoveCursor, QT_TR_NOOP("Move cursor")},
        {agent::kToolReadFile, QT_TR_NOOP("Read file")},
        {agent::kToolReadLine, QT_TR_NOOP("Read line")},
        {agent::kToolReadRegion, QT_TR_NOOP("Read region")},
        {agent::kToolReadScreen, QT_TR_NOOP("Read screen")},
        {agent::kToolReadScreenHistory, QT_TR_NOOP("Read screen history")},
        {agent::kToolRequestApproval, QT_TR_NOOP("Request approval")},
        {agent::kToolRunScript, QT_TR_NOOP("Run 5250script")},
        {agent::kToolSendKeys, QT_TR_NOOP("Send keys")},
        {agent::kToolSetCursorPosition, QT_TR_NOOP("Set cursor position")},
        {agent::kToolTypeText, QT_TR_NOOP("Type text")},
        {agent::kToolWaitForText, QT_TR_NOOP("Wait for text")},
        {agent::kToolWriteFile, QT_TR_NOOP("Write file")},
    };
    for (const auto &[name, label] : labels) {
        if (name == toolName)
            return tr(label);
    }
    return tr("Unknown tool");
}

std::optional<QString> QAgentPanelWidget::screenToolCaption(const agent::ToolCall &call) {
    if (call.name == agent::kToolReadScreen || call.name == agent::kToolGetScreenSize ||
        call.name == agent::kToolGetCursorPosition) {
        return QString();
    }

    if (call.name != agent::kToolReadLine && call.name != agent::kToolGetFieldAt &&
        call.name != agent::kToolReadRegion && call.name != agent::kToolReadScreenHistory &&
        call.name != agent::kToolListScreenHistory) {
        return std::nullopt;
    }

    const auto args = QJsonDocument::fromJson(call.arguments.toUtf8()).object();
    if (call.name == agent::kToolReadScreenHistory) {
        const int index = args.value("index").toInt(-1);
        return index >= 0 ? tr("entry %1").arg(index) : QString();
    }
    if (call.name == agent::kToolListScreenHistory) {
        const auto search = args.value("search").toString().simplified();
        const qint64 limit = args.value("limit").toInteger();
        if (!search.isEmpty() && limit > 0)
            return tr("search “%1”, limit %2").arg(search, QString::number(limit));
        if (!search.isEmpty())
            return tr("search “%1”").arg(search);
        return limit > 0 ? tr("limit %1").arg(limit) : QString();
    }

    const int row = args.value("row").toInt(-1);
    if (call.name == agent::kToolReadLine)
        return row >= 0 ? tr("row %1").arg(row) : QString();

    const int col = args.value("col").toInt(-1);
    if (row < 0 || col < 0)
        return QString();
    if (call.name == agent::kToolGetFieldAt)
        return tr("row %1, col %2").arg(row).arg(col);

    const int rows = args.value("numRows").toInt();
    const int cols = args.value("numCols").toInt();
    if (rows <= 0 || cols <= 0)
        return QString();
    return tr("rows %1–%2, cols %3–%4")
        .arg(row).arg(qint64(row) + rows - 1).arg(col).arg(qint64(col) + cols - 1);
}

void QAgentPanelWidget::appendFailedToolBox(const QString &toolName, const QString &error) {
    CollapsibleBlock box;
    box.title = toolDisplayName(toolName);
    box.header = {QStringLiteral("error"), tr("Tool call failed"), {}};
    box.state = ToolBoxState::Failed;
    box.outcome = error;
    appendCollapsibleBlock(std::move(box));
}

QUrl QAgentPanelWidget::transcriptIconResource(const QString &name, const QString &color) const {
    const QString fileName = QStringLiteral(":/icons/agent-%1.svg").arg(name);
    const QUrl resource(QStringLiteral("agent-icon:/%1.svg?color=%2")
                        .arg(name, QColor(color).name().mid(1)));
    auto *doc = m_chatHistory->document();
    if (!doc->resource(QTextDocument::ImageResource, resource).isValid()) {
        QFile file(fileName);
        if (!file.open(QIODevice::ReadOnly))
            return {};
        QByteArray svg = file.readAll();
        svg.replace("currentColor", QColor(color).name().toLatin1());
        QSvgRenderer renderer(svg);
        QImage image(32, 32, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        renderer.render(&painter);
        painter.end();
        doc->addResource(QTextDocument::ImageResource, resource, image);
    }
    return resource;
}

QString QAgentPanelWidget::transcriptIcon(const QString &name, const QString &color,
                                          const QString &description) const {
    const auto resource = transcriptIconResource(name, color);
    if (resource.isEmpty())
        return description.toHtmlEscaped();
    return QStringLiteral("<img src='%1' width='16' height='16' style='vertical-align:middle;' alt='%2' title='%2'/>")
        .arg(resource.toString().toHtmlEscaped(), description.toHtmlEscaped());
}

// ---------------------------------------------------------------------------
// Collapsible blocks
// ---------------------------------------------------------------------------

QString QAgentPanelWidget::toolDurationText(qint64 seconds) {
    return seconds < 60 ? tr("%1 s").arg(seconds)
                        : tr("%1 min %2 s").arg(seconds / 60).arg(seconds % 60);
}

void QAgentPanelWidget::updateToolDuration() {
    if (!m_activeToolBox)
        return;
    const auto block = m_collapsibleBlocks.constFind(m_activeToolBox->blockId);
    if (block == m_collapsibleBlocks.cend() || !block->runTimer.isValid())
        return;
    auto *table = findCollapsibleTable(m_activeToolBox->blockId);
    if (!table)
        return;

    // Edit just the counter to preserve the rest of the table and its links.
    const auto cell = table->cellAt(0, 1);
    auto cursor = cell.lastCursorPosition();
    const auto format = cursor.charFormat();
    cursor.setPosition(cell.firstCursorPosition().position(), QTextCursor::KeepAnchor);
    // Qt's HTML importer turns spaces in <nobr> into non-breaking spaces.
    const auto text = toolDurationText(block->runTimer.elapsed() / 1000)
                          .replace(QLatin1Char(' '), QChar::Nbsp);
    if (cursor.selectedText() == text)
        return;
    const auto scroll = preserveTranscriptScroll(m_chatHistory);
    cursor.insertText(text, format);
}

QString QAgentPanelWidget::buildCollapsibleHtml(int blockId) const {
    auto it = m_collapsibleBlocks.find(blockId);
    if (it == m_collapsibleBlocks.end()) return {};

    auto &tm = ui::themes::ThemeManager::instance();
    QString codeBg   = tm.color("agent.code.background", "#1a1a2e");
    QString codeText = tm.color("agent.code.text", "#d4d4d4");
    QString labelClr = tm.color("agent.assistant.label", "#50c878");

    const auto &block = it.value();
    const bool approval = !block.approvalSummary.isEmpty();
    if (!block.header.icon.isEmpty() || approval) {
        const QString transcriptText = m_chatHistory->palette().color(QPalette::Text).name();
        const bool dark = QColor(codeBg).lightness() < 128;
        QString bar;
        switch (block.state) {
        case ToolBoxState::Pending:
            bar = tm.color("agent.tool.pending", dark ? "#8b949e" : "#626a73");
            break;
        case ToolBoxState::Running:
            bar = tm.color("agent.tool.running", dark ? "#f0a04b" : "#a94e03");
            break;
        case ToolBoxState::Succeeded:
            bar = tm.color("agent.tool.success", dark ? "#50c878" : "#2e7d32");
            break;
        case ToolBoxState::Failed:
            bar = tm.color("agent.tool.failed", dark ? "#ff6b6b" : "#c62828");
            break;
        }
        const auto toggle = block.collapsed
            ? transcriptIcon("expand", transcriptText, block.highlightScript ? tr("Expand script") : tr("Expand tool details"))
            : transcriptIcon("collapse", transcriptText, block.highlightScript ? tr("Collapse script") : tr("Collapse tool details"));
        const bool expandable = !approval && (!block.content.isEmpty() || !block.details.isEmpty());
        const bool pendingFilePreview = block.state == ToolBoxState::Pending
            && !block.details.isEmpty() && !block.content.isEmpty();
        QString headerControls;
        int controlsWidth = 0;
        int columns = 1;
        QString detail;
        if (block.runTimer.isValid()) {
            detail = toolDurationText(block.runTimer.elapsed() / 1000);
        } else if (block.durationSeconds) {
            detail = toolDurationText(*block.durationSeconds);
        } else if (expandable && block.collapsed && !block.showResult) {
            QString normalized = pendingFilePreview ? QString() : block.details;
            if (!block.content.isEmpty()) {
                if (!normalized.isEmpty())
                    normalized += QLatin1Char('\n');
                normalized += block.content;
            }
            normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
            normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
            const auto lines = normalized.count(QLatin1Char('\n')) +
                (normalized.endsWith(QLatin1Char('\n')) ? 0 : 1);
            detail = lines == 1 ? tr("... 1 more line") : tr("... %1 more lines").arg(lines);
        }
        if (!detail.isEmpty()) {
            const QColor background(codeBg), foreground(codeText);
            const QColor muted = QColor::fromRgbF(
                (background.redF() + foreground.redF()) / 2,
                (background.greenF() + foreground.greenF()) / 2,
                (background.blueF() + foreground.blueF()) / 2);
            // Keep the title as the only flexible column. Qt can still
            // split the duration at non-breaking spaces unless the cell forbids wrapping.
            const auto noWrap = block.runTimer.isValid() || block.durationSeconds.has_value()
                ? QStringLiteral(" style='white-space:nowrap;'") : QString();
            headerControls = QStringLiteral(
                "<td width='1' align='right' valign='middle'%1><nobr><span style='color:%2; font-size:11px;'>%3</span></nobr></td>")
                .arg(noWrap, themes::readableTextColor(muted, background).name(), detail.toHtmlEscaped());
            QFont detailFont(m_chatHistory->document()->defaultFont());
            detailFont.setPixelSize(11);
            const auto reserved = block.runTimer.isValid() ? toolDurationText(5999) : detail;
            const QFontMetrics metrics(detailFont);
            controlsWidth += qMax(metrics.horizontalAdvance(detail), metrics.horizontalAdvance(reserved)) + 12;
            ++columns;
        }
        if (expandable) {
            if (!block.collapsed && !block.copyUrl.isEmpty()) {
                const auto copyLabel = block.highlightScript ? tr("Copy script")
                    : block.showResult ? tr("Copy tool output") : tr("Copy file content");
                headerControls += QStringLiteral("<td width='28' align='right' valign='middle'><a href='%1'>%2</a></td>")
                    .arg(block.copyUrl, transcriptIcon("copy", transcriptText, copyLabel));
                controlsWidth += 28;
                ++columns;
            }
            headerControls += QStringLiteral("<td width='28' align='right' valign='middle'><a href='toggle:%1'>%2</a></td>")
                .arg(QString::number(blockId), toggle);
            controlsWidth += 28;
            ++columns;
        }
        QString caption = block.title;
        if (block.compactTitle) {
            const auto *document = m_chatHistory->document();
            const QFontMetrics metrics(document->defaultFont());
            const int viewportWidth = isVisible() ? m_chatHistory->viewport()->width() : width();
            // The title cell reserves space for its padding, state bar, and action icon.
            const int titleWidth = viewportWidth - qCeil(2 * document->documentMargin())
                - controlsWidth - 36 - metrics.horizontalAdvance(QStringLiteral("  "));
            caption = metrics.elidedText(caption, Qt::ElideRight, qMax(0, titleWidth));
        }
        QString title = caption.isEmpty() ? QString()
            : QStringLiteral("<span style='white-space:pre-wrap;'>%1</span>").arg(caption.toHtmlEscaped());
        if (!block.header.chips.isEmpty())
            title = toolChipsHtml(block.header.chips, QColor(codeBg), QColor(codeText));
        if (block.compactTitle)
            title.prepend(QStringLiteral("<a name='agent-caption-%1'>&#8203;</a>").arg(blockId));
        if (!block.header.icon.isEmpty()) {
            const auto icon = transcriptIcon(block.header.icon, transcriptText, block.header.label);
            title = title.isEmpty() ? icon : icon + QStringLiteral("&nbsp; ") + title;
        }
        // Qt attaches named anchors to text fragments, including in an icon-only header.
        const QString header = QStringLiteral(
            "<table width='100%' cellpadding='6' cellspacing='0' bgcolor='%1'>"
            "<tr><td style='border-left:3px solid %2; color:%4;'>"
            "<a name='agent-block-%3'>&#8203;</a>%5</td>%6</tr>")
            .arg(codeBg, bar, QString::number(blockId), transcriptText, title, headerControls);
        const QString row = QStringLiteral("<tr><td colspan='%1' style='border-left:3px solid %2;'>%3</td></tr>");
        const bool showDetails = !block.collapsed || pendingFilePreview;
        const QString details = approval ? block.approvalSummary : showDetails ? block.details : QString();
        const QString summary = details.isEmpty() ? QString()
            : row.arg(QString::number(columns), bar,
                      QStringLiteral("<span style='white-space:pre-wrap;'>%1</span>")
                          .arg(details.toHtmlEscaped().replace('\n', QStringLiteral("<br/>"))));
        QString body;
        if ((approval || !block.collapsed) && !block.content.isEmpty()) {
            QString content;
            if (block.highlightScript) {
                const auto background = agent::transcriptCodeBackground(QColor(codeBg));
                const QColor border(tm.color("agent.border", m_chatHistory->palette().color(QPalette::Mid).name()));
                content = agent::transcriptCodeArea(
                    ScriptSyntaxHighlighter::scriptHtmlLines(block.content, background),
                    background, QColor(transcriptText), border);
            } else {
                QString normalized = block.content;
                normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
                normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
                content = QStringLiteral("<span style='color:%1; font-family:monospace; font-size:12px; "
                                         "white-space:pre-wrap;'>%2</span>")
                              .arg(transcriptText, normalized.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br/>")));
            }
            body = row.arg(QString::number(columns), bar, content);
        }
        const QString outcome = block.outcome.isEmpty() ? QString() :
            row.arg(QString::number(columns), bar,
                    QStringLiteral("<span style='color:%1;'>%2</span>")
                        .arg(block.state == ToolBoxState::Failed
                                 ? tm.color("agent.error.text", "#ff6b6b") : transcriptText,
                             block.outcome.toHtmlEscaped().replace('\n', QStringLiteral("<br/>"))));
        return header + summary + body + outcome + QStringLiteral("</table>");
    }

    const QString fullHtml = block.content.toHtmlEscaped().replace('\n', QStringLiteral("<br/>"));
    const QString content = block.collapsed
        ? collapsedBlockPreviewHtml(fullHtml, codeBg, codeText, labelClr, blockId)
        : fullHtml;
    const QString arrow = block.collapsed ? QStringLiteral("\u25b6") : QStringLiteral("\u25bc");
    return QStringLiteral(
        "<table width='100%' cellpadding='6' cellspacing='0'>"
        "<tr><td style='background-color:%1; border-left: 3px solid %2;'>"
        "<a name='agent-block-%3' href='toggle:%3' style='color:%2; text-decoration:none;'>"
        "%4 %5</a> &nbsp; <a href='%8' style='color:%2;'>Copy</a><br/>"
        "<span style='color:%6; font-family:monospace; font-size:12px; white-space:pre-wrap;'>%7</span>"
        "</td></tr></table>")
        .arg(codeBg, labelClr, QString::number(blockId), arrow,
             block.title.toHtmlEscaped(), codeText, content, block.copyUrl);
}

QString QAgentPanelWidget::registerCopyLink(const QString &text) {
    const QString id = QUuid::createUuid().toString(QUuid::Id128);
    m_copyableContent.insert(id, text);
    return QStringLiteral("agent-copy:") + id;
}

int QAgentPanelWidget::appendCollapsibleBlock(CollapsibleBlock block) {
    const int blockId = m_nextBlockId++;
    if (!block.content.isEmpty() && block.approvalSummary.isEmpty())
        block.copyUrl = registerCopyLink(block.content);
    m_collapsibleBlocks.insert(blockId, block);

    appendTranscript([this, blockId] { return buildCollapsibleHtml(blockId); });
    return blockId;
}

QTextTable *QAgentPanelWidget::findCollapsibleTable(int blockId) const {
    const auto *doc = m_chatHistory->document();
    const QString anchorName = QStringLiteral("agent-block-%1").arg(blockId);

    // In particular, a running tool box is usually near the end of the document.
    for (auto block = doc->lastBlock(); block.isValid(); block = block.previous()) {
        for (auto fragment = block.begin(); !fragment.atEnd(); ++fragment) {
            const auto format = fragment.fragment().charFormat();
            if (format.anchorNames().contains(anchorName)) {
                if (auto *table = QTextCursor(block).currentTable())
                    return table;
            }
        }
    }
    return nullptr;
}

void QAgentPanelWidget::replaceCollapsibleBlock(int blockId) {
    auto *table = findCollapsibleTable(blockId);
    if (!table)
        return;

    const auto start = table->firstCursorPosition();
    const auto end = table->lastCursorPosition();
    QTextCursor cursor(start);
    // Include the table frame itself in the selection.
    cursor.setPosition(start.position() - 1);
    const auto precedingFormat = cursor.blockFormat();
    cursor.setPosition(end.position() + 1, QTextCursor::KeepAnchor);
    cursor.removeSelectedText();
    // Removing the table also merges the preceding separator block.
    cursor.setBlockFormat(precedingFormat);
    cursor.insertHtml(buildCollapsibleHtml(blockId));
}

void QAgentPanelWidget::onAnchorClicked(const QUrl &url) {
    if (url.scheme() == QStringLiteral("agent-copy")) {
        const auto copy = m_copyableContent.constFind(url.path());
        if (copy != m_copyableContent.cend())
            QApplication::clipboard()->setText(copy.value());
        return;
    }
    if (url.scheme() == QStringLiteral("toggle")) {
        bool ok;
        int blockId = url.path().toInt(&ok);
        auto block = m_collapsibleBlocks.find(blockId);
        if (ok && block != m_collapsibleBlocks.end() && block->approvalSummary.isEmpty()
            && (!block->content.isEmpty() || !block->details.isEmpty())) {
            const auto headerY = [this, blockId] {
                if (auto *table = findCollapsibleTable(blockId))
                    return m_chatHistory->cursorRect(table->firstCursorPosition()).top();
                return 0;
            };
            const int before = headerY();
            block->collapsed = !block->collapsed;
            replaceCollapsibleBlock(blockId);
            auto *scrollBar = m_chatHistory->verticalScrollBar();
            scrollBar->setValue(scrollBar->value() + headerY() - before);
        }
        return;
    }
    // For external links, open in browser
    if (url.scheme() == QStringLiteral("http") || url.scheme() == QStringLiteral("https"))
        QDesktopServices::openUrl(url);
}

// ---------------------------------------------------------------------------
// Tool call handling
// ---------------------------------------------------------------------------

static QString displayedFilePath(QString path) {
    return path.replace('\r', QStringLiteral("\\r")).replace('\n', QStringLiteral("\\n"))
               .replace('\t', QStringLiteral("\\t"));
}

static QString metadataScriptName(const QString &script) {
    return core::scripting::ScriptCompiler::extractMetadata(script).name().simplified();
}

void QAgentPanelWidget::onToolCallReceived(const agent::ToolCall &call) {
    const auto scroll = preserveTranscriptScroll(m_chatHistory);
    removeThinkingIndicator();

    // Display any text the LLM emitted alongside the tool call
    if (!call.textBefore.isEmpty()) {
        appendAssistantMessage(call.textBefore);
    }

    CollapsibleBlock box;
    box.highlightScript = true;
    if (const auto caption = screenToolCaption(call)) {
        box.highlightScript = false;
        box.header = {QStringLiteral("screen"), toolDisplayName(call.name), {}};
        box.title = *caption;
        box.compactTitle = !box.title.isEmpty();
        box.showResult = true;
    } else if (call.name == agent::kToolRunScript) {
        box.header = {QStringLiteral("script"), tr("Executing 5250script"), {}};
        box.compactTitle = true;
        box.title = call.scriptName().simplified();
        if (box.title.isEmpty())
            box.title = metadataScriptName(call.scriptText());
        if (box.title.isEmpty())
            box.title = tr("5250script");
    } else if (call.name == agent::kToolGenerateScript) {
        box.header = {QStringLiteral("generate"), tr("Generating script"), {}};
        box.compactTitle = true;
        box.title = call.scriptName().simplified();
        if (box.title.isEmpty()) {
            box.title = tr("Generated script");
            box.nameFromGeneratedScript = true;
        }
    } else if (call.name == agent::kToolSendKeys) {
        box.header = {QStringLiteral("keyboard"), tr("Sending keys"), {}};
        auto items = sendKeyItems(call.keysText());
        while (items.hasNext()) {
            const auto match = items.next();
            const auto quoted = match.captured(1);
            box.header.chips.append(quoted.isNull() ? match.captured(0) : quoted);
        }
    } else if (call.name == agent::kToolTypeText) {
        box.header = {QStringLiteral("keyboard"), tr("Typing"), {}};
        const auto text = call.typeText();
        if (!text.isEmpty())
            box.header.chips.append(text);
    } else if (call.name == agent::kToolSetCursorPosition) {
        box.header = {QStringLiteral("mouse"), tr("Moving cursor to"), {}};
        box.title = tr("row=%1, col=%2").arg(call.row()).arg(call.col());
    } else if (call.name == agent::kToolMoveCursor || call.name == agent::kToolWaitForText) {
        const auto args = QJsonDocument::fromJson(call.arguments.toUtf8()).object();
        if (call.name == agent::kToolMoveCursor) {
            box.header = {QStringLiteral("mouse"), tr("Moving cursor"), {}};
            box.title = tr("rows=%1, cols=%2").arg(args.value("rows").toInt()).arg(args.value("cols").toInt());
        } else {
            box.header = {QStringLiteral("wait"), tr("Waiting for text"), {}};
            const auto timeout = args.value("timeout");
            const int milliseconds = timeout.isUndefined() ? 30000 : timeout.toInt();
            box.title = tr("\"%1\" (timeout: %2ms)")
                .arg(args.value("text").toString(), QString::number(milliseconds));
        }
    }
    if (call.name == agent::kToolReadFile || call.name == agent::kToolListFiles || call.name == agent::kToolWriteFile) {
        box.highlightScript = false;
        const QString path = call.filePath();
        if (!path.isEmpty())
            box.title = displayedFilePath(QFileInfo(path).absoluteFilePath());
        if (call.name == agent::kToolReadFile)
            box.header = {QStringLiteral("file-read"), tr("Read file"), {}};
        else if (call.name == agent::kToolWriteFile)
            box.header = {QStringLiteral("file-write"), tr("Write file"), {}};
        else {
            box.header = {QStringLiteral("file-list"), tr("List folder"), {}};
            if (path.isEmpty())
                box.title = displayedFilePath(QDir::currentPath());
        }
    }
    if (!box.header.icon.isEmpty()) {
        cancelToolBox(tr("Interrupted by a new tool call."));
        m_activeToolBox = ActiveToolBox{call.id, appendCollapsibleBlock(std::move(box))};
    }

    const auto &tools = agent::providerToolDefinitions();
    const bool advertised = std::any_of(tools.cbegin(), tools.cend(), [&call](const auto &tool) {
        return tool.name == call.name;
    });
    if (!advertised || !agent::AgentConfig::instance().toolConfig(call.name).enabled) {
        sendToolResult({call.id, false, QStringLiteral("This tool is unavailable in the Agent panel.")}, call.name);
        return;
    }

    if (call.name == agent::kToolRequestApproval) {
        onRequestApprovalToolCall(call);
        return;
    }

    if (call.name == agent::kToolGenerateScript) {
        onGenerateScriptToolCall(call);
        return;
    }

    if (call.name == agent::kToolReadFile) {
        onReadFileToolCall(call);
        return;
    }

    if (call.name == agent::kToolWriteFile) {
        onWriteFileToolCall(call);
        return;
    }

    if (call.name == agent::kToolReadScreen) {
        onReadScreenToolCall(call);
        return;
    }

    if (call.name == agent::kToolListScreenHistory) {
        onListScreenHistoryToolCall(call);
        return;
    }

    if (call.name == agent::kToolReadScreenHistory) {
        onReadScreenHistoryToolCall(call);
        return;
    }

    if (call.name == agent::kToolListFiles) {
        onListFilesToolCall(call);
        return;
    }

    if (call.name == agent::kToolSendKeys) {
        onSendKeysToolCall(call);
        return;
    }

    if (call.name == agent::kToolTypeText) {
        onTypeTextToolCall(call);
        return;
    }

    if (call.name == agent::kToolSetCursorPosition) {
        onSetCursorPositionToolCall(call);
        return;
    }

    if (call.name == agent::kToolMoveCursor) {
        onMoveCursorToolCall(call);
        return;
    }

    if (call.name == agent::kToolWaitForText) {
        onWaitForTextToolCall(call);
        return;
    }

    if (call.name == agent::kToolGetScreenSize) {
        onGetScreenSizeToolCall(call);
        return;
    }

    if (call.name == agent::kToolFindText) {
        onFindTextToolCall(call);
        return;
    }

    if (call.name == agent::kToolReadLine) {
        onReadLineToolCall(call);
        return;
    }

    if (call.name == agent::kToolReadRegion) {
        onReadRegionToolCall(call);
        return;
    }

    if (call.name == agent::kToolGetCursorPosition) {
        onGetCursorPositionToolCall(call);
        return;
    }

    if (call.name == agent::kToolGetFieldAt) {
        onGetFieldAtToolCall(call);
        return;
    }

    if (call.name == agent::kToolRunScript) {
        onRunScriptToolCall(call);
        return;
    }
    sendToolResult({call.id, false, QStringLiteral("This tool has no Agent panel handler.")}, call.name);
}

bool QAgentPanelWidget::approvalPending() const {
    return m_pendingToolCall && m_pendingToolCall->call.name == agent::kToolRequestApproval;
}

void QAgentPanelWidget::onRequestApprovalToolCall(const agent::ToolCall &call) {
    const auto args = QJsonDocument::fromJson(call.arguments.toUtf8()).object();
    const QString summary = args.value("summary").toString().trimmed();
    if (summary.isEmpty()) {
        sendToolResult({call.id, false, QStringLiteral("Provide a non-empty approval summary.")}, call.name);
        return;
    }

    const auto buttonLabel = [&args](const QString &key, const QString &action) {
        QString label = args.value(key).toString().simplified();
        if (label.isEmpty() || label.compare(action, Qt::CaseInsensitive) == 0)
            return action;
        // Keep the actual decision visible even when the model supplies a label.
        return tr("%1 (%2)").arg(action, label.replace('&', QStringLiteral("&&")));
    };
    QString details = args.value("details").toString();
    details.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    details.replace('\r', '\n');

    m_pendingToolCall = PendingToolCall{call};
    CollapsibleBlock box;
    box.header = {QStringLiteral("approval"), tr("Approval requested"), {}};
    box.title = summary.simplified();
    box.compactTitle = true;
    box.content = details;
    box.collapsed = false;
    box.approvalSummary = summary;
    m_activeToolBox = ActiveToolBox{call.id, appendCollapsibleBlock(std::move(box))};

    QObject::disconnect(m_acceptButton, &QAbstractButton::clicked, nullptr, nullptr);
    QObject::disconnect(m_cancelButton, &QAbstractButton::clicked, nullptr, nullptr);
    connect(m_acceptButton, &QPushButton::clicked, this, [this] { finishApproval(true); });
    connect(m_cancelButton, &QPushButton::clicked, this, [this] { finishApproval(false); });
    m_acceptButton->setText(buttonLabel("approve_label", tr("Approve")));
    m_cancelButton->setText(buttonLabel("reject_label", tr("Reject")));
    m_acceptButton->setEnabled(true);
    m_cancelButton->setEnabled(true);
    m_toolCallBar->show();
    updateInputControls(false);
}

void QAgentPanelWidget::finishApproval(bool approved, const QString &comment, bool continueTurn) {
    if (!approvalPending())
        return;

    const auto pending = std::exchange(m_pendingToolCall, std::nullopt);
    m_toolCallBar->hide();
    m_cancelButton->setText(tr("Cancel"));

    QString outcome;
    QJsonObject decision{{"approved", approved}};
    if (!continueTurn) {
        outcome = tr("Cancelled.");
        decision.insert("reason", QStringLiteral("cancelled"));
    } else if (approved) {
        outcome = tr("Approved");
    } else {
        outcome = comment.isEmpty() ? tr("Rejected") : tr("Rejected: %1").arg(comment);
        if (!comment.isEmpty())
            decision.insert("comment", comment);
    }

    const auto &id = pending->call.id;
    finishToolBox(id, approved, outcome);
    const agent::ToolResult result{
        id, true, QString::fromUtf8(QJsonDocument(decision).toJson(QJsonDocument::Compact)), continueTurn};
    if (continueTurn) {
        setInputEnabled(false);
        sendToolResult(result);
    } else if (m_provider) {
        m_provider->sendToolResult(result);
    }
}

void QAgentPanelWidget::onRunScriptToolCall(const agent::ToolCall &call) {
    const QString script = call.scriptText();
    if (script.isEmpty()) {
        sendToolResult({call.id, false, QStringLiteral("No script text provided in tool call arguments.")});
        return;
    }

    setToolBoxContent(script);

    // Store pending state and show action buttons
    m_pendingToolCall = PendingToolCall{call};

    // Auto-accept if enabled in settings
    if (agent::AgentConfig::instance().autoAcceptToolCalls()) {
        onRunScriptClicked();
        return;
    }

    // Wire up buttons for script execution
    // Only the clicked() handlers: a bare disconnect() also cuts Qt's own
    // destroyed() link from the style sheet cache (see #388)
    QObject::disconnect(m_acceptButton, &QAbstractButton::clicked, nullptr, nullptr);
    QObject::disconnect(m_cancelButton, &QAbstractButton::clicked, nullptr, nullptr);
    connect(m_acceptButton, &QPushButton::clicked, this, &QAgentPanelWidget::onRunScriptClicked, Qt::SingleShotConnection);
    connect(m_cancelButton, &QPushButton::clicked, this, &QAgentPanelWidget::onCancelScriptClicked, Qt::SingleShotConnection);
    m_acceptButton->setEnabled(true);
    m_acceptButton->setText("Run Script");
    m_cancelButton->setEnabled(true);
    m_toolCallBar->setVisible(true);
}

void QAgentPanelWidget::onRunScriptClicked() {
    if (!m_pendingToolCall)
        return;
    if (!m_displayWidget || !m_terminalConnected) {
        onScriptFinished(false, "The terminal session is not connected.");
        return;
    }
    m_acceptButton->setEnabled(false);
    m_acceptButton->setText("Running...");
    QObject::disconnect(m_cancelButton, &QAbstractButton::clicked, nullptr, nullptr);
    connect(m_cancelButton, &QPushButton::clicked, this, &QAgentPanelWidget::onCancelScriptClicked,
            Qt::SingleShotConnection);
    m_cancelButton->setEnabled(true);
    m_toolCallBar->show();

    // Create script runner if needed
    if (!m_scriptRunner) {
        m_scriptRunner = new agent::AgentScriptRunner(m_displayWidget, this);
        connect(m_scriptRunner, &agent::AgentScriptRunner::finished,
                this, &QAgentPanelWidget::onScriptFinished);
    }

    if (m_activeToolBox && m_activeToolBox->callId == m_pendingToolCall->call.id) {
        const auto scroll = preserveTranscriptScroll(m_chatHistory);
        auto &block = m_collapsibleBlocks[m_activeToolBox->blockId];
        block.state = ToolBoxState::Running;
        block.runTimer.start();
        m_toolDurationTimer->start();
        replaceCollapsibleBlock(m_activeToolBox->blockId);
    }

    QString script = m_pendingToolCall->call.scriptText();
    m_scriptRunner->runScript(script);
}

void QAgentPanelWidget::onCancelScriptClicked() {
    if (!m_pendingToolCall) return;
    if (m_scriptRunner && m_scriptRunner->isRunning()) {
        m_scriptRunner->stop("Script cancelled by the user.");
        return;
    }

    const QString toolCallId = m_pendingToolCall->call.id;
    m_pendingToolCall.reset();
    m_toolCallBar->hide();
    sendToolResult({toolCallId, false, tr("User cancelled script execution.")});
}

void QAgentPanelWidget::onScriptFinished(bool success, const QString &log) {
    if (!m_pendingToolCall) return;

    const QString toolCallId = m_pendingToolCall->call.id;
    m_pendingToolCall.reset();
    m_toolCallBar->hide();
    sendToolResult({toolCallId, success, log});
}

// ---------------------------------------------------------------------------
// Script generation via subagent
// ---------------------------------------------------------------------------

void QAgentPanelWidget::onGenerateScriptToolCall(const agent::ToolCall &call) {
    QString task = call.taskText();
    if (task.isEmpty()) {
        sendToolResult({call.id, false, tr("No task description provided.")});
        return;
    }

    if (!m_scriptGenerator) {
        m_scriptGenerator = new agent::ScriptGeneratorSubagent(this);
    }

    m_scriptGenerator->configure(*m_provider);

    QString toolCallId = call.id;

    // Exactly one of the two handlers answers this tool call; whichever runs
    // disconnects both, so the other cannot answer a later generation with
    // this call's id. It disconnects before answering: the answer can start
    // the next generation, whose handlers must survive.
    disconnectScriptGeneration();
    m_generationToolCallId = toolCallId;
    m_generationConns[0] = connect(m_scriptGenerator, &agent::ScriptGeneratorSubagent::scriptGenerated,
            this, [this, toolCallId](const QString &script) {
                disconnectScriptGeneration();
                onScriptGenerated(toolCallId, script);
            });
    m_generationConns[1] = connect(m_scriptGenerator, &agent::ScriptGeneratorSubagent::generationError,
            this, [this, toolCallId](const QString &error) {
                disconnectScriptGeneration();
                onScriptGenerationError(toolCallId, error);
            });

    m_scriptGenerator->generate(task, terminalScreenSnapshot());
}

void QAgentPanelWidget::disconnectScriptGeneration() {
    m_generationToolCallId.clear();
    for (QMetaObject::Connection &c : m_generationConns) {
        QObject::disconnect(c);
        c = {};
    }
}

void QAgentPanelWidget::onScriptGenerated(const QString &toolCallId,
                                          const QString &script) {
    if (m_activeToolBox && m_activeToolBox->callId == toolCallId) {
        auto &box = m_collapsibleBlocks[m_activeToolBox->blockId];
        if (box.nameFromGeneratedScript) {
            const auto name = metadataScriptName(script);
            if (!name.isEmpty())
                box.title = name;
        }
        setToolBoxContent(script);
    }
    sendToolResult({toolCallId, true, script});
}

void QAgentPanelWidget::onScriptGenerationError(const QString &toolCallId,
                                                const QString &error) {
    sendToolResult({toolCallId, false, tr("Script generation failed: %1").arg(error)});
}

// ---------------------------------------------------------------------------
// File tool call handling
// ---------------------------------------------------------------------------

static QString resolvedFileToolPath(const QString &path, bool allowNew, QString &error) {
    if (path.isEmpty() || path.contains(QChar::Null)) {
        error = QStringLiteral("A valid file or folder path is required.");
        return {};
    }
    QFileInfo target(QFileInfo(path).absoluteFilePath());
    QString canonical = target.canonicalFilePath();
    if (!canonical.isEmpty())
        return canonical;

    QStringList suffix;
    while (!target.exists()) {
        if (target.isSymLink()) {
            error = QStringLiteral("The path contains an unresolved symbolic link.");
            return {};
        }
        if (!allowNew) {
            error = QStringLiteral("The file or folder does not exist.");
            return {};
        }
        suffix.prepend(target.fileName());
        const QString parent = target.absolutePath();
        if (parent == target.absoluteFilePath())
            break;
        target = QFileInfo(parent);
    }
    canonical = target.canonicalFilePath();
    if (canonical.isEmpty() || !target.isDir()) {
        error = QStringLiteral("The destination does not have an existing parent folder.");
        return {};
    }
    return QDir(canonical).filePath(suffix.join('/'));
}

void QAgentPanelWidget::onReadFileToolCall(const agent::ToolCall &call) {
    requestFileReadOrList(call, false);
}

void QAgentPanelWidget::requestFileReadOrList(const agent::ToolCall &call, bool directory) {
    const QString requested = directory && call.filePath().isEmpty() ? QStringLiteral(".") : call.filePath();
    QString error;
    const QString path = resolvedFileToolPath(requested, false, error);
    const QFileInfo target(path);
    if (!path.isEmpty() && !agent::AgentConfig::instance().allowsFilePath(path)) {
        error = QStringLiteral("The requested path is outside the allowed folders.");
    } else if (error.isEmpty() && (directory ? !target.isDir() : !target.isFile())) {
        error = directory ? QStringLiteral("The path must refer to a folder.")
                          : QStringLiteral("The path must refer to a regular file.");
    }
    if (!error.isEmpty()) {
        sendToolResult({call.id, false, error});
        return;
    }

    QString details = directory ? tr("Share this folder listing with the AI provider.")
                                : tr("Share the contents of this file with the AI provider.");
    if (path != QFileInfo(requested).absoluteFilePath())
        details += QLatin1Char('\n') + tr("Resolved path: %1").arg(displayedFilePath(path));
    setToolBoxContent({}, details);
    queueFileApproval(call, path, directory ? QStringLiteral("List Folder") : QStringLiteral("Read File"));
}

void QAgentPanelWidget::onWriteFileToolCall(const agent::ToolCall &call) {
    const QJsonObject arguments = QJsonDocument::fromJson(call.arguments.toUtf8()).object();
    if (!arguments.value("content").isString()) {
        sendToolResult({call.id, false, QStringLiteral("No file content provided.")});
        return;
    }
    QString error;
    const QString destination = resolvedFileToolPath(call.filePath(), true, error);
    const QFileInfo actualTarget(destination);
    if (!destination.isEmpty() && !agent::AgentConfig::instance().allowsFilePath(destination)) {
        error = QStringLiteral("The requested path is outside the allowed folders.");
    } else if (error.isEmpty() && actualTarget.exists() && !actualTarget.isFile()) {
        error = QStringLiteral("The destination must refer to a regular file.");
    }
    if (!error.isEmpty()) {
        sendToolResult({call.id, false, error});
        return;
    }

    const QString requestedPath = QFileInfo(call.filePath()).absoluteFilePath();
    const bool fileExisted = actualTarget.exists();
    QStringList details;
    details << (fileExisted
        ? QStringLiteral("Overwrite existing file (%1 bytes).").arg(actualTarget.size())
        : QStringLiteral("Create new file."));
    if (destination != requestedPath)
        details << QStringLiteral("Resolved destination: %1").arg(displayedFilePath(destination));

    QStringList missingDirectories;
    QString directory = actualTarget.absolutePath();
    while (!QDir(directory).exists()) {
        missingDirectories.prepend(directory);
        const QString parent = QFileInfo(directory).absolutePath();
        if (parent == directory)
            break;
        directory = parent;
    }
    for (const QString &missing : missingDirectories)
        details << QStringLiteral("Create directory: %1").arg(displayedFilePath(missing));

    const QString content = call.fileContent();
    setToolBoxContent(content, details.join(QLatin1Char('\n')), !content.isEmpty());
    queueFileApproval(call, destination, QStringLiteral("Write File"), fileExisted);
}

void QAgentPanelWidget::queueFileApproval(const agent::ToolCall &call, const QString &path,
                                          const QString &buttonText, bool fileExisted) {
    QJsonObject arguments = QJsonDocument::fromJson(call.arguments.toUtf8()).object();
    arguments["path"] = path;
    agent::ToolCall approvedCall = call;
    approvedCall.arguments = QString::fromUtf8(QJsonDocument(arguments).toJson(QJsonDocument::Compact));
    m_pendingToolCall = PendingToolCall{approvedCall, fileExisted};

    QObject::disconnect(m_acceptButton, &QAbstractButton::clicked, nullptr, nullptr);
    QObject::disconnect(m_cancelButton, &QAbstractButton::clicked, nullptr, nullptr);
    connect(m_acceptButton, &QPushButton::clicked, this, &QAgentPanelWidget::onAcceptFileToolClicked,
            Qt::SingleShotConnection);
    connect(m_cancelButton, &QPushButton::clicked, this, &QAgentPanelWidget::onCancelFileToolClicked,
            Qt::SingleShotConnection);
    m_acceptButton->setEnabled(true);
    m_acceptButton->setText(buttonText);
    m_cancelButton->setEnabled(true);
    m_toolCallBar->show();
}

void QAgentPanelWidget::onAcceptFileToolClicked() {
    if (!m_pendingToolCall)
        return;

    const auto call = m_pendingToolCall->call;
    const bool fileExisted = m_pendingToolCall->fileExisted;
    m_pendingToolCall.reset();
    m_toolCallBar->hide();

    const QString path = call.filePath();
    const bool write = call.name == agent::kToolWriteFile;
    QString error;
    const QString currentPath = resolvedFileToolPath(path, write, error);
    if (!error.isEmpty() || currentPath != path || !agent::AgentConfig::instance().allowsFilePath(path)) {
        sendToolResult({call.id, false, QStringLiteral("The approved path changed or is no longer allowed.")});
    } else if (write && QFileInfo::exists(path) != fileExisted) {
        sendToolResult({call.id, false, QStringLiteral("The file changed after the write was proposed. Request a new approval.")});
    } else if (write) {
        sendToolResult(writeApprovedFile(call));
    } else if (call.name == agent::kToolListFiles) {
        sendToolResult(listApprovedFolder(call));
    } else {
        sendToolResult(readApprovedFile(call));
    }
}

void QAgentPanelWidget::onCancelFileToolClicked() {
    if (!m_pendingToolCall)
        return;

    const QString id = m_pendingToolCall->call.id;
    m_pendingToolCall.reset();
    m_toolCallBar->hide();
    sendToolResult({id, false, QStringLiteral("The user cancelled file access.")});
}

void QAgentPanelWidget::sendToolResult(const agent::ToolResult &result, const QString &toolName) {
    const bool boxed = finishToolBox(result.toolCallId, result.success,
                                     result.success ? QString{} : result.output,
                                     result.success ? result.output : QString{});
    if (!result.success && !boxed)
        appendFailedToolBox(toolName, result.output);
    if (m_provider) {
        showThinkingIndicator();
        m_provider->sendToolResult(result);
    } else {
        setInputEnabled(true);
    }
}

agent::ToolResult QAgentPanelWidget::readApprovedFile(const agent::ToolCall &call) {
    const auto encoding = QJsonDocument::fromJson(call.arguments.toUtf8()).object().value("encoding");
    if (!encoding.isUndefined() && !encoding.isString())
        return {call.id, false, QStringLiteral("File encoding must be a string.")};
    QString error;
    const auto text = core::readToolTextFile(call.filePath(), encoding.toString(), error);
    return {call.id, text.has_value(), text.value_or(error)};
}

agent::ToolResult QAgentPanelWidget::writeApprovedFile(const agent::ToolCall &call) {
    const QString path = call.filePath();
    const QFileInfo target(path);
    if (target.exists() && !target.isFile())
        return {call.id, false, QStringLiteral("The destination must refer to a regular file.")};
    if (!QDir().mkpath(target.absolutePath()))
        return {call.id, false, QStringLiteral("Failed to create the destination folder.")};

    QSaveFile file(path);
    const QByteArray payload = call.fileContent().toUtf8();
    if (!file.open(QIODevice::WriteOnly) || file.write(payload) != payload.size()
        || !file.flush() || !file.commit())
        return {call.id, false, "Failed to write file: " + file.errorString()};

    return {call.id, true, "File written successfully: " + path};
}

// ---------------------------------------------------------------------------
// Screen & terminal tool call handling
// ---------------------------------------------------------------------------

void QAgentPanelWidget::onReadScreenToolCall(const agent::ToolCall &call) {
    agent::ToolResult result;
    result.toolCallId = call.id;
    result.success = true;
    const auto snapshot = terminalScreenSnapshot();
    result.output = snapshot.isEmpty() ? QStringLiteral("(no screen content available)") : snapshot;

    sendToolResult(result, call.name);
}

void QAgentPanelWidget::onListScreenHistoryToolCall(const agent::ToolCall &call) {
    if (!m_displayWidget) {
        sendToolResult({call.id, false, QStringLiteral("No terminal session is available.")}, call.name);
        return;
    }
    const auto document = QJsonDocument::fromJson(call.arguments.toUtf8());
    if (!call.arguments.trimmed().isEmpty() && !document.isObject()) {
        sendToolResult({call.id, false, QStringLiteral("Screen history arguments must be a JSON object.")}, call.name);
        return;
    }
    const auto args = document.object();
    const auto requestedLimit = args.value("limit");
    const qint64 limit = requestedLimit.isUndefined() ? 20 : requestedLimit.toInteger(-1);
    if (limit < 1) {
        sendToolResult({call.id, false, QStringLiteral("The history limit must be a positive integer.")}, call.name);
        return;
    }
    const auto search = args.value("search");
    if (!search.isUndefined() && !search.isString()) {
        sendToolResult({call.id, false, QStringLiteral("The history search must be a string.")}, call.name);
        return;
    }

    const auto &history = *m_displayWidget->screenHistory();
    QVector<int> indices;
    if (search.toString().isEmpty()) {
        indices.resize(history.count());
        std::iota(indices.begin(), indices.end(), 0);
    } else {
        indices = history.search(search.toString());
    }
    const qsizetype cappedLimit = qMin(limit, qint64(history.maxDepth()));
    const qsizetype count = qMin(indices.size(), cappedLimit);
    QJsonArray entries;
    for (qsizetype i = 0; i < count; ++i) {
        const int index = indices.at(i);
        const auto &screen = history.at(index);
        const QString cells = QString::fromUtf8(screen.cellData);
        QString summary;
        for (int row = 0; row < screen.rows && summary.isEmpty(); ++row)
            summary = printableScreenRow(cells.mid(row * screen.cols, screen.cols)).trimmed();

        entries.append(QJsonObject{
            {"index", index},
            {"timestamp", screen.timestamp.toUTC().toString(Qt::ISODateWithMs)},
            {"rows", screen.rows},
            {"cols", screen.cols},
            {"cursor", QJsonObject{{"row", screen.cursorRow + 1}, {"column", screen.cursorCol + 1}}},
            {"summary", summary},
        });
    }
    sendToolResult({call.id, true, QString::fromUtf8(QJsonDocument(entries).toJson(QJsonDocument::Compact))});
}

void QAgentPanelWidget::onReadScreenHistoryToolCall(const agent::ToolCall &call) {
    if (!m_displayWidget) {
        sendToolResult({call.id, false, QStringLiteral("No terminal session is available.")}, call.name);
        return;
    }
    const auto &history = *m_displayWidget->screenHistory();
    if (history.isEmpty()) {
        sendToolResult({call.id, false, QStringLiteral("No screens have been recorded for this session.")}, call.name);
        return;
    }
    const auto args = QJsonDocument::fromJson(call.arguments.toUtf8()).object();
    const int index = args.value("index").toInt(-1);
    if (index < 0 || index >= history.count()) {
        sendToolResult({call.id, false, QStringLiteral("Use a screen history index from 0 to %1. "
                                                       "Older screens are outside the retained history.")
                                          .arg(history.count() - 1)}, call.name);
        return;
    }

    const auto &screen = history.at(index);
    QString text = QStringLiteral("Screen history index: %1\nTimestamp: %2\n")
        .arg(index).arg(screen.timestamp.toUTC().toString(Qt::ISODateWithMs));
    text += screenGeometry(screen.rows, screen.cols, screen.cursorRow, screen.cursorCol);
    text += QStringLiteral("Screen text (row | characters):\n");
    const QString cells = QString::fromUtf8(screen.cellData);
    for (int row = 0; row < screen.rows; ++row)
        text += numberedScreenRow(row, cells.mid(row * screen.cols, screen.cols));
    sendToolResult({call.id, true, text});
}

void QAgentPanelWidget::onListFilesToolCall(const agent::ToolCall &call) {
    requestFileReadOrList(call, true);
}

agent::ToolResult QAgentPanelWidget::listApprovedFolder(const agent::ToolCall &call) {
    const QDir folder(call.filePath());
    if (!folder.exists() || !folder.isReadable())
        return {call.id, false, QStringLiteral("The folder is unavailable or unreadable.")};

    const auto entries = folder.entryInfoList(
        QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::DirsFirst);
    QStringList lines;
    for (const QFileInfo &entry : entries) {
        const QString type = entry.isSymLink() ? "[LINK]" : entry.isDir() ? "[DIR]" : " ";
        const QString size = !entry.isSymLink() && entry.isFile() ? QString::number(entry.size()) : "-";
        lines << QString("%1 %2  %3").arg(type, -6).arg(size, 10).arg(entry.fileName());
    }
    return {call.id, true, lines.isEmpty() ? QStringLiteral("(empty directory)") : lines.join('\n')};
}

void QAgentPanelWidget::onSendKeysToolCall(const agent::ToolCall &call) {
    QString keys = call.keysText();
    if (keys.isEmpty()) {
        sendToolResult({call.id, false, "No keys provided."});
        return;
    }

    if (!m_displayWidget) {
        sendToolResult({call.id, false, "No terminal session available."});
        return;
    }

    // Build a minimal 5250script from the key names and run it
    // Parse the keys string: quoted strings become TYPE commands, bare words become KEY commands
    QStringList scriptLines;
    auto it = sendKeyItems(keys);
    while (it.hasNext()) {
        auto match = it.next();
        if (!match.captured(1).isNull()) {
            // Quoted text -> TYPE command, escaped as the MCP tool does so the
            // model's text cannot end the literal or inject statements
            scriptLines << QString("TYPE \"%1\"").arg(mcp::escapeInterpolatedScriptString(match.captured(1)));
        } else {
            // Bare key name -> PRESS command; arrow keys move the cursor
            const QString key = match.captured(0).toUpper();
            if (key == "UP" || key == "DOWN" || key == "LEFT" || key == "RIGHT")
                scriptLines << QString("MOVE CURSOR %1").arg(key);
            else
                scriptLines << QString("PRESS %1").arg(key);
        }
    }

    QString script = scriptLines.join('\n');

    // Store as pending and run through the script runner (same flow as run_5250script)
    agent::ToolCall scriptCall;
    scriptCall.id = call.id;
    scriptCall.name = agent::kToolRunScript;
    QJsonObject args;
    args["script"] = script;
    scriptCall.arguments = QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact));

    setToolBoxContent(script);

    m_pendingToolCall = PendingToolCall{scriptCall};

    // Respect auto-accept setting
    if (agent::AgentConfig::instance().autoAcceptToolCalls()) {
        onRunScriptClicked();
        return;
    }

    // Show Run/Cancel buttons for user confirmation
    QObject::disconnect(m_acceptButton, &QAbstractButton::clicked, nullptr, nullptr);
    QObject::disconnect(m_cancelButton, &QAbstractButton::clicked, nullptr, nullptr);
    connect(m_acceptButton, &QPushButton::clicked, this, &QAgentPanelWidget::onRunScriptClicked, Qt::SingleShotConnection);
    connect(m_cancelButton, &QPushButton::clicked, this, &QAgentPanelWidget::onCancelScriptClicked, Qt::SingleShotConnection);
    m_acceptButton->setEnabled(true);
    m_acceptButton->setText("Send Keys");
    m_cancelButton->setEnabled(true);
    m_toolCallBar->setVisible(true);
}

void QAgentPanelWidget::onTypeTextToolCall(const agent::ToolCall &call) {
    QString text = call.typeText();
    if (text.isEmpty()) {
        sendToolResult({call.id, false, "No text provided."});
        return;
    }

    if (!m_displayWidget) {
        sendToolResult({call.id, false, "No terminal session available."});
        return;
    }

    // Escape for the 5250script TYPE literal (backslashes, quotes, line
    // breaks and $), as the MCP tool does
    QString script = QString("TYPE \"%1\"").arg(mcp::escapeInterpolatedScriptString(text));

    // Store as pending and run through the script runner (same flow as run_5250script)
    agent::ToolCall scriptCall;
    scriptCall.id = call.id;
    scriptCall.name = agent::kToolRunScript;
    QJsonObject args;
    args["script"] = script;
    scriptCall.arguments = QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact));

    setToolBoxContent(script);

    m_pendingToolCall = PendingToolCall{scriptCall};

    // Respect auto-accept setting
    if (agent::AgentConfig::instance().autoAcceptToolCalls()) {
        onRunScriptClicked();
        return;
    }

    // Show Run/Cancel buttons for user confirmation
    QObject::disconnect(m_acceptButton, &QAbstractButton::clicked, nullptr, nullptr);
    QObject::disconnect(m_cancelButton, &QAbstractButton::clicked, nullptr, nullptr);
    connect(m_acceptButton, &QPushButton::clicked, this, &QAgentPanelWidget::onRunScriptClicked, Qt::SingleShotConnection);
    connect(m_cancelButton, &QPushButton::clicked, this, &QAgentPanelWidget::onCancelScriptClicked, Qt::SingleShotConnection);
    m_acceptButton->setEnabled(true);
    m_acceptButton->setText("Type Text");
    m_cancelButton->setEnabled(true);
    m_toolCallBar->setVisible(true);
}

void QAgentPanelWidget::onGetCursorPositionToolCall(const agent::ToolCall &call) {
    agent::ToolResult result;
    result.toolCallId = call.id;

    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        result.success = false;
        result.output = "No terminal session available.";
    } else {
        auto *buf = m_displayWidget->screenBuffer();
        QPoint pos = buf->cursorPosition();
        result.success = true;
        result.output = QString("row: %1, col: %2").arg(pos.y()).arg(pos.x());
    }

    sendToolResult(result, call.name);
}

void QAgentPanelWidget::onGetFieldAtToolCall(const agent::ToolCall &call) {
    int row = call.row();
    int col = call.col();

    agent::ToolResult result;
    result.toolCallId = call.id;

    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        result.success = false;
        result.output = "No terminal session available.";
    } else {
        auto *buf = m_displayWidget->screenBuffer();
        if (row < 0 || row >= buf->rows() || col < 0 || col >= buf->cols()) {
            result.success = false;
            result.output = QString("Position (%1, %2) is out of bounds (screen is %3x%4).")
                .arg(row).arg(col).arg(buf->rows()).arg(buf->cols());
        } else if (!buf->isInField(row, col)) {
            result.success = false;
            result.output = QString("No field at position (%1, %2).").arg(row).arg(col);
        } else {
            auto field = buf->getField(row, col);
            // Read field text
            QByteArray fieldData = buf->getDisplayedFieldData(field);
            QString fieldText;
            for (uint8_t byte : fieldData)
                fieldText += m_displayWidget->codePage().toUnicode(byte);

            result.success = true;
            result.output = QString(
                "startRow: %1, startCol: %2, length: %3, protected: %4, modified: %5, text: \"%6\"")
                .arg(field.startRow).arg(field.startCol).arg(field.length)
                .arg(field.protected_field ? "true" : "false")
                .arg(field.modified ? "true" : "false")
                .arg(fieldText.trimmed());
        }
    }

    sendToolResult(result, call.name);
}

void QAgentPanelWidget::onSetCursorPositionToolCall(const agent::ToolCall &call) {
    int row = call.row();
    int col = call.col();

    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        sendToolResult({call.id, false, "No terminal session available."});
        return;
    }

    auto *buf = m_displayWidget->screenBuffer();
    if (row < 0 || row >= buf->rows() || col < 0 || col >= buf->cols()) {
        sendToolResult({call.id, false, QString("Position (%1, %2) out of bounds (screen is %3x%4).")
                .arg(row).arg(col).arg(buf->rows()).arg(buf->cols())});
        return;
    }

    // MOVE CURSOR AT uses 1-based coordinates in 5250script
    QString script = QString("MOVE CURSOR AT (%1,%2)").arg(row + 1).arg(col + 1);

    agent::ToolCall scriptCall;
    scriptCall.id = call.id;
    scriptCall.name = agent::kToolRunScript;
    QJsonObject args;
    args["script"] = script;
    scriptCall.arguments = QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact));

    setToolBoxContent(script);
    m_pendingToolCall = PendingToolCall{scriptCall};

    if (agent::AgentConfig::instance().autoAcceptToolCalls()) {
        onRunScriptClicked();
        return;
    }

    QObject::disconnect(m_acceptButton, &QAbstractButton::clicked, nullptr, nullptr);
    QObject::disconnect(m_cancelButton, &QAbstractButton::clicked, nullptr, nullptr);
    connect(m_acceptButton, &QPushButton::clicked, this, &QAgentPanelWidget::onRunScriptClicked, Qt::SingleShotConnection);
    connect(m_cancelButton, &QPushButton::clicked, this, &QAgentPanelWidget::onCancelScriptClicked, Qt::SingleShotConnection);
    m_acceptButton->setEnabled(true);
    m_acceptButton->setText("Move Cursor");
    m_cancelButton->setEnabled(true);
    m_toolCallBar->setVisible(true);
}

void QAgentPanelWidget::onMoveCursorToolCall(const agent::ToolCall &call) {
    QJsonObject obj = QJsonDocument::fromJson(call.arguments.toUtf8()).object();
    int rows = obj.value("rows").toInt(0);
    int cols = obj.value("cols").toInt(0);

    if (!m_displayWidget) {
        sendToolResult({call.id, false, "No terminal session available."});
        return;
    }

    // One script line is built per row and column moved: bound the counts by
    // the screen (compared without negating, so INT_MIN cannot overflow)
    const auto *buf = m_displayWidget->screenBuffer();
    const int maxRows = buf ? buf->rows() - 1 : 26;
    // Left and right wrap from row to row, so a column count can usefully
    // reach every cell; up and down stop at the edge
    const int maxCols = buf ? buf->rows() * buf->cols() - 1 : 27 * 132 - 1;
    const bool outOfRange = rows < -maxRows || rows > maxRows || cols < -maxCols || cols > maxCols;
    if ((rows == 0 && cols == 0) || outOfRange) {
        sendToolResult({call.id, false, outOfRange
                ? QString("Movement out of range: rows must be within +/-%1 and cols within "
                          "+/-%2 on this screen.").arg(maxRows).arg(maxCols)
                : QString("No movement specified.")});
        return;
    }

    QStringList scriptLines;
    if (rows > 0) {
        for (int i = 0; i < rows; ++i)
            scriptLines << "MOVE CURSOR DOWN";
    } else if (rows < 0) {
        for (int i = 0; i < -rows; ++i)
            scriptLines << "MOVE CURSOR UP";
    }
    if (cols > 0) {
        for (int i = 0; i < cols; ++i)
            scriptLines << "MOVE CURSOR RIGHT";
    } else if (cols < 0) {
        for (int i = 0; i < -cols; ++i)
            scriptLines << "MOVE CURSOR LEFT";
    }

    QString script = scriptLines.join('\n');

    agent::ToolCall scriptCall;
    scriptCall.id = call.id;
    scriptCall.name = agent::kToolRunScript;
    QJsonObject args;
    args["script"] = script;
    scriptCall.arguments = QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact));

    setToolBoxContent(script);
    m_pendingToolCall = PendingToolCall{scriptCall};

    if (agent::AgentConfig::instance().autoAcceptToolCalls()) {
        onRunScriptClicked();
        return;
    }

    QObject::disconnect(m_acceptButton, &QAbstractButton::clicked, nullptr, nullptr);
    QObject::disconnect(m_cancelButton, &QAbstractButton::clicked, nullptr, nullptr);
    connect(m_acceptButton, &QPushButton::clicked, this, &QAgentPanelWidget::onRunScriptClicked, Qt::SingleShotConnection);
    connect(m_cancelButton, &QPushButton::clicked, this, &QAgentPanelWidget::onCancelScriptClicked, Qt::SingleShotConnection);
    m_acceptButton->setEnabled(true);
    m_acceptButton->setText("Move Cursor");
    m_cancelButton->setEnabled(true);
    m_toolCallBar->setVisible(true);
}

void QAgentPanelWidget::onWaitForTextToolCall(const agent::ToolCall &call) {
    const QJsonObject args = QJsonDocument::fromJson(call.arguments.toUtf8()).object();
    const QString text = args.value("text").toString();
    const QJsonValue timeoutValue = args.value("timeout");
    const int timeout = timeoutValue.isUndefined() ? 30000 : timeoutValue.toInt();

    if (text.isEmpty()) {
        sendToolResult({call.id, false, "No text provided."});
        return;
    }

    if (!m_displayWidget || timeout < 1 || timeout > core::ScriptConfig::kMaxExpectTimeoutMs) {
        sendToolResult({call.id, false, !m_displayWidget ? QStringLiteral("No terminal session available.")
                : QStringLiteral("Timeout must be an integer from 1 to %1 milliseconds.")
                      .arg(core::ScriptConfig::kMaxExpectTimeoutMs)});
        return;
    }

    // EXPECT TEXT matches its literal verbatim; the ABORT message is
    // interpolated, so it also needs $ doubled
    QString script = QString(
        "GLOBAL EXPECT_TIMEOUT %1\n"
        "EXPECT TEXT \"%2\"\n"
        "IF $EXPECT_RESULT == \"TIMEOUT\" THEN\n"
        "    ABORT \"Timed out waiting for text: %3\"\n"
        "ENDIF\n"
    ).arg(timeout).arg(mcp::escapeScriptString(text), mcp::escapeInterpolatedScriptString(text));

    agent::ToolCall scriptCall;
    scriptCall.id = call.id;
    scriptCall.name = call.name;
    scriptCall.arguments = QString::fromUtf8(
        QJsonDocument(QJsonObject{{"script", script}}).toJson(QJsonDocument::Compact));
    setToolBoxContent(script);
    m_pendingToolCall = PendingToolCall{scriptCall};
    onRunScriptClicked();
}

void QAgentPanelWidget::onGetScreenSizeToolCall(const agent::ToolCall &call) {
    agent::ToolResult result;
    result.toolCallId = call.id;

    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        result.success = false;
        result.output = "No terminal session available.";
    } else {
        auto *buf = m_displayWidget->screenBuffer();
        result.success = true;
        result.output = QString("rows: %1, cols: %2").arg(buf->rows()).arg(buf->cols());
    }

    sendToolResult(result, call.name);
}

void QAgentPanelWidget::onFindTextToolCall(const agent::ToolCall &call) {
    QString text = call.typeText(); // reuse "text" field accessor
    if (text.isEmpty()) {
        QJsonObject obj = QJsonDocument::fromJson(call.arguments.toUtf8()).object();
        text = obj.value("text").toString();
    }

    agent::ToolResult result;
    result.toolCallId = call.id;

    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        result.success = false;
        result.output = "No terminal session available.";
    } else if (text.isEmpty()) {
        result.success = false;
        result.output = "No text provided.";
    } else {
        auto *buf = m_displayWidget->screenBuffer();
        QStringList matches;
        for (int r = 0; r < buf->rows(); ++r) {
            QString line;
            for (int c = 0; c < buf->cols(); ++c) {
                uint8_t ch = buf->displayedCharacter(r, c);
                line += m_displayWidget->codePage().toUnicode(ch);
            }
            int col = 0;
            while ((col = line.indexOf(text, col, Qt::CaseInsensitive)) != -1) {
                matches << QString("row: %1, col: %2").arg(r).arg(col);
                col += text.length();
            }
        }
        if (matches.isEmpty()) {
            result.success = false;
            result.output = "Text not found: " + text;
        } else {
            result.success = true;
            result.output = matches.join('\n');
        }
    }

    sendToolResult(result, call.name);
}

void QAgentPanelWidget::onReadLineToolCall(const agent::ToolCall &call) {
    int row = call.row();

    agent::ToolResult result;
    result.toolCallId = call.id;

    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        result.success = false;
        result.output = "No terminal session available.";
    } else {
        auto *buf = m_displayWidget->screenBuffer();
        if (row < 0 || row >= buf->rows()) {
            result.success = false;
            result.output = QString("Row %1 out of bounds (screen has %2 rows).")
                .arg(row).arg(buf->rows());
        } else {
            QString line;
            for (int c = 0; c < buf->cols(); ++c) {
                uint8_t ch = buf->displayedCharacter(row, c);
                line += m_displayWidget->codePage().toUnicode(ch);
            }
            while (line.endsWith(' '))
                line.chop(1);
            result.success = true;
            result.output = line;
        }
    }

    sendToolResult(result, call.name);
}

void QAgentPanelWidget::onReadRegionToolCall(const agent::ToolCall &call) {
    QJsonObject obj = QJsonDocument::fromJson(call.arguments.toUtf8()).object();
    int row = obj.value("row").toInt(-1);
    int col = obj.value("col").toInt(-1);
    int numRows = obj.value("numRows").toInt(-1);
    int numCols = obj.value("numCols").toInt(-1);

    agent::ToolResult result;
    result.toolCallId = call.id;

    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        result.success = false;
        result.output = "No terminal session available.";
    } else {
        auto *buf = m_displayWidget->screenBuffer();
        if (row < 0 || col < 0 || numRows <= 0 || numCols <= 0) {
            result.success = false;
            result.output = "Invalid region parameters.";
        } else if (numRows > buf->rows() - row || numCols > buf->cols() - col) {
            // (compared without adding, which could overflow)
            result.success = false;
            result.output = QString("Region (%1,%2)+(%3,%4) exceeds screen bounds (%5x%6).")
                .arg(row).arg(col).arg(numRows).arg(numCols)
                .arg(buf->rows()).arg(buf->cols());
        } else {
            QString text;
            for (int r = row; r < row + numRows; ++r) {
                QString line;
                for (int c = col; c < col + numCols; ++c) {
                    uint8_t ch = buf->displayedCharacter(r, c);
                    line += m_displayWidget->codePage().toUnicode(ch);
                }
                while (line.endsWith(' '))
                    line.chop(1);
                text += line + '\n';
            }
            result.success = true;
            result.output = text;
        }
    }

    sendToolResult(result, call.name);
}

// ---------------------------------------------------------------------------
// Thinking indicator
// ---------------------------------------------------------------------------

void QAgentPanelWidget::showThinkingIndicator() {
    auto &tm = ui::themes::ThemeManager::instance();
    QString labelColor = tm.color("agent.assistant.label", "#50c878");

    const auto scroll = preserveTranscriptScroll(m_chatHistory);
    QTextCursor cursor(m_chatHistory->document());
    cursor.movePosition(QTextCursor::End);
    if (!m_chatHistory->document()->isEmpty())
        cursor.insertBlock();

    m_thinkingBlock = cursor.block();
    cursor.insertHtml(
        QStringLiteral("<i style='color:%1;'>Assistant is thinking.</i>")
            .arg(labelColor));

    m_thinkingDots = 1;
    m_thinkingTimer->start();
}

void QAgentPanelWidget::removeThinkingIndicator() {
    m_thinkingTimer->stop();
    m_streamedText.clear();
    if (!m_thinkingBlock.isValid()) return;

    QTextCursor cursor(m_thinkingBlock);
    m_thinkingBlock = {};
    cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    cursor.removeSelectedText();
    if (!cursor.atStart() && cursor.block().text().isEmpty()) {
        cursor.deletePreviousChar();
    }

}

void QAgentPanelWidget::showStreamingChunk(const QString &chunk) {
    if (chunk.isEmpty() || m_inputField->isEnabled())
        return;
    const auto scroll = preserveTranscriptScroll(m_chatHistory);
    if (m_streamedText.isEmpty()) {
        removeThinkingIndicator();
        QTextCursor cursor(m_chatHistory->document());
        cursor.movePosition(QTextCursor::End);
        if (!m_chatHistory->document()->isEmpty())
            cursor.insertBlock();
        m_thinkingBlock = cursor.block();
    }

    m_streamedText += chunk;
    // Keep the preview in one block so it can be replaced by the final
    // Markdown response without changing earlier transcript entries.
    QString lines = chunk;
    lines.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    lines.replace('\r', QChar::LineSeparator);
    lines.replace('\n', QChar::LineSeparator);
    lines.replace(QChar::ParagraphSeparator, QChar::LineSeparator);
    QTextCursor cursor(m_thinkingBlock);
    cursor.movePosition(QTextCursor::EndOfBlock);
    cursor.insertText(lines, QTextCharFormat());
}

// ---------------------------------------------------------------------------
// Input state
// ---------------------------------------------------------------------------

void QAgentPanelWidget::cancelActiveWork() {
    finishApproval(false, {}, false);
    cancelToolBox(tr("Cancelled."));
    // Drop the pending call before stopping the runner: it emits finished
    // synchronously and would otherwise send a result to the provider.
    m_pendingToolCall.reset();
    m_pendingAuthMessage.reset();
    if (m_scriptRunner && m_scriptRunner->isRunning())
        m_scriptRunner->stop();
    disconnectScriptGeneration();
    if (m_scriptGenerator)
        m_scriptGenerator->cancel();
    m_toolCallBar->hide();
    if (m_provider)
        m_provider->cancel();
}

void QAgentPanelWidget::setInputEnabled(bool enabled) {
    if (enabled && m_providerSettingsPending) {
        // A provider can report partial text and an error in the same reply.
        // Leave it connected and keep input disabled until both are delivered.
        if (!m_providerSettingsApplyQueued) {
            m_providerSettingsApplyQueued = true;
            QMetaObject::invokeMethod(this, [this] {
                m_providerSettingsApplyQueued = false;
                if (approvalPending())
                    return;
                applyProviderSettings();
                setInputEnabled(true);
            }, Qt::QueuedConnection);
        }
        return;
    }

    updateInputControls(enabled);
}

void QAgentPanelWidget::updateInputControls(bool enabled) {
    const bool awaitingApproval = approvalPending();
    m_inputField->setPlaceholderText(awaitingApproval
        ? tr("Type a comment and press Enter to reject the request")
        : tr("Type a message... (Enter to send, Shift+Enter for newline)"));
    const bool stopFocused = m_stopButton->hasFocus();
    m_stopButton->setEnabled(!enabled || awaitingApproval);
    m_stopShortcut->setEnabled(!enabled || awaitingApproval);
    if (enabled || awaitingApproval) {
        m_inputField->setEnabled(true);
        if (stopFocused)
            m_inputField->setFocus();
    } else {
        if (m_inputField->hasFocus())
            m_stopButton->setFocus();
        m_inputField->setEnabled(false);
    }
}

void QAgentPanelWidget::adjustFontSize(int delta) {
    QFont f = font();
    int newSize = qBound(6, f.pointSize() + delta, 32);
    f.setPointSize(newSize);
    setFont(f);
    m_chatHistory->setFont(f);
    m_inputField->setFont(f);
    updateOrderedListMargins();
    scheduleCompactTitleLayout();
}

} // namespace ui::widgets
