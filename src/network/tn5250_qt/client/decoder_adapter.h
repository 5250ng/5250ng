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

#include <QByteArray>
#include <QObject>
#include <QQueue>
#include <QString>
#include <cstdint>

#include <tn5250/client/decoder.h>

namespace tn5250::client {

// Qt adapter around the protocol library's callback-based Decoder.
// Bridges std::function callbacks to Qt signals.
class DecoderAdapter : public QObject {
    Q_OBJECT

  public:
    explicit DecoderAdapter(QObject *parent = nullptr);

    void parseData(const QByteArray &data);
    void pauseInput();
    void resumeInput();
    void discardPausedInput();
    void abortPausedInput();
    bool inputOverflowed() const { return m_pauseOverflowed; }
    void reset();
    ParserState state() const { return m_decoder.state(); }

  signals:
    void parsingStarted();
    void parsingFinished();
    void commandReceived(TN5250Command cmd, const QByteArray &data);
    void structuredFieldReceived(StructuredFieldType type, const QByteArray &data);
    void rawScreenDataReceived(const QByteArray &data);
    void recordCompleted();
    void clearScreenRequested();
    void clearScreenAlternateRequested();
    void keyboardUnlockRequested();
    void controlCharactersReceived(uint8_t cc1, uint8_t cc2);
    void sohReceived(uint8_t errorRow, uint8_t cmdKeyMask1, uint8_t cmdKeyMask2, uint8_t cmdKeyMask3);
    void rollRequested(uint8_t topRow, uint8_t botRow, uint8_t lines, bool up);
    void writeErrorCodeRequested(const QByteArray &errorCode);
    void saveScreenRequested();
    void clearFormatTableRequested();
    void inviteReceived();
    void cancelInviteReceived();
    void messageLightOn();
    void messageLightOff();
    void readScreenRequested(bool includeAttributes);
    void writeStructuredFieldReceived(const QByteArray &data);
    // Fires when the host's WTD stream contains the STRPCCMD marker. Carries
    // the wait flag (true → no-wait, EBCDIC 'a' / 0x81) and the raw EBCDIC
    // command bytes consumed by the protocol decoder from immediately after
    // the marker. Codepage conversion and trimming are the consumer's
    // responsibility (TN5250CommandHandler).
    void strpccmdRequested(bool noWait, const QByteArray &commandBytes);
    void parseError(const QString &error);
    void pausedInputOverflow();

  private:
    void drainInput();
    bool rejectPausedInput(qsizetype additionalBytes);

    Decoder m_decoder;
    QQueue<QByteArray> m_pendingData;
    bool m_parsing = false;
    bool m_inputPaused = false;
    bool m_pauseOverflowed = false;
    qsizetype m_pendingBytes = 0;
};

} // namespace tn5250::client
