// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QDialog>
#include <QString>
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"

namespace ui::widgets {

struct BarcodeScan {
    QString text;
    Q5250ScreenWidget::ScanCompletion completion = Q5250ScreenWidget::ScanCompletion::Stay;
};

BarcodeScan scanBarcode(QWidget *parent);

} // namespace ui::widgets
