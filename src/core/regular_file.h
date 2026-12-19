// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QFile>
#include <QFileInfo>
#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace core {

enum class RegularFileOpenResult { Opened, Irregular, Failed };

inline RegularFileOpenResult openRegularFileForRead(QFile &file) {
    const QString path = file.fileName();
    if (path.contains(QChar::Null) || !QFileInfo(path).isFile())
        return RegularFileOpenResult::Irregular;

#ifdef Q_OS_UNIX
    // Check the opened file too. A path can become a FIFO between the
    // precheck and open, so the open must never wait for a pipe writer.
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return RegularFileOpenResult::Failed;
    struct stat status {};
    if (::fstat(fd, &status) == 0 && S_ISREG(status.st_mode)
        && file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle))
        return RegularFileOpenResult::Opened;
    ::close(fd);
    return RegularFileOpenResult::Failed;
#else
    return file.open(QIODevice::ReadOnly) ? RegularFileOpenResult::Opened : RegularFileOpenResult::Failed;
#endif
}

} // namespace core
