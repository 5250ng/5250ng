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

#include "ibmrseed.h"
#include "core/ebcdic.h"
#include "logger/logger.h"
#include <QCryptographicHash>
#include <QStringConverter>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/provider.h>
#include <openssl/rand.h>

namespace tn5250::client {

namespace {

QByteArray utf16BigEndian(QStringView value) {
    QStringEncoder encoder(QStringConverter::Utf16BE);
    return encoder(value);
}

// JTOpen trims these characters from SHA-1 passwords before hashing.
QStringView trimSha1Password(QStringView password) {
    while (!password.isEmpty()) {
        const auto last = password.back().unicode();
        if (last != 0 && last != 0x20 && last != 0x3000)
            break;
        password.chop(1);
    }
    return password;
}

QByteArray level4Token(const QString &paddedId, const QString &password) {
    // IBM JTOpen derives the salt from UTF-16BE, then supplies the password
    // as characters to Java's PBKDF2WithHmacSHA512 (UTF-8 in the JDK).
    QCryptographicHash saltHash(QCryptographicHash::Sha256);
    saltHash.addData(utf16BigEndian(paddedId));
    QByteArray tail = utf16BigEndian(password.right(4).leftJustified(4));
    saltHash.addData(tail);
    OPENSSL_cleanse(tail.data(), tail.size());
    const auto salt = saltHash.result();

    auto encoded = password.toUtf8();
    QByteArray token(64, '\0');
    const int success = PKCS5_PBKDF2_HMAC(encoded.constData(), int(encoded.size()),
        reinterpret_cast<const unsigned char *>(salt.constData()), int(salt.size()),
        10022, EVP_sha512(), int(token.size()), reinterpret_cast<unsigned char *>(token.data()));
    OPENSSL_cleanse(encoded.data(), encoded.size());
    if (success == 1)
        return token;
    OPENSSL_cleanse(token.data(), token.size());
    return {};
}

} // namespace

// OpenSSL 3.0 moved DES to the "legacy" provider.
// Load it once so EVP_des_ecb / EVP_des_cbc work.
static bool ensureLegacyProvider() {
    static bool loaded = [] {
        OSSL_PROVIDER *legacy = OSSL_PROVIDER_load(nullptr, "legacy");
        OSSL_PROVIDER *deflt = OSSL_PROVIDER_load(nullptr, "default");
        return legacy != nullptr && deflt != nullptr;
    }();
    return loaded;
}

QByteArray IBMRSeed::encryptPassword(const QString &userId,
                                     const QString &password,
                                     const QByteArray &serverSeed,
                                     const QByteArray &clientSeed) {
    core::CodePage cp(core::CodePage::ID::CP037);
    return encryptPassword(userId, password, serverSeed, clientSeed, cp);
}

QByteArray IBMRSeed::encryptPassword(const QString &userId,
                                     const QString &password,
                                     const QByteArray &serverSeed,
                                     const QByteArray &clientSeed,
                                     const core::CodePage &cp) {
    if (serverSeed.size() != 8 || clientSeed.size() != 8) {
        logger::Logger::instance()->error(
            "[IBMRSEED]: Invalid seed size (expected 8 bytes each)");
        return {};
    }

    // Steps 1-4: PW_TOKEN from the 10-byte user ID and password
    QByteArray pwToken = passwordToken(padUserIdEBCDIC(userId, 10, cp),
                                       padPasswordEBCDIC(password, cp));
    if (pwToken.isEmpty()) {
        logger::Logger::instance()->error("[IBMRSEED]: DES-ECB encrypt failed");
        return {};
    }

    // Step 5: PWSEQs = 1 (8 bytes big-endian)
    QByteArray pwseqs(8, '\0');
    pwseqs[7] = 0x01;

    // Step 6: RDrSEQ = serverSeed + PWSEQs (big-endian addition)
    QByteArray rdrseq = addBigEndian8(serverSeed, pwseqs);

    // Step 7: Build 40-byte block and DES-CBC encrypt
    // Pad userID to 16 bytes (two 8-byte halves) for XOR with RDrSEQ
    // (an IBM i user ID has at most 10 characters)
    QByteArray userId16 = padUserIdEBCDIC(userId.left(10), 16, cp);
    QByteArray userPart1 = userId16.left(8);
    QByteArray userPart2 = userId16.mid(8, 8);

    // XOR each user ID part with RDrSEQ
    QByteArray xorPart1(8, '\0');
    QByteArray xorPart2(8, '\0');
    for (int i = 0; i < 8; ++i) {
        xorPart1[i] = static_cast<char>(
            static_cast<uint8_t>(userPart1[i]) ^
            static_cast<uint8_t>(rdrseq[i]));
        xorPart2[i] = static_cast<char>(
            static_cast<uint8_t>(userPart2[i]) ^
            static_cast<uint8_t>(rdrseq[i]));
    }

    // 40-byte plaintext block
    QByteArray block;
    block.append(rdrseq);      // 8 bytes
    block.append(clientSeed);  // 8 bytes
    block.append(xorPart1);    // 8 bytes
    block.append(xorPart2);    // 8 bytes
    block.append(pwseqs);      // 8 bytes

    QByteArray iv(8, '\0'); // IV = all zeros
    QByteArray ciphertext = desCbcEncrypt(pwToken, iv, block);
    if (ciphertext.size() < 40) {
        logger::Logger::instance()->error("[IBMRSEED]: DES-CBC encrypt failed");
        return {};
    }

    // PW_SUB = last 8 bytes of ciphertext
    QByteArray pwSub = ciphertext.right(8);

    logger::Logger::instance()->debug(
        QString("[IBMRSEED]: Encrypted password (PW_SUB, %1 bytes)").arg(pwSub.size()));

    return pwSub;
}

QByteArray IBMRSeed::passwordToken(const QByteArray &userId10, const QByteArray &password10) {
    if (userId10.size() != 10 || password10.size() != 10)
        return {};
    auto blankLength = [](const QByteArray &b) {
        int n = 0;
        while (n < b.size() && static_cast<uint8_t>(b[n]) != 0x40)
            ++n;
        return n;
    };

    // Fold user ID characters 9 and 10 into the first eight, two bits each
    QByteArray user = userId10.left(8);
    if (blankLength(userId10) > 8) {
        const uint8_t u8 = static_cast<uint8_t>(userId10[8]);
        const uint8_t u9 = static_cast<uint8_t>(userId10[9]);
        const uint8_t fold[8] = {
            uint8_t(u8 & 0xC0), uint8_t((u8 & 0x30) << 2), uint8_t((u8 & 0x0C) << 4),
            uint8_t((u8 & 0x03) << 6), uint8_t(u9 & 0xC0), uint8_t((u9 & 0x30) << 2),
            uint8_t((u9 & 0x0C) << 4), uint8_t((u9 & 0x03) << 6)};
        for (int i = 0; i < 8; ++i)
            user[i] = static_cast<char>(static_cast<uint8_t>(user[i]) ^ fold[i]);
    }

    // One token per 8-byte password half (the second blank padded). The
    // password ends at its first blank, as in JTOpen's ebcdicStrLen.
    auto tokenFor = [&user](const QByteArray &half) {
        return desEcbEncrypt(leftShift1(xorWith55(half)), user);
    };
    const int pwLength = blankLength(password10);
    QByteArray password = password10.left(pwLength);
    password.append(QByteArray(10 - pwLength, '\x40'));
    QByteArray token = tokenFor(password.left(8));
    if (pwLength > 8 && !token.isEmpty()) {
        const QByteArray second = tokenFor(password.mid(8, 2) + QByteArray(6, '\x40'));
        if (second.isEmpty())
            return {};
        for (int i = 0; i < 8; ++i)
            token[i] = static_cast<char>(static_cast<uint8_t>(token[i]) ^ static_cast<uint8_t>(second[i]));
    }
    return token;
}

QByteArray IBMRSeed::substitutePassword(PasswordSubstitute method, const QString &userId,
                                      const QString &password, const QByteArray &serverSeed,
                                      const QByteArray &clientSeed, const core::CodePage &cp) {
    if (userId.isEmpty() || userId.size() > 10 || password.isEmpty() || password.size() > 128 ||
        password.startsWith(QLatin1Char('*')) || serverSeed.size() != 8 || clientSeed.size() != 8)
        return {};

    if (method == PasswordSubstitute::Des) {
        if (password.size() > 10)
            return {};
        return encryptPassword(userId, password, serverSeed, clientSeed, cp);
    }
    if (method != PasswordSubstitute::Sha1 && method != PasswordSubstitute::Sha512)
        return {};

    const QString paddedId = userId.toUpper().leftJustified(10);
    const QByteArray id = utf16BigEndian(paddedId);
    const bool sha1 = method == PasswordSubstitute::Sha1;
    QByteArray token;
    if (sha1) {
        // RFC 4777 §5.2.
        const auto passwordText = trimSha1Password(password);
        if (passwordText.isEmpty())
            return {};
        auto encoded = utf16BigEndian(passwordText);
        QCryptographicHash tokenHash(QCryptographicHash::Sha1);
        tokenHash.addData(id);
        tokenHash.addData(encoded);
        OPENSSL_cleanse(encoded.data(), encoded.size());
        token = tokenHash.result();
    } else {
        token = level4Token(paddedId, password);
        if (token.isEmpty())
            return {};
    }

    QCryptographicHash substitute(sha1 ? QCryptographicHash::Sha1 : QCryptographicHash::Sha512);
    substitute.addData(token);
    substitute.addData(serverSeed);
    substitute.addData(clientSeed);
    substitute.addData(id);
    constexpr char sequence[] = {0, 0, 0, 0, 0, 0, 0, 1};
    substitute.addData(QByteArrayView(sequence, sizeof(sequence)));
    OPENSSL_cleanse(token.data(), token.size());
    return substitute.result();
}

QByteArray IBMRSeed::generateClientSeed() {
    QByteArray seed(8, '\0');
    return RAND_bytes(reinterpret_cast<unsigned char *>(seed.data()), int(seed.size())) == 1
        ? seed : QByteArray();
}

QByteArray IBMRSeed::escapeNewEnviron(const QByteArray &data) {
    QByteArray escaped;
    escaped.reserve(data.size() * 2);
    for (int i = 0; i < data.size(); ++i) {
        uint8_t b = static_cast<uint8_t>(data[i]);
        // RFC 1572: escape VAR(0x00), VALUE(0x01), ESC(0x02) and
        // USERVAR(0x03) by prefixing with ESC(0x02). A data IAC(0xFF) inside
        // the subnegotiation is doubled instead (RFC 855); behind ESC it is
        // still a bare IAC, and IBM i then falls back to a VT100 session.
        if (b <= 0x03) {
            escaped.append(static_cast<char>(0x02)); // ESC
        } else if (b == 0xFF) {
            escaped.append(static_cast<char>(0xFF)); // IAC
        }
        escaped.append(data[i]);
    }
    return escaped;
}

QByteArray IBMRSeed::padPasswordEBCDIC(const QString &password) {
    core::CodePage cp(core::CodePage::ID::CP037);
    return padPasswordEBCDIC(password, cp);
}

QByteArray IBMRSeed::padPasswordEBCDIC(const QString &password, const core::CodePage &cp) {
    // Convert to uppercase, then to EBCDIC, pad/truncate to 10 bytes with 0x40
    QString upper = password.toUpper();
    QByteArray ebcdic = cp.fromUnicode(upper);

    // Truncate to 10 or pad with EBCDIC space (0x40)
    if (ebcdic.size() > 10) {
        ebcdic.truncate(10);
    }
    while (ebcdic.size() < 10) {
        ebcdic.append(static_cast<char>(0x40));
    }
    return ebcdic;
}

QByteArray IBMRSeed::xorWith55(const QByteArray &data) {
    QByteArray result(data.size(), '\0');
    for (int i = 0; i < data.size(); ++i) {
        result[i] = static_cast<char>(
            static_cast<uint8_t>(data[i]) ^ 0x55);
    }
    return result;
}

QByteArray IBMRSeed::leftShift1(const QByteArray &data) {
    if (data.size() != 8) return data;

    QByteArray result(8, '\0');
    for (int i = 0; i < 7; ++i) {
        result[i] = static_cast<char>(
            (static_cast<uint8_t>(data[i]) << 1) |
            (static_cast<uint8_t>(data[i + 1]) >> 7));
    }
    result[7] = static_cast<char>(
        static_cast<uint8_t>(data[7]) << 1);
    return result;
}

QByteArray IBMRSeed::desEcbEncrypt(const QByteArray &key,
                                   const QByteArray &plaintext) {
    if (key.size() != 8 || plaintext.size() != 8) return {};
    ensureLegacyProvider();

    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return {};

    QByteArray out(16, '\0'); // 8 bytes + possible padding
    int outLen = 0, finalLen = 0;

    if (EVP_EncryptInit_ex(ctx, EVP_des_ecb(), nullptr,
                           reinterpret_cast<const unsigned char *>(key.constData()),
                           nullptr) != 1) {
        EVP_CIPHER_CTX_free(ctx);
        return {};
    }
    EVP_CIPHER_CTX_set_padding(ctx, 0); // No padding

    if (EVP_EncryptUpdate(ctx, reinterpret_cast<unsigned char *>(out.data()),
                          &outLen,
                          reinterpret_cast<const unsigned char *>(plaintext.constData()),
                          8) != 1) {
        EVP_CIPHER_CTX_free(ctx);
        return {};
    }

    if (EVP_EncryptFinal_ex(ctx,
                            reinterpret_cast<unsigned char *>(out.data()) + outLen,
                            &finalLen) != 1) {
        EVP_CIPHER_CTX_free(ctx);
        return {};
    }

    EVP_CIPHER_CTX_free(ctx);
    out.truncate(outLen + finalLen);
    return out;
}

QByteArray IBMRSeed::desCbcEncrypt(const QByteArray &key,
                                   const QByteArray &iv,
                                   const QByteArray &plaintext) {
    if (key.size() != 8 || iv.size() != 8) return {};
    if (plaintext.size() % 8 != 0) return {};
    ensureLegacyProvider();

    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return {};

    QByteArray out(plaintext.size() + 16, '\0');
    int outLen = 0, finalLen = 0;

    if (EVP_EncryptInit_ex(ctx, EVP_des_cbc(), nullptr,
                           reinterpret_cast<const unsigned char *>(key.constData()),
                           reinterpret_cast<const unsigned char *>(iv.constData())) != 1) {
        EVP_CIPHER_CTX_free(ctx);
        return {};
    }
    EVP_CIPHER_CTX_set_padding(ctx, 0);

    if (EVP_EncryptUpdate(ctx, reinterpret_cast<unsigned char *>(out.data()),
                          &outLen,
                          reinterpret_cast<const unsigned char *>(plaintext.constData()),
                          plaintext.size()) != 1) {
        EVP_CIPHER_CTX_free(ctx);
        return {};
    }

    if (EVP_EncryptFinal_ex(ctx,
                            reinterpret_cast<unsigned char *>(out.data()) + outLen,
                            &finalLen) != 1) {
        EVP_CIPHER_CTX_free(ctx);
        return {};
    }

    EVP_CIPHER_CTX_free(ctx);
    out.truncate(outLen + finalLen);
    return out;
}

QByteArray IBMRSeed::padUserIdEBCDIC(const QString &userId, int len) {
    core::CodePage cp(core::CodePage::ID::CP037);
    return padUserIdEBCDIC(userId, len, cp);
}

QByteArray IBMRSeed::padUserIdEBCDIC(const QString &userId, int len, const core::CodePage &cp) {
    // Convert to uppercase, then to EBCDIC, pad/truncate to len bytes with 0x40
    QString upper = userId.toUpper();
    QByteArray ebcdic = cp.fromUnicode(upper);

    if (ebcdic.size() > len) {
        ebcdic.truncate(len);
    }
    while (ebcdic.size() < len) {
        ebcdic.append(static_cast<char>(0x40));
    }
    return ebcdic;
}

QByteArray IBMRSeed::addBigEndian8(const QByteArray &a, const QByteArray &b) {
    if (a.size() != 8 || b.size() != 8) return a;

    QByteArray result(8, '\0');
    uint16_t carry = 0;
    for (int i = 7; i >= 0; --i) {
        uint16_t sum = static_cast<uint8_t>(a[i]) +
                       static_cast<uint8_t>(b[i]) + carry;
        result[i] = static_cast<char>(sum & 0xFF);
        carry = sum >> 8;
    }
    return result;
}

} // namespace tn5250::client
