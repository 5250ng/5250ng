// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// with any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#pragma once

#include "core/codepage.h"

#include <QByteArray>
#include <QList>
#include <QString>

namespace core::printing {

// RFC 4777 printer pass-through is independent of the display command stream.
// SCS orders can be divided across print records and are decoded at job end.
class ScsPrinter {
  public:
    struct Underline {
        qsizetype start;
        qsizetype length;
    };

    struct LineDensity {
        qsizetype start;
        int points;
    };

    struct Result {
        uint8_t opcode = 0;
        QString text;
        QString error;
        bool complete = false;
        bool terminated = false;
        QList<Underline> underlines = {};
        QList<LineDensity> lineDensities = {};
        qsizetype pageLengthStart = -1;
        QList<qsizetype> doubleWidthOffsets = {}; // UTF-16 offsets in text
    };

    explicit ScsPrinter(CodePage::ID codePage, const QByteArray &dbcsEncoding = {});
    Result receive(const QByteArray &record);
    void reset();
    bool hasPendingJob() const { return !m_data.isEmpty() || m_discardingJob; }
    static QByteArray response(uint8_t opcode, bool success);
    static bool supportsDbcs(const QByteArray &encoding);

  private:
    void decode(Result &result) const;

    CodePage m_codePage;
    QByteArray m_dbcsEncoding;
    QByteArray m_data;
    bool m_discardingJob = false;
};

} // namespace core::printing
