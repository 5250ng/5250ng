// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QMap>
#include <QStringList>

namespace agent {

/// Assemble a complete chat response from OpenAI or Anthropic SSE events.
class ChatSse {
  public:
    enum class Format { OpenAi, Anthropic };
    explicit ChatSse(Format format) : m_format(format) {}

    QStringList feed(const QByteArray &bytes);
    bool isFinished() const { return m_finished; }
    QByteArray responseBody() const;
    QString error() const { return m_error; }
    QString visibleText() const { return m_text; }

  private:
    struct Block {
        QJsonObject content;
        QString json;
        bool closed = false;
    };

    QString processEvent(const QByteArray &data);
    QString processOpenAi(const QJsonObject &event);
    QString processAnthropic(const QJsonObject &event);
    QString invalidEvent();

    Format m_format;
    QByteArray m_input;
    QByteArray m_event;
    qsizetype m_scanned = 0;
    qint64 m_totalBytes = 0;
    bool m_firstLine = true;
    bool m_skipNextLf = false;
    bool m_finished = false;
    QString m_error;
    QString m_reason;
    QString m_text;
    QJsonObject m_tool;
    QString m_toolArguments;
    QMap<int, Block> m_blocks;
};

} // namespace agent
