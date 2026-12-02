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

#include "worker.h"
#include "logger/logger.h"
#include "tn5250/message/message.h"
#include <QDateTime>
#include <QTimeZone>
#include <QThread>
#include <QTimer>
#include <QtNumeric>
#include <limits>
#include <vector>

namespace tn5250::session {

namespace {
// Replay pacing: original capture timing, clamped so the replay neither
// flashes past multi-record bursts nor stalls on operator think time.
constexpr int kReplayInitialDelayMs = 250;
constexpr qint64 kReplayMinStepMs = 40;
constexpr qint64 kReplayMaxStepMs = 1000;
} // namespace

Worker::Worker(QObject *parent)
    : QObject(parent), m_client(nullptr) {}

Worker::~Worker() {
    stop();
}

void Worker::setConfig(const ::session::SessionConfig &cfg) {
    m_config = cfg;
}

void Worker::start() {
    if (m_config.isReplay()) {
        startReplay();
        return;
    }
    if (m_client) {
        return;
    }
    m_stopping = false;
    m_everConnected = false;
    m_reconnectAttempt = 0;
    createClientAndConnect();
}

void Worker::createClientAndConnect() {
    m_client = new tn5250::client::TN5250Client(this);
    m_client->setDeviceName(m_config.deviceName());
    // Terminal type is the 5250 model identifier from the device type config
    QString termType = m_config.deviceType();
    if (termType.isEmpty()) {
        termType = (m_config.screenRows() > 24 || m_config.screenCols() > 80)
            ? QStringLiteral("IBM-3477-FC")
            : QStringLiteral("IBM-3179-2");
    }
    m_client->setTerminalType(termType);
    m_client->setCredentials(m_config.username(), m_config.password());
    m_client->setCodePage(m_config.codePage());
    m_client->setAllowInvalidCertificates(m_config.allowInvalidCertificates());
    m_client->setConnectTimeout(m_config.connectTimeoutSeconds() * 1000);
    m_client->setKeepaliveInterval(m_config.keepaliveIntervalSeconds() * 1000);
    m_client->setTlsCaCertificateFile(m_config.tlsCaCertificateFile());
    m_client->setTlsClientCertificate(m_config.tlsClientCertificateFile(),
                                      m_config.tlsClientKeyFile());

    connect(m_client, &tn5250::client::TN5250Client::connected, this, &Worker::connected);
    connect(m_client, &tn5250::client::TN5250Client::disconnected, this, &Worker::disconnected);
    connect(m_client, &tn5250::client::TN5250Client::errorOccurred, this, &Worker::onClientError);
    connect(m_client, &tn5250::client::TN5250Client::stateChanged, this, &Worker::onClientStateChanged);
    connect(m_client, &tn5250::client::TN5250Client::tlsDetailsReceived, this, &Worker::tlsDetailsReceived);
    connect(m_client, &tn5250::client::TN5250Client::deviceNameRequested, this, &Worker::deviceNameRequested);
    connect(m_client, &tn5250::client::TN5250Client::deviceConfirmed, this, &Worker::deviceConfirmed);
    connect(m_client, &tn5250::client::TN5250Client::dataReceived, this, &Worker::onClientData, Qt::QueuedConnection);

    logger::Logger::instance()->debug(
        QString("Session worker connecting to %1:%2 (TLS=%3)")
            .arg(m_config.hostname())
            .arg(m_config.port())
            .arg(m_config.useTLS())
    );
    m_client->connectToHost(m_config.hostname(), m_config.port(), m_config.useTLS());
}

void Worker::onClientStateChanged(tn5250::client::TN5250Client::ConnectionState state) {
    using State = tn5250::client::TN5250Client::ConnectionState;
    if (state == State::Connected) {
        m_everConnected = true;
        m_reconnectAttempt = 0;
    }
    emit stateChanged(state);
    if ((state == State::Disconnected || state == State::Error) && shouldAutoReconnect())
        scheduleReconnect();
}

void Worker::onClientError(const QString &error) {
    // While a reconnect is pending the drop is reported through the status
    // text instead of an error dialog per attempt. The client emits its
    // Error state before the error message, so the decision is already made.
    if (m_reconnectTimer && m_reconnectTimer->isActive()) {
        logger::Logger::instance()->warning(
            QString("[Worker] Connection lost (%1), reconnecting").arg(error));
        return;
    }
    emit errorOccurred(error);
}

bool Worker::shouldAutoReconnect() const {
    if (!m_config.autoReconnect() || m_stopping || !m_everConnected)
        return false;
    if (m_reconnectTimer && m_reconnectTimer->isActive())
        return false;
    const int maxAttempts = m_config.autoReconnectMaxAttempts();
    return maxAttempts == 0 || m_reconnectAttempt < maxAttempts;
}

void Worker::scheduleReconnect() {
    ++m_reconnectAttempt;
    const int delaySeconds = m_config.autoReconnectDelaySeconds();

    // Drop the dead client. We may be inside one of its signals, so only
    // detach and defer deletion; its destructor closes the socket.
    if (m_client) {
        disconnect(m_client, nullptr, this, nullptr);
        m_client->deleteLater();
        m_client = nullptr;
    }

    if (!m_reconnectTimer) {
        m_reconnectTimer = new QTimer(this);
        m_reconnectTimer->setSingleShot(true);
        connect(m_reconnectTimer, &QTimer::timeout, this, [this]() {
            if (m_stopping || m_client) return;
            logger::Logger::instance()->info(
                QString("[Worker] Reconnecting to %1:%2 (attempt %3)")
                    .arg(m_config.hostname()).arg(m_config.port()).arg(m_reconnectAttempt));
            createClientAndConnect();
        });
    }
    m_reconnectTimer->start(delaySeconds * 1000);
    emit reconnectScheduled(m_reconnectAttempt, m_config.autoReconnectMaxAttempts(), delaySeconds);
}

void Worker::stop() {
    m_stopping = true;
    if (m_reconnectTimer && m_reconnectTimer->isActive()) {
        // Cancelling a pending reconnect: there is no client left to report
        // the final state, so report it here.
        m_reconnectTimer->stop();
        emit stateChanged(tn5250::client::TN5250Client::ConnectionState::Disconnected);
    }
    // Disconnect logger before destroying client to prevent use-after-free
    // from DirectConnection signals arriving from other threads
    disconnect(logger::Logger::instance(), nullptr, this, nullptr);
    if (m_replayTimer) {
        m_replayTimer->stop();
        m_replayTimer->deleteLater();
        m_replayTimer = nullptr;
        m_replayRecords.clear();
        m_replayIndex = 0;
        emit stateChanged(tn5250::client::TN5250Client::ConnectionState::Disconnected);
        emit disconnected();
    }
    if (!m_client) {
        return;
    }
    // The client's own stateChanged/disconnected signals are cut off before
    // it disconnects, so report the user-requested disconnect here; otherwise
    // the tab keeps showing a connected session that drops all input.
    disconnect(m_client, nullptr, this, nullptr);
    m_client->disconnectFromHost();
    m_client->deleteLater();
    m_client = nullptr;
    emit stateChanged(tn5250::client::TN5250Client::ConnectionState::Disconnected);
    emit disconnected();
}

void Worker::sendInput(const QByteArray &data) {
    if (!m_client) {
        logger::Logger::instance()->warning("[Worker] sendInput: no client, dropping data");
        return;
    }
    // Outbound input carries field data (passwords included): size only.
    logger::Logger::instance()->debug(
        QString("[Worker] sendInput: %1 bytes").arg(data.size()));
    m_client->sendData(data);
}

void Worker::sendAttention() {
    if (!m_client) return;
    LOG_DEBUG("[Worker] sendAttention: GDS(flags=0x40, opcode=0, null)");
    m_client->sendGDS(0x40, 0x00, QByteArray());
}

void Worker::sendSystemRequest() {
    if (!m_client) return;
    LOG_DEBUG("[Worker] sendSystemRequest: GDS(flags=0x04, opcode=0, null)");
    m_client->sendGDS(0x04, 0x00, QByteArray());
}

void Worker::sendGDS(uint8_t flagsHi, uint8_t opcode, const QByteArray &payload) {
    if (!m_client) return;
    m_client->sendGDS(flagsHi, opcode, payload);
}

void Worker::onClientData(const QByteArray &data) {
    auto *log = logger::Logger::instance();
    if (log->logLevel() == logger::LogLevel::Debug) {
        // Describing the decoded orders can include their display characters.
        const auto *bytes = reinterpret_cast<const uint8_t *>(data.constData());
        const std::vector<uint8_t> buffer(bytes, bytes + data.size());
        tn5250::message::Message message;
        if (message.unmarshal(buffer)) {
            log->debug_with_prefix("[TN5250->Message]",
                QString("bytes=%1 opcode=%2 commands=%3")
                    .arg(data.size())
                    .arg(QString::fromStdString(message.opcode.description()))
                    .arg(message.commands.size()));
        } else {
            log->debug_with_prefix("[TN5250->Message]",
                QString("Could not parse a %1-byte record").arg(data.size()));
        }
    }

    emit appData(data);
}

void Worker::startReplay() {
    if (m_replayTimer) {
        return;
    }
    core::pcap::ReplaySession replay;
    QString err;
    if (!core::pcap::PcapReplayLoader::loadFile(m_config.replayPcapFile(), &replay, &err)) {
        logger::Logger::instance()->error(
            QString("[Worker] PCAP replay failed: %1").arg(err));
        emit errorOccurred(err);
        emit stateChanged(tn5250::client::TN5250Client::ConnectionState::Disconnected);
        return;
    }
    // Lost packets: tell the user where the replay skips a record
    for (const core::pcap::ReplayGap &gap : replay.gaps) {
        logger::Logger::instance()->warning(
            QString("[Worker] PCAP replay: %1 bytes missing from the capture at %2; "
                    "replay resumes at the next record boundary, and one screen "
                    "record is lost")
                .arg(gap.missingBytes)
                .arg(QDateTime::fromMSecsSinceEpoch(gap.timestampUsec / 1000, QTimeZone::utc())
                         .toString(Qt::ISODateWithMs)));
    }
    logger::Logger::instance()->debug(
        QString("[Worker] Replaying %1 records from %2 (server %3, client %4)")
            .arg(replay.records.size())
            .arg(m_config.replayPcapFile())
            .arg(replay.serverEndpoint)
            .arg(replay.clientEndpoint));

    m_replayRecords = replay.records;
    m_replayIndex = 0;
    emit stateChanged(tn5250::client::TN5250Client::ConnectionState::Connected);
    emit connected();

    m_replayTimer = new QTimer(this);
    m_replayTimer->setSingleShot(true);
    connect(m_replayTimer, &QTimer::timeout, this, &Worker::onReplayTick);
    m_replayTimer->start(kReplayInitialDelayMs);
}

void Worker::onReplayTick() {
    if (m_replayIndex >= m_replayRecords.size()) {
        return;
    }
    const QByteArray data = m_replayRecords[m_replayIndex].data;
    const qint64 tsUsec = m_replayRecords[m_replayIndex].timestampUsec;
    m_replayIndex++;

    if (m_replayIndex < m_replayRecords.size()) {
        // Capture timestamps are not trusted: the step is bounded by qBound
        // below, so an overflowing difference only needs to stay defined
        qint64 deltaUsec = 0;
        if (qSubOverflow(m_replayRecords[m_replayIndex].timestampUsec, tsUsec, &deltaUsec))
            deltaUsec = std::numeric_limits<qint64>::max();
        const qint64 deltaMs = deltaUsec / 1000;
        m_replayTimer->start(
            static_cast<int>(qBound(kReplayMinStepMs, deltaMs, kReplayMaxStepMs)));
    }

    onClientData(data);

    if (m_replayIndex >= m_replayRecords.size()) {
        logger::Logger::instance()->debug("[Worker] Replay finished");
        emit replayFinished();
    }
}

} // namespace tn5250::session
