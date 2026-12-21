// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "barcode_input.h"
#include <QCoreApplication>
#include <QImage>
#include <QStringDecoder>
#include <ReadBarcode.h>

namespace core {

QString decodeBarcode(const QImage &frame) {
    if (frame.isNull())
        return {};
    const auto gray = frame.convertToFormat(QImage::Format_Grayscale8);
    const auto view = ZXing::ImageView(gray.constBits(), gray.width(), gray.height(),
                                      ZXing::ImageFormat::Lum, int(gray.bytesPerLine()));
    const auto barcode = ZXing::ReadBarcode(view, ZXing::ReaderOptions().setTextMode(ZXing::TextMode::Plain));
    return barcode.isValid() ? QString::fromStdString(barcode.text()) : QString();
}

QString SerialBarcodeBuffer::read(QByteArrayView bytes, QString &error) {
    constexpr qsizetype maxBytes = 4096;
    for (char byte : bytes) {
        if (byte == '\r' || byte == '\n') {
            if (m_discarding || m_line.isEmpty()) {
                clear();
                continue;
            }
            QStringDecoder utf8(QStringConverter::Utf8, QStringConverter::Flag::Stateless);
            const QString text = utf8.decode(m_line);
            clear();
            if (utf8.hasError()) {
                error = QCoreApplication::translate("BarcodeInput", "The scanner sent text that is not valid UTF-8.");
                continue;
            }
            return text;
        }
        if (m_discarding)
            continue;
        if (m_line.size() == maxBytes) {
            m_line.clear();
            m_discarding = true;
            error = QCoreApplication::translate("BarcodeInput", "The scanner sent a record longer than 4096 bytes.");
            continue;
        }
        m_line.append(byte);
    }
    return {};
}

void SerialBarcodeBuffer::clear() {
    m_line.clear();
    m_discarding = false;
}

} // namespace core
