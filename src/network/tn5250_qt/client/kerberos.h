// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QByteArray>
#include <QString>

namespace tn5250::client {

bool kerberosAvailable();
QByteArray kerberosServiceTicket(const QString &hostname);

} // namespace tn5250::client
