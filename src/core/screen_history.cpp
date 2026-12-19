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

namespace core {

QString printableScreenRow(QString row) {
    for (QChar &character : row) {
        if (!character.isPrint())
            character = QLatin1Char(' ');
    }
    while (row.endsWith(QLatin1Char(' ')))
        row.chop(1);
    return row;
}

ScreenHistory::ScreenHistory(int maxDepth) : m_maxDepth(maxDepth) {
    m_history.reserve(maxDepth);
}

void ScreenHistory::setMaxDepth(int depth) {
    m_maxDepth = depth;
    while (m_history.size() > m_maxDepth)
        m_history.removeLast();
}

void ScreenHistory::push(const ScreenSnapshot &snapshot) {
    m_history.prepend(snapshot);
    ++m_nextReference;
    if (m_history.size() > m_maxDepth)
        m_history.removeLast();
}

void ScreenHistory::clear() {
    m_history.clear();
    m_firstLiveReference = m_nextReference;
    m_importedHostname.clear();
}

const ScreenSnapshot &ScreenHistory::at(int index) const {
    return m_history.at(index);
}

qint64 ScreenHistory::referenceAt(int position) const {
    Q_ASSERT(position >= 0 && position < count());
    return m_nextReference - 1 - position;
}

const ScreenSnapshot *ScreenHistory::findByReference(qint64 reference) const {
    if (reference < 0 || reference >= m_nextReference)
        return nullptr;
    const qint64 position = m_nextReference - 1 - reference;
    return position < count() ? &at(static_cast<int>(position)) : nullptr;
}

QVector<int> ScreenHistory::search(const QString &text) const {
    QVector<int> results;
    for (int i = 0; i < m_history.size(); ++i) {
        const ScreenSnapshot &screen = m_history.at(i);
        const QString cells = QString::fromUtf8(screen.cellData);
        for (int row = 0; row < screen.rows; ++row) {
            const QString line = printableScreenRow(cells.mid(row * screen.cols, screen.cols));
            if (line.contains(text, Qt::CaseInsensitive)) {
                results.append(i);
                break;
            }
        }
    }
    return results;
}

} // namespace core
