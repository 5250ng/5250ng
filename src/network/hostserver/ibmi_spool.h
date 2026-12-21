// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "ibmi_database.h"
#include <QVector>

namespace ibmi {

struct SpoolEntry {
    QString name;
    int number;
    QString jobName;
    QString created;
    QString status;
    QString userData;
};

struct OutputQueuePage {
    QString error;
    QVector<SpoolEntry> entries;
    bool hasMore = false;
};

struct SpoolReadResult {
    QString error;
    QString preview;
    qsizetype records = 0;
    bool truncated = false;
};

OutputQueuePage listOutputQueue(const DatabaseCredentials &credentials, const QString &library,
                                const QString &queue, int page);
SpoolReadResult readSpooledFile(const DatabaseCredentials &credentials, const SpoolEntry &entry,
                               const QString &savePath = {});

} // namespace ibmi
