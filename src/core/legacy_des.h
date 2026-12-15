// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QByteArray>

namespace core {

// Single-DES operations for IBM i password levels 0 and 1.
QByteArray desEcbEncrypt(const QByteArray &key, const QByteArray &block);
QByteArray desCbcEncrypt(const QByteArray &key, const QByteArray &iv, const QByteArray &plaintext);

} // namespace core
