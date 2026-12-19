// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "read_text_file.h"
#include "regular_file.h"
#include <QStringConverter>

namespace core {

std::optional<QString> readToolTextFile(const QString &path, const QString &encoding, QString &error) {
    std::optional<QStringConverter::Encoding> explicitEncoding;
    if (!encoding.isEmpty()) {
        if (!encoding.contains(QChar::Null))
            explicitEncoding = QStringConverter::encodingForName(encoding.toUtf8().constData());
        if (!explicitEncoding || *explicitEncoding == QStringConverter::System) {
            error = QStringLiteral("Unsupported file encoding. Use UTF-8, UTF-16, UTF-32, or ISO-8859-1.");
            return std::nullopt;
        }
    }

    QFile file(path);
    switch (openRegularFileForRead(file)) {
    case RegularFileOpenResult::Irregular:
        error = QStringLiteral("The path must refer to a regular file.");
        return std::nullopt;
    case RegularFileOpenResult::Failed:
        error = QStringLiteral("Failed to open the file for reading.");
        return std::nullopt;
    case RegularFileOpenResult::Opened:
        break;
    }

    const auto bytes = file.read(kMaxToolTextFileSize + 1);
    if (file.error() != QFileDevice::NoError) {
        error = QStringLiteral("Failed to read file: %1").arg(file.errorString());
        return std::nullopt;
    }
    if (bytes.size() > kMaxToolTextFileSize) {
        error = QStringLiteral("The file exceeds the 16 MiB text limit.");
        return std::nullopt;
    }

    const auto chosen = explicitEncoding ? explicitEncoding : QStringConverter::encodingForData(bytes);
    QStringDecoder decoder(chosen.value_or(QStringConverter::Utf8), QStringConverter::Flag::Stateless);
    const QString text = decoder(bytes);
    if (decoder.hasError() || text.contains(QChar::Null)) {
        error = QStringLiteral("The file is not valid text in the selected encoding.");
        return std::nullopt;
    }
    return text;
}

} // namespace core
