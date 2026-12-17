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

#include "terminal_theme_manager.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>
#include <algorithm>

namespace ui::themes {

namespace {

enum class ThemeSource { Missing, SameTheme, OtherTheme, Unreadable };

ThemeSource checkThemeSource(const QString &path, const QString &id) {
    const QFileInfo info(path);
    if (!info.exists() && !info.isSymLink()) {
        const QFileInfo parent(info.absolutePath());
        if (!parent.exists())
            return ThemeSource::Missing;
#ifdef Q_OS_UNIX
        if (!parent.isExecutable())
            return ThemeSource::Unreadable;
#endif
        return parent.isReadable() ? ThemeSource::Missing : ThemeSource::Unreadable;
    }
    if (!info.isFile())
        return ThemeSource::Unreadable;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return ThemeSource::Unreadable;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    const QString storedId = doc.object().value("id").toString();
    if (storedId.isEmpty())
        return ThemeSource::Unreadable;
    return storedId == id ? ThemeSource::SameTheme : ThemeSource::OtherTheme;
}

} // namespace

TerminalThemeManager &TerminalThemeManager::instance() {
    static TerminalThemeManager inst;
    return inst;
}

TerminalThemeManager::TerminalThemeManager(QObject *parent) : QObject(parent) {}

// --- Loading ---

void TerminalThemeManager::loadBuiltinThemes() {
    registerThemeFromJsonResource(":/themes/data/terminal/classic_white.json");
    registerThemeFromJsonResource(":/themes/data/terminal/modern_dark.json");
    registerThemeFromJsonResource(":/themes/data/terminal/ibm_3179.json");
    registerThemeFromJsonResource(":/themes/data/terminal/ibm_infowindow_ii.json");
    registerThemeFromJsonResource(":/themes/data/terminal/high_contrast.json");
    registerThemeFromJsonResource(":/themes/data/terminal/solarized_dark.json");
    registerThemeFromJsonResource(":/themes/data/terminal/amber_phosphor.json");
    registerThemeFromJsonResource(":/themes/data/terminal/blue_terminal.json");
    registerThemeFromJsonResource(":/themes/data/terminal/matrix.json");
    registerThemeFromJsonResource(":/themes/data/terminal/dracula.json");
    registerThemeFromJsonResource(":/themes/data/terminal/nord.json");
    registerThemeFromJsonResource(":/themes/data/terminal/monokai.json");
}

bool TerminalThemeManager::registerThemeFromJsonResource(const QString &resourcePath) {
    QFile f(resourcePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray data = f.readAll();
    f.close();

    QJsonParseError err{};
    QJsonDocument doc = QJsonDocument::fromJson(data, &err);
    if (doc.isNull() || !doc.isObject()) {
        return false;
    }

    TerminalTheme theme = TerminalTheme::fromJson(doc.object());
    if (theme.id.isEmpty()) {
        // Derive id from filename
        const int slash = resourcePath.lastIndexOf('/');
        if (slash >= 0) {
            theme.id = resourcePath.mid(slash + 1);
            if (theme.id.endsWith(".json")) {
                theme.id.chop(5);
            }
        }
    }
    theme.builtin = true;
    registerTheme(theme);
    return true;
}

void TerminalThemeManager::loadUserThemes() {
    QDir dir(userThemesDir());
    if (!dir.exists()) {
        return;
    }

    const QStringList files = dir.entryList({"*.json", "*.5250theme"}, QDir::Files);
    for (const QString &file : files) {
        QMutexLocker locker(&m_mutex);
        const QString path = dir.absoluteFilePath(file);
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            continue;
        }
        QJsonParseError err{};
        QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
        f.close();

        if (doc.isNull() || !doc.isObject()) {
            continue;
        }

        TerminalTheme theme = TerminalTheme::fromJson(doc.object());
        if (theme.id.isEmpty()) {
            continue;
        }
        theme.builtin = false;
        // A file edited between loads can now belong to a different theme.
        for (auto it = m_userThemePaths.begin(); it != m_userThemePaths.end();) {
            it->removeAll(path);
            if (it->isEmpty())
                it = m_userThemePaths.erase(it);
            else
                ++it;
        }
        auto &paths = m_userThemePaths[theme.id];
        paths.append(path);
        m_themes.insert(theme.id, theme);
        locker.unlock();
        emit themeRegistered(theme.id);
    }
}

// --- Registry ---

void TerminalThemeManager::registerTheme(const TerminalTheme &theme) {
    QMutexLocker locker(&m_mutex);
    m_themes.insert(theme.id, theme);
    locker.unlock();
    emit themeRegistered(theme.id);
}

QString TerminalThemeManager::applyEditedTheme(const TerminalTheme &edited, bool changed) {
    const TerminalTheme stored = theme(edited.id);
    TerminalTheme t = edited;
    if (!stored.id.isEmpty()) {
        // The editor rebuilds the theme from its widgets, without the
        // identity of the theme it was loaded from
        t.builtin = stored.builtin;
        t.description = stored.description;
        t.parentThemeId = stored.parentThemeId;
    }
    if (!t.builtin) {
        registerTheme(t);
        return t.id;
    }
    if (!changed)
        return t.id; // an unchanged built-in: nothing to register

    // Edited: keep the built-in, save the edit as a user theme based on it
    TerminalTheme derived = duplicateTheme(t.id, t.displayName + QStringLiteral(" (custom)"));
    const QString derivedId = derived.id;
    const QString derivedName = derived.displayName;
    derived = t;
    derived.id = derivedId;
    derived.displayName = derivedName;
    derived.description.clear();
    derived.builtin = false;
    derived.parentThemeId = edited.id;
    if (!saveUserTheme(derived))
        registerTheme(derived); // keep it for this run even if the file failed
    return derived.id;
}

QStringList TerminalThemeManager::availableThemes() const {
    QMutexLocker locker(&m_mutex);
    QStringList ids = m_themes.keys();
    ids.sort(Qt::CaseInsensitive);
    return ids;
}

bool TerminalThemeManager::hasTheme(const QString &id) const {
    QMutexLocker locker(&m_mutex);
    return m_themes.contains(id);
}

TerminalTheme TerminalThemeManager::theme(const QString &id) const {
    QMutexLocker locker(&m_mutex);
    return m_themes.value(id, TerminalTheme{});
}

TerminalTheme TerminalThemeManager::resolvedTheme(const QString &id) const {
    QMutexLocker locker(&m_mutex);
    if (!m_themes.contains(id)) {
        return TerminalTheme{};
    }
    TerminalTheme t = m_themes.value(id);
    // Capture a copy of the themes map for the lookup lambda
    QMap<QString, TerminalTheme> themes = m_themes;
    locker.unlock();

    return t.resolved([&themes](const QString &lookupId) -> TerminalTheme {
        return themes.value(lookupId, TerminalTheme{});
    });
}

// --- User theme management ---

QString TerminalThemeManager::userThemesDir() const {
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
           + "/terminal_themes";
}

QString TerminalThemeManager::uniqueId(const QString &baseId) const {
    QMutexLocker locker(&m_mutex);
    if (!m_themes.contains(baseId)) {
        return baseId;
    }
    for (int i = 1; i < 1000; ++i) {
        QString candidate = baseId + "_" + QString::number(i);
        if (!m_themes.contains(candidate)) {
            return candidate;
        }
    }
    return baseId + "_" + QUuid::createUuid().toString(QUuid::Id128).left(8);
}

bool TerminalThemeManager::saveUserTheme(const TerminalTheme &theme) {
    QDir dir(userThemesDir());
    if (!dir.exists() && !dir.mkpath(".")) {
        return false;
    }

    QMutexLocker locker(&m_mutex);
    auto &paths = m_userThemePaths[theme.id];
    QString path;
    while (!paths.isEmpty()) {
        const auto source = checkThemeSource(paths.last(), theme.id);
        if (source == ThemeSource::Unreadable)
            return false;
        if (source != ThemeSource::OtherTheme) {
            path = paths.last();
            break;
        }
        paths.removeLast();
    }
    if (path.isEmpty()) {
        QString filename = theme.id;
        filename.replace(QRegularExpression("[^a-zA-Z0-9_-]"), "_");
        path = dir.absoluteFilePath(filename + ".json");
        if (QFileInfo(path).isDir())
            return false;
        auto occupied = [this](const QString &candidate) {
            const QFileInfo info(candidate);
            return info.exists() || info.isSymLink()
                || std::any_of(m_userThemePaths.cbegin(), m_userThemePaths.cend(),
                               [&](const QStringList &sources) { return sources.contains(candidate); });
        };
        for (int suffix = 1; occupied(path); ++suffix)
            path = dir.absoluteFilePath(QStringLiteral("%1_%2.json").arg(filename).arg(suffix));
    }
    // Saving a copied theme must not write through a link outside the library.
    if (QFileInfo(path).isSymLink())
        return false;

    QJsonDocument doc(theme.toJson());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    const QByteArray data = doc.toJson(QJsonDocument::Indented);
    if (f.write(data) != data.size() || !f.flush() || !f.commit())
        return false;

    // Update registry
    TerminalTheme saved = theme;
    saved.builtin = false;
    if (paths.isEmpty())
        m_userThemePaths[theme.id].append(path);
    m_themes.insert(saved.id, saved);
    locker.unlock();
    emit themeRegistered(saved.id);
    return true;
}

bool TerminalThemeManager::deleteUserTheme(const QString &id) {
    QMutexLocker locker(&m_mutex);
    if (!m_themes.contains(id)) {
        return false;
    }
    if (m_themes.value(id).builtin) {
        return false; // Cannot delete builtin themes
    }
    auto paths = m_userThemePaths.find(id);
    if (paths != m_userThemePaths.end()) {
        // More than one supported file can carry the same theme ID.
        // Drop successfully removed paths so a partial failure can be retried.
        while (!paths->isEmpty()) {
            const QString &path = paths->first();
            const auto source = checkThemeSource(path, id);
            if (source == ThemeSource::Unreadable
                || (source == ThemeSource::SameTheme && !QFile::remove(path)))
                return false;
            paths->removeFirst();
        }
        m_userThemePaths.erase(paths);
    }
    m_themes.remove(id);
    locker.unlock();

    emit themeRemoved(id);
    return true;
}

TerminalTheme TerminalThemeManager::duplicateTheme(const QString &id,
                                                    const QString &newDisplayName) {
    TerminalTheme original = resolvedTheme(id);
    if (original.id.isEmpty()) {
        return TerminalTheme{};
    }

    // Generate a sanitized base id from the display name
    QString baseId = newDisplayName.toLower();
    baseId.replace(QRegularExpression("[^a-zA-Z0-9]"), "_");
    baseId.replace(QRegularExpression("_+"), "_");
    if (baseId.startsWith('_')) baseId = baseId.mid(1);
    if (baseId.endsWith('_'))   baseId.chop(1);
    if (baseId.isEmpty()) baseId = "custom_theme";

    TerminalTheme copy = original;
    copy.id          = uniqueId(baseId);
    copy.displayName = newDisplayName;
    copy.builtin     = false;
    copy.parentThemeId.clear(); // Resolved copy, no parent needed

    return copy;
}

// --- Import/Export ---

bool TerminalThemeManager::importTheme(const QString &filePath) {
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }

