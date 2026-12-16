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

#include <QString>
#include <QTextFormat>
#include <functional>

namespace agent {

struct MarkdownColors {
    QString codeBackground;
    QString codeText;
    QString link;
    QString border;
    QString transcriptBackground = {};
};

/// Convert markdown text to an HTML fragment suitable for insertion into a
/// QTextBrowser. Apply theme colors to Qt's rich text before exporting HTML.
QString markdownToHtml(const QString &markdown,
                       const MarkdownColors &colors,
                       const std::function<QString(const QString &)> &copyLink = {},
                       const QTextImageFormat &copyIcon = {});

} // namespace agent
