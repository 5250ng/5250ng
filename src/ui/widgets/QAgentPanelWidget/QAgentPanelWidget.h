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

#include "agent/provider.h"
#include "agent/tool_call.h"
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTimer>
#include <QVBoxLayout>
#include <QMap>
#include <QWidget>
#include <functional>
#include <optional>

class QShortcut;
class QTextTable;

namespace agent {
class AgentScriptRunner;
class ScriptGeneratorSubagent;
}

namespace ui::widgets {

class Q5250ScreenWidget;

class QAgentPanelWidget : public QWidget {
    Q_OBJECT

  public:
    explicit QAgentPanelWidget(QWidget *parent = nullptr);

    void setProvider(agent::Provider *provider);
    void refreshProviderSettings();
    void setDisplayWidget(Q5250ScreenWidget *display);
    void setTerminalConnected(bool connected);
    void prepareForReconnect();
    void setDetached(bool detached);
    void focusPanel();
    void appendUserMessage(const QString &text);
    void appendAssistantMessage(const QString &text);
    void appendError(const QString &text);

  signals:
    void detachRequested(bool detached);
    void showSessionRequested();
    void messageSubmitted(const QString &text);

  protected:
    bool eventFilter(QObject *obj, QEvent *event) override;

  private:
    void setInputEnabled(bool enabled);
    void updateInputControls(bool enabled);
    void cancelActiveWork();
    void applyProviderSettings();
    void submitMessage();
    void adjustFontSize(int delta);
    void showThinkingIndicator();
    void removeThinkingIndicator();
    void showStreamingChunk(const QString &chunk);
    void onToolCallReceived(const agent::ToolCall &call);
    void onRequestApprovalToolCall(const agent::ToolCall &call);
    bool approvalPending() const;
    void finishApproval(bool approved, const QString &comment = {}, bool continueTurn = true);
    void onRunScriptToolCall(const agent::ToolCall &call);
    void onRunScriptClicked();
    void onCancelScriptClicked();
    void onScriptFinished(bool success, const QString &log);
    void onGenerateScriptToolCall(const agent::ToolCall &call);
    void onScriptGenerated(const QString &toolCallId, const QString &script);
    void disconnectScriptGeneration();
    void onScriptGenerationError(const QString &toolCallId, const QString &error);
    void setToolBoxContent(const QString &content, const QString &details = {}, bool collapsed = false);
    void appendTranscript(QString html);
    void appendTranscript(std::function<QString()> render);
    void appendStoppedMarker();
    void rebuildTranscript();
    void updateOrderedListMargins();
    void onReadFileToolCall(const agent::ToolCall &call);
    void onStartRecordingToolCall(const agent::ToolCall &call);
    agent::ToolResult runRecordingTool(const agent::ToolCall &call);
    void onWriteFileToolCall(const agent::ToolCall &call);
    void requestFileReadOrList(const agent::ToolCall &call, bool directory);
    void queueFileApproval(const agent::ToolCall &call, const QString &path, const QString &buttonText,
                           bool fileExisted = false);
    void onAcceptFileToolClicked();
    void onCancelFileToolClicked();
    void sendToolResult(const agent::ToolResult &result, const QString &toolName = {});
    agent::ToolResult readApprovedFile(const agent::ToolCall &call);
    agent::ToolResult listApprovedFolder(const agent::ToolCall &call);
    agent::ToolResult writeApprovedFile(const agent::ToolCall &call);
    QString terminalScreenSnapshot() const;
    void onReadScreenToolCall(const agent::ToolCall &call);
    void onListScreenHistoryToolCall(const agent::ToolCall &call);
    void onReadScreenHistoryToolCall(const agent::ToolCall &call);
    void onListFilesToolCall(const agent::ToolCall &call);
    void onSendKeysToolCall(const agent::ToolCall &call);
    void onTypeTextToolCall(const agent::ToolCall &call);
    void onSetCursorPositionToolCall(const agent::ToolCall &call);
    void onMoveCursorToolCall(const agent::ToolCall &call);
    void onWaitForTextToolCall(const agent::ToolCall &call);
    void onGetCursorPositionToolCall(const agent::ToolCall &call);
    void onGetScreenSizeToolCall(const agent::ToolCall &call);
    void onGetFieldAtToolCall(const agent::ToolCall &call);
    void onFindTextToolCall(const agent::ToolCall &call);
    void onReadLineToolCall(const agent::ToolCall &call);
    void onReadRegionToolCall(const agent::ToolCall &call);