    QJsonParseError err{};
    QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    f.close();

    if (doc.isNull() || !doc.isObject()) {
        return false;
    }

    TerminalTheme theme = TerminalTheme::fromJson(doc.object());
    // The id comes from the file and names files on disk (the theme JSON and
    // its extracted image): keep only characters that cannot leave the themes
    // directory, as saveUserTheme() does for the JSON file name.
    if (theme.id.isEmpty()) {
        return false;
    }
    theme.id.replace(QRegularExpression("[^a-zA-Z0-9_-]"), "_");
    if (theme.id.count('_') == theme.id.size()) {
        // Nothing usable left (only punctuation or non-ASCII characters)
        theme.id = QStringLiteral("imported_theme");
    }

    // Ensure unique id if collision
    theme.id = uniqueId(theme.id);
    theme.builtin = false;
    // A path in an imported file names a file on the exporting machine, and
    // re-exporting would embed whatever this machine has at that path. Only
    // an embedded image, extracted below, is kept.
    theme.backgroundImagePath.clear();

    // If the theme has embedded image data, extract it
    if (!theme.backgroundImageData.isEmpty()) {
        QDir dir(userThemesDir() + "/images");
        if (!dir.exists()) {
            dir.mkpath(".");
        }
        QString imgPath = dir.absoluteFilePath(theme.id + ".png");
        QFile imgFile(imgPath);
        if (imgFile.open(QIODevice::WriteOnly)) {
            imgFile.write(theme.backgroundImageData);
            imgFile.close();
            theme.backgroundImagePath = imgPath;
        }
    }

    return saveUserTheme(theme);
}

bool TerminalThemeManager::exportTheme(const QString &id, const QString &filePath) const {
    return exportTheme(resolvedTheme(id), filePath);
}

bool TerminalThemeManager::exportTheme(const TerminalTheme &theme, const QString &filePath) const {
    TerminalTheme t = theme;
    if (t.id.isEmpty()) {
        return false;
    }

    // Embed background image if it exists
    if (t.backgroundMode == TerminalTheme::Image && !t.backgroundImagePath.isEmpty()
        && t.backgroundImageData.isEmpty()) {
        QFile imgFile(t.backgroundImagePath);
        if (imgFile.open(QIODevice::ReadOnly)) {
            const QByteArray data = imgFile.readAll();
            imgFile.close();
            // Embed only an actual image, never an arbitrary file the path
            // happens to name.
            if (!QImage::fromData(data).isNull())
                t.backgroundImageData = data;
        }
    }

    const QByteArray data = QJsonDocument(t.toJson()).toJson(QJsonDocument::Indented);
    QSaveFile f(filePath);
    return f.open(QIODevice::WriteOnly)
        && f.write(data) == data.size() && f.flush() && f.commit();
}

} // namespace ui::themes
