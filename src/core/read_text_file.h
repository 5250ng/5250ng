// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QString>
#include <optional>

namespace core {

inline constexpr qint64 kMaxToolTextFileSize = 16 * 1024 * 1024;

std::optional<QString> readToolTextFile(const QString &path, const QString &encoding, QString &error);

} // namespace core
