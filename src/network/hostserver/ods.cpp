// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ods.h"
#include <QCoreApplication>
#include <QFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <algorithm>
#include <cstring>
#include <miniz.h>

namespace ibmi {
namespace {

const QString office = QStringLiteral("urn:oasis:names:tc:opendocument:xmlns:office:1.0");
const QString table = QStringLiteral("urn:oasis:names:tc:opendocument:xmlns:table:1.0");
const QString text = QStringLiteral("urn:oasis:names:tc:opendocument:xmlns:text:1.0");
constexpr char mimeType[] = "application/vnd.oasis.opendocument.spreadsheet";
constexpr qsizetype maxColumns = 16384;
constexpr qint64 maxSheetRows = 1048576;
constexpr qsizetype maxCellChars = 1024 * 1024;

QString message(const char *source) { return QCoreApplication::translate("IbmiOds", source); }

size_t zipRead(void *opaque, mz_uint64 offset, void *data, size_t count) {
    auto &file = *static_cast<QFile *>(opaque);
    if (offset > mz_uint64(file.size()) || !file.seek(qint64(offset)))
        return 0;
    const auto read = file.read(static_cast<char *>(data), qint64(count));
    return read < 0 ? 0 : size_t(read);
}

size_t zipWrite(void *opaque, mz_uint64 offset, const void *data, size_t count) {
    auto &file = *static_cast<QSaveFile *>(opaque);
    if (offset > mz_uint64(file.size()) || !file.seek(qint64(offset)))
        return 0;
    const auto written = file.write(static_cast<const char *>(data), qint64(count));
    return written < 0 ? 0 : size_t(written);
}

bool addPart(mz_zip_archive &zip, const char *path, QByteArrayView content, mz_uint level) {
    const auto read = [](void *opaque, mz_uint64 offset, void *target, size_t count) -> size_t {
        const auto source = *static_cast<const QByteArrayView *>(opaque);
        if (offset >= mz_uint64(source.size()))
            return 0;
        const auto bytes = qMin(count, size_t(source.size() - qsizetype(offset)));
        std::memcpy(target, source.data() + offset, bytes);
        return bytes;
    };
    // ODF readers identify the package from the first local header, which
    // needs the stored mimetype length at the time the archive is opened.
    return mz_zip_writer_add_read_buf_callback(&zip, path, read, &content, content.size(),
        nullptr, nullptr, 0, level | MZ_ZIP_FLAG_WRITE_HEADER_SET_SIZE, nullptr, 0, nullptr, 0);
}

QByteArray readZipPart(mz_zip_archive &zip, const char *path, qsizetype limit) {
    const int index = mz_zip_reader_locate_file(&zip, path, nullptr, MZ_ZIP_FLAG_CASE_SENSITIVE);
    mz_zip_archive_file_stat info;
    if (index < 0 || !mz_zip_reader_file_stat(&zip, index, &info) || info.m_uncomp_size > mz_uint64(limit))
        return {};
    QByteArray result(qsizetype(info.m_uncomp_size), Qt::Uninitialized);
    if (!mz_zip_reader_extract_to_mem(&zip, index, result.data(), result.size(), 0))
        return {};
    return result;
}

bool element(const QXmlStreamReader &xml, const QString &ns, QLatin1String name) {
    return xml.namespaceUri() == ns && xml.name() == name;
}

qint64 repeated(QXmlStreamReader &xml, const QString &ns, QLatin1String name, qint64 limit) {
    const auto attr = xml.attributes().value(ns, name);
    if (attr.isEmpty())
        return 1;
    bool ok = false;
    const auto value = attr.toLongLong(&ok);
    if (!ok || value < 1 || value > limit) {
        xml.raiseError(message("A repeated spreadsheet item exceeds the supported size."));
        return 0;
    }
    return value;
}

QString paragraph(QXmlStreamReader &xml) {
    QString value;
    int depth = 1;
    while (!xml.atEnd() && depth > 0) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::Characters) {
            value += xml.text();
        } else if (token == QXmlStreamReader::StartElement) {
            if (element(xml, text, QLatin1String("s"))) {
                const auto spaces = repeated(xml, text, QLatin1String("c"), maxCellChars);
                if (spaces > maxCellChars - value.size()) {
                    xml.raiseError(message("A spreadsheet cell exceeds the supported size."));
                    return {};
                }
                value += QString(spaces, u' ');
            } else if (element(xml, text, QLatin1String("tab"))) {
                value += u'\t';
            } else if (element(xml, text, QLatin1String("line-break"))) {
                value += u'\n';
            } else if (element(xml, office, QLatin1String("annotation"))) {
                xml.skipCurrentElement();
                continue;
            }
            ++depth;
        } else if (token == QXmlStreamReader::EndElement) {
            --depth;
        }
        if (value.size() > maxCellChars)
            xml.raiseError(message("A spreadsheet cell exceeds the supported size."));
    }
    return value;
}

