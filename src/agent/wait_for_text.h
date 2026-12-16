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

#pragma once

#include "core/script_config.h"
#include <QJsonValue>
#include <QString>

namespace agent {

inline constexpr int kMinWaitForTextTimeoutMs = 1;
inline constexpr int kDefaultWaitForTextTimeoutMs = 30000;
inline constexpr int kMaxWaitForTextTimeoutMs = core::ScriptConfig::kMaxExpectTimeoutMs;

inline int waitForTextTimeout(const QJsonValue &value) {
    const int timeout = value.isUndefined() ? kDefaultWaitForTextTimeoutMs : value.toInt(-1);
    return timeout >= kMinWaitForTextTimeoutMs && timeout <= kMaxWaitForTextTimeoutMs ? timeout : -1;
}

inline QString waitForTextTimeoutError() {
    return QStringLiteral("Timeout must be an integer from %1 to %2 milliseconds.")
        .arg(kMinWaitForTextTimeoutMs).arg(kMaxWaitForTextTimeoutMs);
}

} // namespace agent
