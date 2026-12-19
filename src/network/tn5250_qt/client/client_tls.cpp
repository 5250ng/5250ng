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

#include "client.h"
#include "logger/logger.h"

#include "core/regular_file.h"

#ifdef HAVE_QT6_SSL
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslSocket>
#endif

namespace tn5250::client {

using telnet::TelnetCommand;
using telnet::TelnetOption;

#ifdef HAVE_QT6_SSL
namespace {

QByteArray readTlsFile(const QString &path) {
    constexpr qint64 maxTlsFileSize = 16 * 1024 * 1024;
    QFile file(path);
    const bool opened = path.startsWith(QLatin1String(":/"))
        ? file.open(QIODevice::ReadOnly)
        : core::openRegularFileForRead(file) == core::RegularFileOpenResult::Opened;
    if (!opened)
        return {};
    const QByteArray data = file.read(maxTlsFileSize + 1);
    if (file.error() != QFileDevice::NoError || data.size() > maxTlsFileSize)
        return {};
    return data;
}

QList<QSslCertificate> loadCertificates(const QString &path) {
    const QByteArray data = readTlsFile(path);
    if (data.isEmpty())
        return {};
    auto certs = QSslCertificate::fromData(data, QSsl::Pem);
    if (certs.isEmpty())
        certs = QSslCertificate::fromData(data, QSsl::Der);
    return certs;
}

QSslKey loadPrivateKey(const QString &path) {
    const QByteArray data = readTlsFile(path);
    if (data.isEmpty())
        return {};
    for (QSsl::EncodingFormat format : {QSsl::Pem, QSsl::Der}) {
        for (QSsl::KeyAlgorithm algorithm : {QSsl::Rsa, QSsl::Ec, QSsl::Dsa}) {
            QSslKey key(data, algorithm, format, QSsl::PrivateKey);
            if (!key.isNull())
                return key;
        }
    }
    return QSslKey();
}

} // namespace
#endif

bool TN5250Client::applyTlsFiles(QString *error) {
#ifdef HAVE_QT6_SSL
    if (!m_sslSocket)
        return true;
    if (m_tlsCaCertificateFile.isEmpty() && m_tlsClientCertificateFile.isEmpty())
        return true;

    QSslConfiguration conf = m_sslSocket->sslConfiguration();
    if (!m_tlsCaCertificateFile.isEmpty()) {
        const QList<QSslCertificate> cas = loadCertificates(m_tlsCaCertificateFile);
        if (cas.isEmpty()) {
            *error = QString("Cannot load CA certificate file: %1").arg(m_tlsCaCertificateFile);
            return false;
        }
        conf.addCaCertificates(cas);
    }
    if (!m_tlsClientCertificateFile.isEmpty()) {
        const QList<QSslCertificate> certs = loadCertificates(m_tlsClientCertificateFile);
        if (certs.isEmpty()) {
            *error = QString("Cannot load client certificate file: %1")
                         .arg(m_tlsClientCertificateFile);
            return false;
        }
        const QString keyPath = m_tlsClientKeyFile.isEmpty() ? m_tlsClientCertificateFile
                                                             : m_tlsClientKeyFile;
        const QSslKey key = loadPrivateKey(keyPath);
        if (key.isNull()) {
            *error = QString("Cannot load the client private key from %1 "
                             "(passphrase-protected keys are not supported)").arg(keyPath);
            return false;
        }
        // Any further certificates in the file form the chain sent to the host
        conf.setLocalCertificateChain(certs);
        conf.setPrivateKey(key);
    }
    m_sslSocket->setSslConfiguration(conf);
#else
    Q_UNUSED(error);
#endif
    return true;
}

} // namespace tn5250::client
