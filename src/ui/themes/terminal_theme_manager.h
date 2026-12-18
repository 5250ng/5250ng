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

#include "terminal_theme.h"
#include "theme_ids.h"
#include <QMap>
#include <QMutex>
#include <QObject>

namespace ui::themes {

struct LoadedThemeFile {
    QString path;
    TerminalTheme theme;
    QStringList defaultedFields;
    QString error;

    explicit operator bool() const { return error.isEmpty() && !theme.id.isEmpty(); }
};

struct ThemeImportResult {
    QString id;
    QString originalId;
    QString error;

    explicit operator bool() const { return !id.isEmpty(); }
};

struct ThemeExportResult {
    QString path;
    QString id;
    bool imageEmbedded = false;
    QString error;

    explicit operator bool() const { return error.isEmpty(); }
};

class TerminalThemeManager : public QObject {
    Q_OBJECT

  public:
    static TerminalThemeManager &instance();

    // Load themes from resources and user directory
    void loadBuiltinThemes();
    void loadUserThemes();

    // Theme registry
    void registerTheme(const TerminalTheme &theme);
    // Registers a theme from the theme editor and returns the id to use.
    // `changed` tells whether the user edited it. A built-in is never
    // replaced: an edited one becomes a saved user theme derived from it,
    // under a new id; an unchanged one is left as it is. A user theme keeps
    // its id and its identity (built-in flag, description, parent).
    QString applyEditedTheme(const TerminalTheme &edited, bool changed);
    QStringList availableThemes() const;
    bool hasTheme(const QString &id) const;
    TerminalTheme theme(const QString &id) const;
    TerminalTheme resolvedTheme(const QString &id) const;

    // User theme management
    bool saveUserTheme(const TerminalTheme &theme);
    bool deleteUserTheme(const QString &id);
    TerminalTheme duplicateTheme(const QString &id, const QString &newDisplayName);

    // Import/Export (.5250theme or .json)
    LoadedThemeFile loadThemeFile(const QString &path) const;
    ThemeImportResult importThemeFile(const QString &path);
    ThemeImportResult saveImportedTheme(const LoadedThemeFile &loaded);
    ThemeExportResult exportThemeFile(const QString &id, const QString &path) const;
    ThemeExportResult exportThemeFile(const TerminalTheme &theme, const QString &path) const;

    bool importTheme(const QString &filePath);
    bool exportTheme(const QString &id, const QString &filePath) const;
    bool exportTheme(const TerminalTheme &theme, const QString &filePath) const;

    // Default theme
    static QString defaultThemeId() { return defaultTerminalThemeId(); }

  signals:
    void themeRegistered(const QString &id);
    void themeRemoved(const QString &id);

  private:
    explicit TerminalThemeManager(QObject *parent = nullptr);
    TerminalThemeManager(const TerminalThemeManager &) = delete;
    TerminalThemeManager &operator=(const TerminalThemeManager &) = delete;

    bool registerThemeFromJsonResource(const QString &resourcePath);
    QString userThemesDir() const;
    QString uniqueId(const QString &baseId) const;
    QString uniqueIdLocked(const QString &baseId, const std::function<bool(const QString &)> &occupied) const;
    QString saveUserThemeLocked(const TerminalTheme &theme);

    QMap<QString, TerminalTheme> m_themes;
    QMap<QString, QStringList> m_userThemePaths;
    mutable QMutex m_mutex;
};

} // namespace ui::themes
