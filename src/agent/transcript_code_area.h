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

#include "ui/themes/color_contrast.h"
#include <QStringList>

namespace agent {

inline QColor transcriptCodeBackground(const QColor &surface) {
    return QColor::fromRgb(surface.darker(108).rgb());
}

// Each item is an already escaped or syntax-highlighted source line.
inline QString transcriptCodeArea(const QStringList &lines, const QColor &background,
                                  const QColor &text, const QColor &border,
                                  const QString &copyControl = {}, int leftMargin = 0) {
    const auto gutterColor = ui::themes::readableTextColor(border, background).name();
    const auto codeColor = ui::themes::readableTextColor(text, background).name();
    const QString margin = leftMargin ? QStringLiteral(" margin-left:%1px;").arg(leftMargin) : QString();
    QString html = QStringLiteral(
        "<table width='100%' border='0' cellspacing='0' cellpadding='0' bgcolor='%1' "
        "style='border-collapse:separate;%2'>").arg(background.name(), margin);
    // Qt applies a table border to every cell. Paint the outer edges and gutter
    // separator on the cells that touch them so the code column stays continuous.
    const auto edge = QStringLiteral(" border-%1:1px solid %2;");
    const auto left = edge.arg(QStringLiteral("left"), border.name());
    const auto right = edge.arg(QStringLiteral("right"), border.name());
    const auto top = edge.arg(QStringLiteral("top"), border.name());
    const auto bottom = edge.arg(QStringLiteral("bottom"), border.name());
    const QString codeCell = QStringLiteral(
        "<td valign='top' style='padding-left:6px; padding-right:6px;%1'>"
        "<span style='color:%2; font-family:monospace; white-space:pre-wrap;'>%3</span></td>");
    for (qsizetype i = 0; i < lines.size(); ++i) {
        QString rowBorders;
        if (i == 0)
            rowBorders += top;
        if (i == lines.size() - 1)
            rowBorders += bottom;
        html += QStringLiteral("<tr>");
        html += QStringLiteral(
            "<td width='1' align='right' valign='top' "
            "style='padding-left:6px; white-space:nowrap;%1'>"
            "<span style='color:%2; font-family:monospace; font-size:11px;'>%3</span></td>")
            .arg(left + right + rowBorders, gutterColor, QString::number(i + 1));
        html += codeCell.arg(rowBorders + (copyControl.isEmpty() ? right : QString()), codeColor, lines.at(i));
        if (i == 0 && !copyControl.isEmpty()) {
            html += QStringLiteral("<td width='28' rowspan='%1' align='right' valign='top' style='%2'>%3</td>")
                .arg(QString::number(lines.size()), top + right + bottom, copyControl);
        }
        html += QStringLiteral("</tr>");
    }
    return html + QStringLiteral("</table>");
}

} // namespace agent
