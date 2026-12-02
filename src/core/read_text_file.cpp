// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "read_text_file.h"
#include <QFile>
#include <QFileInfo>
#include <QStringConverter>
#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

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

    if (path.contains(QChar::Null) || !QFileInfo(path).isFile()) {
        error = QStringLiteral("The path must refer to a regular file.");
        return std::nullopt;
    }

    QFile file(path);
#ifdef Q_OS_UNIX
    // Validate the opened object too. A changed path must not make open()
    // wait for the writer of a FIFO while a tool runs on the GUI thread.
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    struct stat status {};
    const bool opened = fd >= 0 && ::fstat(fd, &status) == 0 && S_ISREG(status.st_mode) &&
                        file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle);
    if (!opened && fd >= 0)
        ::close(fd);
#else
    const bool opened = file.open(QIODevice::ReadOnly);
#endif
    if (!opened) {
        error = QStringLiteral("Failed to open the file for reading.");
        return std::nullopt;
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
