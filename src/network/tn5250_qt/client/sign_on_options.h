// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QString>

namespace tn5250::client {

// The host's password level is selected per profile. Its NEW-ENVIRON
// challenge contains the seed but does not identify a substitute method.
enum class PasswordSubstitute { Des = 0, Sha1 = 2, Sha512 = 4 };

struct SignOnOptions {
    PasswordSubstitute passwordSubstitute = PasswordSubstitute::Des;
    bool kerberos = false;
    QString currentLibrary;
    QString initialMenu;
    QString initialProgram;
    QString keyboardType;
};

} // namespace tn5250::client