QString readCell(QXmlStreamReader &xml) {
    const auto attributes = xml.attributes();
    if (attributes.hasAttribute(table, QStringLiteral("formula"))) {
        xml.raiseError(message("Formula cells must be replaced with their values before uploading."));
        return {};
    }
    const auto type = attributes.value(office, QStringLiteral("value-type"));
    if (type.isEmpty() || type == QLatin1String("void")) {
        xml.skipCurrentElement();
        return {};
    }

    if (type != QLatin1String("string")) {
        QString attribute;
        if (type == QLatin1String("float") || type == QLatin1String("currency") || type == QLatin1String("percentage"))
            attribute = QStringLiteral("value");
        else if (type == QLatin1String("date") || type == QLatin1String("time") || type == QLatin1String("boolean"))
            attribute = type.toString() + QStringLiteral("-value");
        if (attribute.isEmpty() || !attributes.hasAttribute(office, attribute)) {
            xml.raiseError(message("The spreadsheet contains an unsupported or invalid cell value."));
            return {};
        }
        auto value = attributes.value(office, attribute).toString();
        if (type == QLatin1String("date")) {
            value.replace(u'T', u' ');
        } else if (type == QLatin1String("time")) {
            static const QRegularExpression duration(
                QStringLiteral(R"(\APT(?:(\d+)H)?(?:(\d+)M)?(?:(\d+)(\.\d+)?S)?\z)"));
            const auto time = duration.match(value);
            bool valid = time.hasMatch();
            const auto component = [&](int group, int max) {
                const auto part = time.capturedView(group);
                bool ok = false;
                const int number = part.toInt(&ok);
                valid = valid && (part.isEmpty() || (ok && number <= max));
                return number;
            };
            const int hours = component(1, 23);
            const int minutes = component(2, 59);
            const int seconds = component(3, 59);
            if (!valid) {
                xml.raiseError(message("A spreadsheet duration does not fit a time of day."));
                return {};
            }
            value = QStringLiteral("%1:%2:%3%4").arg(hours, 2, 10, QLatin1Char('0'))
                .arg(minutes, 2, 10, QLatin1Char('0')).arg(seconds, 2, 10, QLatin1Char('0')).arg(time.captured(4));
        }
        xml.skipCurrentElement();
        return value;
    }

    if (attributes.hasAttribute(office, QStringLiteral("string-value"))) {
        const QString value = attributes.value(office, QStringLiteral("string-value")).toString();
        xml.skipCurrentElement();
        return value.isNull() ? QStringLiteral("") : value;
    }

    QString value = QStringLiteral("");
    bool first = true;
    while (xml.readNextStartElement()) {
        if (!element(xml, text, QLatin1String("p"))) {
            xml.skipCurrentElement();
            continue;
        }
        if (!first)
            value += u'\n';
        first = false;
        value += paragraph(xml);
        if (value.size() > maxCellChars)
            xml.raiseError(message("A spreadsheet cell exceeds the supported size."));
    }
    return value;
}

