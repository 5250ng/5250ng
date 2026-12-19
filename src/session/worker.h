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

#include "core/pcap_replay.h"
#include "network/tn5250_qt/client/client.h"
#include "session/config.h"
#include <QByteArray>
#include <QObject>

class QTimer;

namespace tn5250::session {

class Worker : public QObject {
    Q_OBJECT
  public:
    explicit Worker(QObject *parent = nullptr);
    ~Worker();

    void setConfig(const ::session::SessionConfig &cfg);
    QJsonObject startPcapRecording(const QString &path);
    QJsonObject stopPcapRecording();
    QJsonObject pcapStatus() const;

  public slots:
    void start();
    void stop();
    void stopByUser();
    void stopForError(const QString &error);
    void sendInput(const QByteArray &data);
    void sendAttention();
    void sendSystemRequest();
    void sendGDS(uint8_t flagsHi, uint8_t opcode, const QByteArray &payload);

  signals:
    void connected();
    void disconnected();
    void stoppedByUser();
    void errorOccurred(const QString &error);
    void stateChanged(tn5250::client::TN5250Client::ConnectionState state);
    void appData(const QByteArray &data);
    void tlsDetailsReceived(const QString &details);
    void deviceNameRequested(const QString &name);
    void deviceConfirmed(const QString &name, const QString &system);
    void applicationBytesQueued(qsizetype bytes);
    void pcapStatusChanged(const QJsonObject &status);
    void pcapWriteFailed(const QString &path, const QString &error);
    void replayLoaded(const core::pcap::ReplaySession &replay);
    // Emitted when a dropped session will be reconnected automatically.
    // maxAttempts is 0 when attempts are unlimited.
    void reconnectScheduled(int attempt, int maxAttempts, int delaySeconds);

  private:
    ::session::SessionConfig m_config;
    tn5250::client::TN5250Client *m_client;

    QJsonObject m_pcapStatus{{"recording", false}, {"path", QString()}, {"bytes", 0}, {"records", 0}};
    bool m_replayLoaded = false;

    void onClientData(const QByteArray &data);
    void createClientAndConnect();
    void onClientStateChanged(tn5250::client::TN5250Client::ConnectionState state);
    void onClientError(const QString &error);
    bool shouldAutoReconnect() const;
    void scheduleReconnect();

    // Auto-reconnect state
    QTimer *m_reconnectTimer = nullptr;
    bool m_stopping = false;
    bool m_everConnected = false; // only reconnect sessions that were established
    int m_reconnectAttempt = 0;
    void startReplay();
};

} // namespace tn5250::session
