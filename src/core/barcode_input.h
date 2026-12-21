// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QByteArray>
#include <QString>

class QImage;

namespace core {

QString decodeBarcode(const QImage &frame);

class SerialBarcodeBuffer {
  public:
    QString read(QByteArrayView bytes, QString &error);
    void clear();

  private:
    QByteArray m_line;
    bool m_discarding = false;
};

} // namespace core