QStringList readRow(QXmlStreamReader &xml) {
    QStringList cells;
    qsizetype column = 0;
    qint64 expandedChars = 0;
    while (xml.readNextStartElement()) {
        const bool covered = element(xml, table, QLatin1String("covered-table-cell"));
        if (!covered && !element(xml, table, QLatin1String("table-cell"))) {
            xml.skipCurrentElement();
            continue;
        }
        const auto count = repeated(xml, table, QLatin1String("number-columns-repeated"), maxColumns);
        if (count > maxColumns - column) {
            xml.raiseError(message("Too many spreadsheet columns."));
            return {};
        }
        column += count;
        if (covered) {
            xml.skipCurrentElement();
            continue;
        }
        const auto value = readCell(xml);
        if (!value.isNull()) {
            expandedChars += count * value.size();
            if (value.size() > maxCellChars || expandedChars > maxSpreadsheetXmlBytes) {
                xml.raiseError(message("A spreadsheet row exceeds the supported text size."));
                return {};
            }
            cells.resize(column);
            for (qsizetype i = column - count; i < column; ++i)
                cells[i] = value;
        }
    }
    return cells;
}

Spreadsheet readSheet(QXmlStreamReader &xml) {
    Spreadsheet result;
    qsizetype row = 1;
    qsizetype cellCount = 0;
    qint64 characterCount = 0;
    int depth = 1;
    while (!xml.atEnd() && depth > 0) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::EndElement) {
            --depth;
            continue;
        }
        if (token != QXmlStreamReader::StartElement)
            continue;
        if (element(xml, table, QLatin1String("table-header-rows"))
            || element(xml, table, QLatin1String("table-row-group"))
            || element(xml, table, QLatin1String("table-rows"))) {
            ++depth;
            continue;
        }
        if (!element(xml, table, QLatin1String("table-row"))) {
            xml.skipCurrentElement();
            continue;
        }
        const auto count = repeated(xml, table, QLatin1String("number-rows-repeated"), maxSheetRows);
        const auto cells = readRow(xml);
        for (const auto &cell : cells)
            characterCount += count * cell.size();
        const auto addedCells = count * qMax(qsizetype(1), cells.size());
        if (xml.hasError() || row + count - 1 > maxSheetRows || characterCount > maxSpreadsheetXmlBytes
            || ((!cells.isEmpty() || count == 1) && addedCells > maxSpreadsheetCells - cellCount)) {
            result.error = message("Spreadsheet row %1: %2").arg(row)
                .arg(xml.hasError() ? xml.errorString() : message("The sheet exceeds the supported size."));
            return result;
        }
        if (!cells.isEmpty() || count == 1) {
            for (qsizetype i = 0; i < count; ++i)
                result.rows.append(SpreadsheetRow{row + i, cells});
            cellCount += addedCells;
        }
        row += count;
    }
    if (xml.hasError())
        result.error = xml.errorString();
    return result;
}

} // namespace

Spreadsheet readSpreadsheet(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {{}, file.errorString()};
    mz_zip_archive zip{};
    zip.m_pRead = zipRead;
    zip.m_pIO_opaque = &file;
    if (!mz_zip_reader_init(&zip, file.size(), 0))
        return {{}, message("The file is not a readable OpenDocument spreadsheet.")};
    const auto closeZip = qScopeGuard([&] { mz_zip_reader_end(&zip); });
    if (readZipPart(zip, "mimetype", 128) != mimeType)
        return {{}, message("Select an OpenDocument spreadsheet (.ods).")};
    const auto content = readZipPart(zip, "content.xml", maxSpreadsheetXmlBytes);
    if (content.isEmpty())
        return {{}, message("The spreadsheet content is missing, unreadable, or larger than 64 MiB.")};

    QXmlStreamReader xml(content);
    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.isStartElement() && element(xml, table, QLatin1String("table"))) {
            auto result = readSheet(xml);
            if (!result.error.isEmpty())
                return result;
            while (!xml.atEnd())
                xml.readNext();
            if (xml.hasError())
                result.error = xml.errorString();
            return result;
        }
    }
    return {{}, xml.hasError() ? xml.errorString() : message("The spreadsheet has no sheet.")};
}

