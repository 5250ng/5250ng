// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "legacy_des.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/provider.h>

#include <cstring>
#include <limits>
#include <memory>

namespace core {
namespace {

constexpr int kDesBlockSize = 8;

QByteArray encryptDes(const EVP_CIPHER *cipher, const QByteArray &key,
                      const QByteArray &plaintext, const unsigned char *iv) {
    if (key.size() != kDesBlockSize ||
        plaintext.size() > std::numeric_limits<int>::max() - kDesBlockSize)
        return {};

    // Explicit provider configuration can disable automatic loading of default.
    static const bool defaultAvailable = OSSL_PROVIDER_available(nullptr, "default") ||
        OSSL_PROVIDER_load(nullptr, "default") != nullptr;
    if (!defaultAvailable)
        return {};

    const std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>
        ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    if (!ctx)
        return {};

    // EDE with three copies of the key produces the original single-DES
    // ciphertext. The default provider supplies EDE without loading legacy.dll.
    unsigned char repeatedKey[3 * kDesBlockSize];
    for (int i = 0; i < 3; ++i)
        std::memcpy(repeatedKey + i * kDesBlockSize, key.constData(), kDesBlockSize);

    const int initialized = EVP_EncryptInit_ex(ctx.get(), cipher, nullptr, repeatedKey, iv);
    OPENSSL_cleanse(repeatedKey, sizeof(repeatedKey));
    if (initialized != 1 || EVP_CIPHER_CTX_set_padding(ctx.get(), 0) != 1)
        return {};

    QByteArray ciphertext(plaintext.size() + kDesBlockSize, '\0');
    auto *output = reinterpret_cast<unsigned char *>(ciphertext.data());
    int size = 0;
    int tail = 0;
    if (EVP_EncryptUpdate(ctx.get(), output, &size,
                          reinterpret_cast<const unsigned char *>(plaintext.constData()),
                          static_cast<int>(plaintext.size())) != 1 ||
        EVP_EncryptFinal_ex(ctx.get(), output + size, &tail) != 1)
        return {};
    ciphertext.truncate(size + tail);
    return ciphertext;
}

} // namespace

QByteArray desEcbEncrypt(const QByteArray &key, const QByteArray &block) {
    if (block.size() != kDesBlockSize)
        return {};
    return encryptDes(EVP_des_ede3_ecb(), key, block, nullptr);
}

QByteArray desCbcEncrypt(const QByteArray &key, const QByteArray &iv, const QByteArray &plaintext) {
    if (iv.size() != kDesBlockSize || plaintext.size() % kDesBlockSize != 0)
        return {};
    return encryptDes(EVP_des_ede3_cbc(), key, plaintext,
                      reinterpret_cast<const unsigned char *>(iv.constData()));
}

} // namespace core
