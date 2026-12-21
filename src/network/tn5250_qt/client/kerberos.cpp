// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "kerberos.h"
#include <QScopeGuard>
#include <QUrl>

#if defined(Q_OS_WIN)
#define SECURITY_WIN32
#include <windows.h>
#include <security.h>
#elif defined(HAVE_GSSAPI)
#if defined(Q_OS_MACOS)
#include <GSS/gssapi.h>
#else
#include <gssapi/gssapi.h>
#endif
#endif

namespace tn5250::client {

bool kerberosAvailable() {
#if defined(Q_OS_WIN) || defined(HAVE_GSSAPI)
    return true;
#else
    return false;
#endif
}

QByteArray kerberosServiceTicket(const QString &hostname) {
#if defined(Q_OS_WIN) || defined(HAVE_GSSAPI)
    constexpr int maxTicketBytes = 16384; // RFC 4777 section 6
    const QByteArray host = QUrl::toAce(hostname).toLower();
    if (host.isEmpty())
        return {};
#endif

#if defined(Q_OS_WIN)
    CredHandle credentials;
    TimeStamp expiry;
    wchar_t package[] = L"Kerberos";
    if (AcquireCredentialsHandleW(nullptr, package, SECPKG_CRED_OUTBOUND, nullptr,
                                  nullptr, nullptr, nullptr, &credentials, &expiry) != SEC_E_OK)
        return {};
    const auto releaseCredentials = qScopeGuard([&] { FreeCredentialsHandle(&credentials); });

    std::wstring principal = (QStringLiteral("krbsvr400/") + QString::fromLatin1(host)).toStdWString();
    SecBuffer token{0, SECBUFFER_TOKEN, nullptr};
    SecBufferDesc output{SECBUFFER_VERSION, 1, &token};
    unsigned long flags = 0;
    CtxtHandle context;
    const auto status = InitializeSecurityContextW(&credentials, nullptr, principal.data(),
        ISC_REQ_CONNECTION | ISC_REQ_ALLOCATE_MEMORY, 0, SECURITY_NATIVE_DREP, nullptr,
        0, &context, &output, &flags, &expiry);
    const auto releaseToken = qScopeGuard([&] {
        if (token.pvBuffer)
            FreeContextBuffer(token.pvBuffer);
    });
    if (status != SEC_E_OK && status != SEC_I_CONTINUE_NEEDED)
        return {};
    const auto releaseContext = qScopeGuard([&] { DeleteSecurityContext(&context); });
    if (!token.pvBuffer || token.cbBuffer > maxTicketBytes)
        return {};
    return QByteArray(static_cast<const char *>(token.pvBuffer), token.cbBuffer);
#elif defined(HAVE_GSSAPI)
    QByteArray principal = "krbsvr400@" + host;
    gss_buffer_desc input{size_t(principal.size()), principal.data()};
    gss_name_t server = GSS_C_NO_NAME;
    OM_uint32 minor = 0;
    if (GSS_ERROR(gss_import_name(&minor, &input, GSS_C_NT_HOSTBASED_SERVICE, &server)))
        return {};
    const auto releaseName = qScopeGuard([&] { gss_release_name(&minor, &server); });

    // Kerberos V5 (1.2.840.113554.1.2.2), without SPNEGO or credential delegation.
    unsigned char oidBytes[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x12, 0x01, 0x02, 0x02};
    gss_OID_desc mechanism{sizeof(oidBytes), oidBytes};
    gss_ctx_id_t context = GSS_C_NO_CONTEXT;
    gss_buffer_desc token = GSS_C_EMPTY_BUFFER;
    const auto releaseContext = qScopeGuard([&] {
        gss_release_buffer(&minor, &token);
        if (context != GSS_C_NO_CONTEXT)
            gss_delete_sec_context(&minor, &context, GSS_C_NO_BUFFER);
    });
    const auto status = gss_init_sec_context(&minor, GSS_C_NO_CREDENTIAL, &context, server,
        &mechanism, 0, 0, GSS_C_NO_CHANNEL_BINDINGS, GSS_C_NO_BUFFER, nullptr, &token, nullptr, nullptr);
    if (GSS_ERROR(status) || !token.value || token.length > maxTicketBytes)
        return {};
    return QByteArray(static_cast<const char *>(token.value), qsizetype(token.length));
#else
    return {};
#endif
}

} // namespace tn5250::client