QString writeSpreadsheet(const QString &path, const QVector<SpreadsheetRow> &rows) {
    QByteArray content;
    QXmlStreamWriter xml(&content);
    xml.writeStartDocument();
    xml.writeStartElement(QStringLiteral("office:document-content"));
    xml.writeNamespace(office, QStringLiteral("office"));
    xml.writeNamespace(table, QStringLiteral("table"));
    xml.writeNamespace(text, QStringLiteral("text"));
    xml.writeAttribute(QStringLiteral("office:version"), QStringLiteral("1.3"));
    xml.writeStartElement(QStringLiteral("office:body"));
    xml.writeStartElement(QStringLiteral("office:spreadsheet"));
    xml.writeStartElement(QStringLiteral("table:table"));
    xml.writeAttribute(QStringLiteral("table:name"), QStringLiteral("Data"));
    for (const auto &row : rows) {
        xml.writeStartElement(QStringLiteral("table:table-row"));
        const bool allNull = std::all_of(row.cells.cbegin(), row.cells.cend(), [](const QString &cell) {
            return cell.isNull();
        });
        for (qsizetype col = 0; col < row.cells.size(); ++col) {
            const auto &cell = row.cells.at(col);
            xml.writeStartElement(QStringLiteral("table:table-cell"));
            if (!cell.isNull()) {
                xml.writeAttribute(QStringLiteral("office:value-type"), QStringLiteral("string"));
                xml.writeAttribute(QStringLiteral("office:string-value"), cell);
                xml.writeTextElement(QStringLiteral("text:p"), cell);
            } else if (col == 0 && allNull) {
                // Keep all-NULL records distinct from unused rows even after
                // Calc compacts the empty portion of a saved sheet.
                xml.writeStartElement(QStringLiteral("office:annotation"));
                xml.writeTextElement(QStringLiteral("text:p"), message("Every field in this Db2 record is NULL."));
                xml.writeEndElement();
            }
            xml.writeEndElement();
        }
        xml.writeEndElement();
        if (content.size() > maxSpreadsheetXmlBytes || xml.hasError())
            return message("Could not encode the spreadsheet as OpenDocument XML within the 64 MiB limit.");
    }
    xml.writeEndDocument();

    constexpr char manifest[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<manifest:manifest xmlns:manifest=\"urn:oasis:names:tc:opendocument:xmlns:manifest:1.0\" manifest:version=\"1.3\">"
        "<manifest:file-entry manifest:full-path=\"/\" manifest:media-type=\"application/vnd.oasis.opendocument.spreadsheet\" manifest:version=\"1.3\"/>"
        "<manifest:file-entry manifest:full-path=\"content.xml\" manifest:media-type=\"text/xml\"/>"
        "</manifest:manifest>";
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return file.errorString();

    mz_zip_archive zip{};
    zip.m_pWrite = zipWrite;
    zip.m_pIO_opaque = &file;
    if (!mz_zip_writer_init(&zip, 0))
        return message("Could not create the spreadsheet package.");
    const auto closeZip = qScopeGuard([&] { mz_zip_writer_end(&zip); });
    if (!addPart(zip, "mimetype", mimeType, MZ_NO_COMPRESSION)
        || !addPart(zip, "content.xml", content, MZ_DEFAULT_LEVEL)
        || !addPart(zip, "META-INF/manifest.xml", manifest, MZ_DEFAULT_LEVEL)
        || !mz_zip_writer_finalize_archive(&zip))
        return message("Could not write the spreadsheet package.");
    return file.commit() ? QString() : file.errorString();
}

} // namespace ibmi
