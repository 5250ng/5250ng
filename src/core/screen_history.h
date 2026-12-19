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

#include <QByteArray>
#include "codepage.h"

#include <QDateTime>
#include <QImage>
#include <QVector>
#include <cstdint>

namespace core {

inline QChar printableScreenCharacter(QChar character) {
    return character.isPrint() ? character : QLatin1Char(' ');
}

// Normalize one row for display and text search.
QString printableScreenRow(QString row);

struct ScreenSnapshot {
    QDateTime timestamp;
    QByteArray cellData;   // Screen text as UTF-8, one character per cell
    QByteArray rawCells;   // The display's cells (characters and attributes)
    int rows = 0;
    int cols = 0;
    int cursorRow = 0;
    int cursorCol = 0;
    CodePage::ID codePage = CodePage::ID::CP037;
    QImage graphicsPlane;  // Null when no GDDM graphics were visible.
};

class ScreenHistory {
  public:
    explicit ScreenHistory(int maxDepth = 100);

    void setMaxDepth(int depth);
    int maxDepth() const { return m_maxDepth; }

    void push(const ScreenSnapshot &snapshot);
    void clear();

    bool exportJson(const QString &path, const QString &hostname, QString &error) const;
    bool importJson(const QString &path, QString &error);

    int count() const { return m_history.size(); }
    bool isEmpty() const { return m_history.isEmpty(); }

    // Index 0 = most recent, count()-1 = oldest
    const ScreenSnapshot &at(int index) const;

    // Stable references for callers that retain a selection across new screens.
    qint64 referenceAt(int position) const;
    const ScreenSnapshot *findByReference(qint64 reference) const;

    // Search screen text content
    QVector<int> search(const QString &text) const;

  private:
    int m_maxDepth;
    qint64 m_nextReference = 0;
    // The imported snapshots occupy the older end of the retained history.
    qint64 m_firstLiveReference = 0;
    QString m_importedHostname;
    QVector<ScreenSnapshot> m_history;
};

} // namespace core
