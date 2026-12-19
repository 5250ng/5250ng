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

#include "screen_history.h"
#include "ui/widgets/Q5250ScreenWidget/screen_buffer.h"

#include <QBuffer>
#include <QFile>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <algorithm>
#include <type_traits>

namespace core {
namespace {

using ui::widgets::ScreenCell;
static_assert(std::is_trivially_copyable_v<ScreenCell> && alignof(ScreenCell) == 1);

constexpr int kVersion = 1;
constexpr qint64 kMaxJsonBytes = 128 * 1024 * 1024;
constexpr int kMaxRows = 132;
constexpr int kMaxCols = 200;
constexpr int kMaxGraphicsWidth = 480;
constexpr int kMaxGraphicsHeight = 288;
constexpr auto kFormat = "5250ng-screen-history";

bool validGeometry(const ScreenSnapshot &screen) {
    return screen.rows > 0 && screen.rows <= kMaxRows &&
        screen.cols > 0 && screen.cols <= kMaxCols &&
        screen.cursorRow >= 0 && screen.cursorRow < screen.rows &&
        screen.cursorCol >= 0 && screen.cursorCol < screen.cols;
}

bool validGraphicsSize(const QSize &size) {
    return !size.isEmpty() && size.width() <= kMaxGraphicsWidth &&
        size.height() <= kMaxGraphicsHeight;
}

QJsonObject encodeSnapshot(const ScreenSnapshot &screen) {
    if (!screen.timestamp.isValid() || !validGeometry(screen))
        return {};
    const int count = screen.rows * screen.cols;
    const auto text = QString::fromUtf8(screen.cellData);
    if (screen.rawCells.size() != count * qsizetype(sizeof(ScreenCell)) || text.size() != count)
        return {};

    QJsonArray cells;
    QString lines;
    lines.reserve(count + screen.rows - 1);
    const auto *rawCells = reinterpret_cast<const ScreenCell *>(screen.rawCells.constData());
    for (int i = 0; i < count; ++i) {
        const auto &cell = rawCells[i];
        const auto &attr = cell.attributes;
        const QChar ch = text.at(i);
        lines.append(!attr.nonDisplay && ch.isPrint() ? ch : QChar(' '));
        if ((i + 1) % screen.cols == 0 && i + 1 < count)
            lines.append('\n');
        cells.append(QJsonObject{
            {"character", attr.nonDisplay ? 0x40 : cell.character},
            {"color", int(attr.color)}, {"reverse", attr.reverse}, {"blink", attr.blink},
            {"underline", attr.underline}, {"protected", attr.protected_field},
            {"nonDisplay", attr.nonDisplay}, {"colSep", attr.colSep},
        });
    }

    QJsonObject snapshot{
        {"timestamp", screen.timestamp.toUTC().toString(Qt::ISODateWithMs)},
        {"rows", screen.rows}, {"cols", screen.cols},
        {"cursorRow", screen.cursorRow}, {"cursorCol", screen.cursorCol},
        {"codePage", int(screen.codePage)}, {"text", lines}, {"cells", cells},
    };
    if (!screen.graphicsPlane.isNull()) {
        QBuffer png;
        if (!validGraphicsSize(screen.graphicsPlane.size()) ||
            !png.open(QIODevice::WriteOnly) || !screen.graphicsPlane.save(&png, "PNG"))
            return {};
        snapshot["graphicsPlane"] = QString::fromLatin1(png.data().toBase64());
    }
    return snapshot;
}

bool decodeCell(const QJsonValue &value, ScreenCell &cell) {
    const auto object = value.toObject();
    const int character = object.value("character").toInt(-1);
    const int color = object.value("color").toInt(-1);
    if (character < 0 || character > 255 || color < 0 || color > 15)
        return false;
    for (const char *name : {"reverse", "blink", "underline", "protected", "nonDisplay", "colSep"}) {
        if (!object.value(name).isBool())
            return false;
    }

    auto &attr = cell.attributes;
    attr.color = color;
    attr.reverse = object.value("reverse").toBool();
    attr.blink = object.value("blink").toBool();
    attr.underline = object.value("underline").toBool();
    attr.protected_field = object.value("protected").toBool();
    attr.nonDisplay = object.value("nonDisplay").toBool();
    attr.colSep = object.value("colSep").toBool();
    cell.character = attr.nonDisplay ? 0x40 : static_cast<uint8_t>(character);
    return true;
}

bool decodeGraphics(const QJsonValue &value, QImage &image) {
    if (value.isUndefined())
        return true;
    if (!value.isString())
        return false;
    auto bytes = QByteArray::fromBase64Encoding(value.toString().toLatin1(),
                                                QByteArray::AbortOnBase64DecodingErrors);
    if (!bytes)
        return false;
    QBuffer png(&bytes.decoded);
    if (!png.open(QIODevice::ReadOnly))
        return false;
    QImageReader reader(&png, "PNG");
    reader.setAutoDetectImageFormat(false);
    return validGraphicsSize(reader.size()) && reader.read(&image);
}

bool decodeSnapshot(const QJsonValue &value, ScreenSnapshot &screen) {
    const auto object = value.toObject();
    screen.rows = object.value("rows").toInt();
    screen.cols = object.value("cols").toInt();
    screen.cursorRow = object.value("cursorRow").toInt(-1);
    screen.cursorCol = object.value("cursorCol").toInt(-1);
    screen.timestamp = QDateTime::fromString(object.value("timestamp").toString(), Qt::ISODateWithMs);
    const int codePage = object.value("codePage").toInt();
    if (!screen.timestamp.isValid() || !validGeometry(screen) || !CodePage::isKnownId(codePage))
        return false;

    const auto cells = object.value("cells").toArray();
    const int count = screen.rows * screen.cols;
    if (cells.size() != count || !object.value("text").isString())
        return false;

    screen.codePage = static_cast<CodePage::ID>(codePage);
    const CodePage decoder(screen.codePage);
    screen.rawCells.resize(count * qsizetype(sizeof(ScreenCell)));
    auto *rawCells = reinterpret_cast<ScreenCell *>(screen.rawCells.data());
    QString text;
    text.reserve(count);
    for (int i = 0; i < count; ++i) {
        ScreenCell cell;
        if (!decodeCell(cells.at(i), cell))
            return false;
        rawCells[i] = cell;
        text.append(decoder.toUnicode(cell.character));
    }

    // The text field is a readable copy. Rebuild the displayed text from the
    // validated cells so hidden characters cannot enter history via either field.
    screen.cellData = text.toUtf8();
    return decodeGraphics(object.value("graphicsPlane"), screen.graphicsPlane);
}

bool writePart(QSaveFile &file, const QByteArray &data, QString &error) {
    if (file.pos() > kMaxJsonBytes - data.size()) {
        error = QStringLiteral("History JSON exceeds 128 MiB.");
        return false;
    }
    if (file.write(data) != data.size()) {
        error = file.errorString();
        return false;
    }
    return true;
}

} // namespace

bool ScreenHistory::exportJson(const QString &path, const QString &hostname, QString &error) const {
    error.clear();
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        error = file.errorString();
        return false;
    }