    QLabel *m_headerLabel;
    QPushButton *m_detachButton;
    QPushButton *m_showSessionButton;
    bool m_detached = false;
    QPushButton *m_stopButton;
    QShortcut *m_stopShortcut;
    QPushButton *m_clearButton;
    QTextBrowser *m_chatHistory;
    QList<std::function<QString()>> m_transcriptEntries;
    QPlainTextEdit *m_inputField;
    QStringList m_inputHistory;
    qsizetype m_inputHistoryIndex = 0;
    QString m_inputDraft;

    // Tool call action bar (visible only during pending tool calls)
    QWidget *m_toolCallBar;
    QPushButton *m_acceptButton;
    QPushButton *m_cancelButton;

    agent::Provider *m_provider = nullptr;
    bool m_providerSettingsPending = false;
    bool m_providerSettingsApplyQueued = false;
    struct AuthenticatedMessage {
        QString text;
        QString context;
    };
    std::optional<AuthenticatedMessage> m_pendingAuthMessage;
    QPointer<Q5250ScreenWidget> m_displayWidget;
    bool m_terminalConnected = false;
    agent::AgentScriptRunner *m_scriptRunner = nullptr;
    agent::ScriptGeneratorSubagent *m_scriptGenerator = nullptr;
    // Success and error handlers of the generation in progress
    QMetaObject::Connection m_generationConns[2];
    QString m_generationToolCallId;

    // Pending tool call state
    struct PendingToolCall {
        agent::ToolCall call;
        bool fileExisted = false;
    };
    std::optional<PendingToolCall> m_pendingToolCall;

    QTimer *m_thinkingTimer;
    int m_thinkingDots = 0;
    QTextBlock m_thinkingBlock;
    QString m_streamedText;

    enum class ToolBoxState { Pending, Running, Succeeded, Failed };

    struct ToolHeader {
        QString icon;
        QString label;
    };

    // Collapsible transcript blocks
    struct CollapsibleBlock {
        QString toolName;
        ToolHeader header;
        QString argumentText;
        QStringList argumentChips;
        QString content;
        QString copyUrl;
        bool collapsed = true;
        bool highlightScript = false;
        bool showResult = false;
        QString outcome;
        QString approvalSummary;
        QString details;
        ToolBoxState state = ToolBoxState::Pending;
        QElapsedTimer runTimer;
        std::optional<qint64> durationSeconds;

        bool pendingFileApproval() const {
            return state == ToolBoxState::Pending && !highlightScript && !showResult && !details.isEmpty();
        }

        bool expandable() const {
            return approvalSummary.isEmpty() && (!content.isEmpty() || (!pendingFileApproval()
                && (!details.isEmpty() || !argumentText.isEmpty() || !argumentChips.isEmpty())));
        }
    };
    QMap<int, CollapsibleBlock> m_collapsibleBlocks;
    QMap<QString, QString> m_copyableContent;
    int m_nextBlockId = 0;
    struct ActiveToolBox {
        QString callId;
        int blockId;
    };
    std::optional<ActiveToolBox> m_activeToolBox;
    QTimer *m_toolDurationTimer;
    int appendCollapsibleBlock(CollapsibleBlock block);
    bool finishToolBox(const QString &toolCallId, bool success, const QString &outcome,
                       const QString &resultText = {});
    void cancelToolBox(const QString &reason);
    void appendFailedToolBox(const QString &toolName, const QString &error);
    static QString toolDisplayName(const QString &toolName);
    static std::optional<QString> screenToolArguments(const agent::ToolCall &call);
    QUrl transcriptIconResource(const QString &name, const QString &color) const;
    QString transcriptIcon(const QString &name, const QString &color, const QString &description) const;
    QString registerCopyLink(const QString &text);
    void onAnchorClicked(const QUrl &url);
    QTextTable *findCollapsibleTable(int blockId) const;
    void replaceCollapsibleBlock(int blockId);
    void updateToolDuration();
    static QString toolDurationText(qint64 seconds);
    QString buildCollapsibleHtml(int blockId) const;
};

} // namespace ui::widgets
