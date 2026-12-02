// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QByteArrayView>
#include <QPoint>

namespace ui::widgets {
class ScreenBuffer;
}

namespace ui::rendering {

// Apply a length-checked D9 display field at the current display address.
bool writeDisplayStructuredField(ui::widgets::ScreenBuffer &screen, QPoint origin,
                                 QByteArrayView field);

} // namespace ui::rendering