    QString sourceHostname = hostname;
    if (!isEmpty() && referenceAt(count() - 1) < m_firstLiveReference) {
        if (m_nextReference == m_firstLiveReference)
            sourceHostname = m_importedHostname;
        else if (m_importedHostname != hostname)
            sourceHostname.clear();
    }

    const QJsonObject metadata{{"format", kFormat}, {"version", kVersion}, {"hostname", sourceHostname}};
    QByteArray header = QJsonDocument(metadata).toJson(QJsonDocument::Compact).trimmed();
    header.chop(1); // Continue the root object with the array of snapshots.
    if (!writePart(file, header + ",\"snapshots\":[", error))
        return false;

    for (int i = count() - 1; i >= 0; --i) {
        const auto snapshot = encodeSnapshot(at(i));
        if (snapshot.isEmpty()) {
            error = QStringLiteral("Cannot export history snapshot %1.").arg(count() - i);
            return false;
        }
        if (!writePart(file, QJsonDocument(snapshot).toJson(QJsonDocument::Compact), error))
            return false;
        if (i > 0 && !writePart(file, ",\n", error))
            return false;
    }
    if (!writePart(file, "]}\n", error))
        return false;
    if (!file.flush() || !file.commit()) {
        error = file.errorString();
        return false;
    }
    return true;
}

bool ScreenHistory::importJson(const QString &path, QString &error) {
    error.clear();
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        error = file.errorString();
        return false;
    }
    if (file.size() > kMaxJsonBytes) {
        error = QStringLiteral("History JSON exceeds 128 MiB.");
        return false;
    }

    const QByteArray data = file.read(kMaxJsonBytes + 1);
    if (data.size() > kMaxJsonBytes) {
        error = QStringLiteral("History JSON exceeds 128 MiB.");
        return false;
    }
    if (file.error() != QFileDevice::NoError) {
        error = file.errorString();
        return false;
    }

    QJsonParseError parseError;
    const auto doc = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        error = parseError.errorString();
        return false;
    }
    const auto root = doc.object();
    if (root.value("format").toString() != kFormat) {
        error = QStringLiteral("This file is not a 5250ng screen history.");
        return false;
    }
    if (root.value("version").toInt() != kVersion) {
        error = QStringLiteral("This screen history version is unsupported.");
        return false;
    }
    if (!root.value("hostname").isString() || !root.value("snapshots").isArray()) {
        error = QStringLiteral("Screen history metadata is invalid.");
        return false;
    }

    const auto snapshots = root.value("snapshots").toArray();
    const qsizetype keep = qMin(snapshots.size(), qsizetype(m_maxDepth));
    QVector<ScreenSnapshot> loaded;
    loaded.reserve(keep);
    for (qsizetype i = 0; i < snapshots.size(); ++i) {
        ScreenSnapshot snapshot;
        if (!decodeSnapshot(snapshots.at(i), snapshot)) {
            error = QStringLiteral("History snapshot %1 is invalid.").arg(i + 1);
            return false;
        }
        if (i >= snapshots.size() - keep)
            loaded.append(std::move(snapshot));
    }

    std::reverse(loaded.begin(), loaded.end());
    m_nextReference += loaded.size();
    m_history.swap(loaded);
    m_firstLiveReference = m_nextReference;
    m_importedHostname = root.value("hostname").toString();
    return true;
}

} // namespace core
