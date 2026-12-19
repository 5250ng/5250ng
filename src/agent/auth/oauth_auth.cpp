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

#include "oauth_auth.h"
#include "oauth_flow.h"
#include "token_storage.h"
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QTimer>
#include <QUrl>
#include <limits>

namespace agent {

// One timed refresh process for an account, shared by every open agent tab.
class OAuthRefreshSession : public QObject,
                            public std::enable_shared_from_this<OAuthRefreshSession> {
  public:
    static std::shared_ptr<OAuthRefreshSession> forClient(OAuthAuth *client) {
        static QHash<QString, std::weak_ptr<OAuthRefreshSession>> sessions;
        auto &entry = sessions[client->m_providerId];
        auto session = entry.lock();
        if (!session || !session->matches(*client)) {
            session = std::make_shared<OAuthRefreshSession>(*client);
            entry = session;
        }
        session->m_clients.append(QPointer<OAuthAuth>(client));
        return session;
    }

    explicit OAuthRefreshSession(const OAuthAuth &client)
        : m_config(client.m_config), m_providerId(client.m_providerId),
          m_accessToken(client.m_accessToken), m_refreshToken(client.m_refreshToken),
          m_expiresAt(client.m_expiresAt) {
        m_timer.setSingleShot(true);
        connect(&m_timer, &QTimer::timeout, this, [this] {
            m_retryPending = false;
            refresh();
        });
        scheduleRefresh();
    }

    void removeClient(OAuthAuth *client) {
        m_clients.removeAll(QPointer<OAuthAuth>(client));
    }

    bool canRefresh() const { return !m_needsSignIn; }

    void requestRefresh() {
        if (m_reply || m_retryPending || m_needsSignIn)
            return;
        m_retryCount = 0;
        refresh();
    }

  private:
    bool matches(const OAuthAuth &client) const {
        return m_config.sameTokenTarget(client.m_config) &&
            m_accessToken == client.m_accessToken && m_refreshToken == client.m_refreshToken;
    }

    bool tokensAreCurrent() const {
        QString access, refresh;
        QDateTime expiry;
        OAuthConfig binding;
        return TokenStorage::instance().loadTokens(m_providerId, access, refresh, expiry, &binding) &&
            access == m_accessToken && refresh == m_refreshToken &&
            (!binding.hasTokenTarget() || binding.sameTokenTarget(m_config));
    }

    void scheduleRefresh() {
        constexpr qint64 earliest = 10000;
        const qint64 untilExpiry = QDateTime::currentDateTimeUtc().msecsTo(m_expiresAt);
        const qint64 next = qMax(untilExpiry - 60000, earliest);
        m_timer.start(static_cast<int>(qMin(next, qint64(std::numeric_limits<int>::max()))));
    }

    void reportFailure(const QString &detail, bool permanent) {
        m_needsSignIn = permanent;
        const auto clients = m_clients;
        for (const auto &client : clients) {
            if (client && client->m_refreshSession.get() == this)
                emit client->authenticationFailed(detail);
        }
    }

    void refresh() {
        const auto lifetime = shared_from_this();
        if (m_reply || m_needsSignIn)
            return;
        m_timer.stop();
        if (!tokensAreCurrent()) {
            reportFailure("The stored OAuth credentials have changed.", true);
            return;
        }

        QNetworkRequest request(QUrl(m_config.tokenEndpoint));
        request.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);
        request.setTransferTimeout(15000);
        const QByteArray form = "grant_type=refresh_token&refresh_token=" + QUrl::toPercentEncoding(m_refreshToken)
            + "&client_id=" + QUrl::toPercentEncoding(m_config.clientId);
        auto *reply = m_network.post(request, form);
        m_reply = reply;

        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            const auto lifetime = shared_from_this();
            m_reply = nullptr;
            reply->deleteLater();
            if (!tokensAreCurrent()) {
                reportFailure("The stored OAuth credentials have changed.", true);
                return;
            }

            const auto response = QJsonDocument::fromJson(reply->readAll()).object();
            if (reply->error() != QNetworkReply::NoError) {
                handleNetworkFailure(reply, response);
                return;
            }

            const QString accessToken = response["access_token"].toString();
            if (accessToken.isEmpty()) {
                reportFailure("The OAuth provider returned no access token.", true);
                return;
            }

            m_accessToken = accessToken;
            m_refreshToken = response["refresh_token"].toString(m_refreshToken);
            m_expiresAt = QDateTime::currentDateTimeUtc().addSecs(response["expires_in"].toInt(3600));
            TokenStorage::instance().saveTokens(m_providerId, m_accessToken, m_refreshToken, m_expiresAt, &m_config);
            m_retryCount = 0;
            scheduleRefresh();
            const auto clients = m_clients;
            for (const auto &client : clients) {
                if (client && client->m_refreshSession.get() == this) {
                    client->m_accessToken = m_accessToken;
                    client->m_refreshToken = m_refreshToken;
                    client->m_expiresAt = m_expiresAt;
                    emit client->tokenRefreshed();
                }
            }
        });
    }

    void handleNetworkFailure(QNetworkReply *reply, const QJsonObject &response) {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto code = reply->error();
        const bool transient = status == 429 || status >= 500 ||
            code == QNetworkReply::ConnectionRefusedError || code == QNetworkReply::RemoteHostClosedError ||
            code == QNetworkReply::HostNotFoundError || code == QNetworkReply::TimeoutError ||
            code == QNetworkReply::TemporaryNetworkFailureError || code == QNetworkReply::OperationCanceledError;
        if (transient && m_retryCount < 3) {
            int delay = 1000 << m_retryCount++;
            bool secondsValid = false;
            const int seconds = reply->rawHeader("Retry-After").toInt(&secondsValid);
            if (secondsValid && seconds > 0)
                delay = qMax(delay, qMin(seconds, 60) * 1000);
            m_retryPending = true;
            m_timer.start(delay);
            return;
        }

        QString detail = response["error_description"].toString();
        if (detail.isEmpty())
            detail = response["error"].toString();
        if (detail.isEmpty())
            detail = reply->errorString();
        reportFailure("OAuth token refresh failed: " + detail, !transient);
    }

    OAuthConfig m_config;
    QString m_providerId;
    QString m_accessToken;
    QString m_refreshToken;
    QDateTime m_expiresAt;
    QList<QPointer<OAuthAuth>> m_clients;
    QNetworkAccessManager m_network;
    QTimer m_timer;
    QNetworkReply *m_reply = nullptr;
    int m_retryCount = 0;
    bool m_retryPending = false;
    bool m_needsSignIn = false;
};

OAuthAuth::OAuthAuth(const OAuthConfig &config, const QString &providerId, QObject *parent)
    : AuthMethod(parent), m_config(config), m_providerId(providerId) {
    connect(&TokenStorage::instance(), &TokenStorage::signedOut, this, [this](const QString &id) {
        if (id != m_providerId)
            return;
        m_accessToken.clear();
        m_expiresAt = QDateTime();
        stopRefreshing();
    });
}

OAuthAuth::~OAuthAuth() {
    stopRefreshing();
}

bool OAuthAuth::isAuthenticated() const {
    return !m_accessToken.isEmpty() && QDateTime::currentDateTimeUtc() < m_expiresAt;
}

void OAuthAuth::applyAuth(QNetworkRequest &request) {
    if (isAuthenticated())
        request.setRawHeader("Authorization", ("Bearer " + m_accessToken).toUtf8());
}

void OAuthAuth::authenticate() {
    auto *flow = new OAuthFlow(m_config, this);

    connect(flow, &OAuthFlow::flowCompleted, this,
            [this, flow](const QString &accessToken, const QString &refreshToken, int expiresIn) {
                onTokensReceived(accessToken, refreshToken, expiresIn);
                emit authenticationSucceeded();
                flow->deleteLater();
            });

    connect(flow, &OAuthFlow::flowFailed, this,
            [this, flow](const QString &error) {
                emit authenticationFailed(error);
                flow->deleteLater();
            });

    flow->start();
}

void OAuthAuth::logout() {
    TokenStorage::instance().signOut(m_providerId);
}

void OAuthAuth::loadFromStorage(bool enableRefresh) {
    stopRefreshing();
    m_expiresAt = QDateTime();
    OAuthConfig binding;
    const bool loaded = TokenStorage::instance().loadTokens(
        m_providerId, m_accessToken, m_refreshToken, m_expiresAt, &binding);
    if (binding.hasTokenTarget() && !binding.sameTokenTarget(m_config)) {
        m_accessToken.clear();
        m_refreshToken.clear();
        m_expiresAt = QDateTime();
        return;
    }
    if (loaded && enableRefresh && !m_refreshToken.isEmpty())
        m_refreshSession = OAuthRefreshSession::forClient(this);
}

void OAuthAuth::stopRefreshing() {
    if (m_refreshSession) {
        m_refreshSession->removeClient(this);
        m_refreshSession.reset();
    }
    m_refreshToken.clear();
}

bool OAuthAuth::canRefresh() const {
    return m_refreshSession && m_refreshSession->canRefresh();
}

bool OAuthAuth::usesStoredCredentialsFor(const OAuthConfig &config) const {
    if (m_accessToken.isEmpty() || !m_config.sameTokenTarget(config))
        return false;
    QString access, refresh;
    QDateTime expiry;
    OAuthConfig binding;
    TokenStorage::instance().loadTokens(m_providerId, access, refresh, expiry, &binding);
    return access == m_accessToken && refresh == m_refreshToken &&
        (!binding.hasTokenTarget() || binding.sameTokenTarget(config));
}

void OAuthAuth::refreshAccessToken() {
    if (canRefresh())
        m_refreshSession->requestRefresh();
    else
        emit authenticationFailed("No refresh token is available. Sign in again.");
}

void OAuthAuth::onTokensReceived(const QString &accessToken, const QString &refreshToken,
                                 int expiresIn) {
    stopRefreshing();
    m_accessToken = accessToken;
    m_refreshToken = refreshToken;
    m_expiresAt = QDateTime::currentDateTimeUtc().addSecs(expiresIn);
    TokenStorage::instance().saveTokens(m_providerId, m_accessToken, m_refreshToken, m_expiresAt, &m_config);
}

} // namespace agent
