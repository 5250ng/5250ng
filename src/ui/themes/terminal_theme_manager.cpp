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
#include "core/regular_file.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSet>
#include <QSaveFile>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QUuid>
#include <algorithm>
#include <utility>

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

QString writeAtomic(const QString &path, const QByteArray &data) {
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size()
        || !file.flush() || !file.commit()) {
        return file.errorString();
    }
    return {};
}

QString invalidValue(const QString &field, const QJsonValue &value, const QString &expected) {
    const auto json = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return QStringLiteral("Invalid %1 value %2. Expected %3.")
        .arg(field, QString::fromUtf8(json.mid(1, json.size() - 2)).left(100), expected);
}

class ThemeFileValidation {
  public:
    explicit ThemeFileValidation(const QJsonObject &root) : m_root(root) {}

    template <typename Predicate>
    void fields(const char *section, std::initializer_list<const char *> keys,
                Predicate valid, const char *description) {
        if (!m_error.isEmpty())
            return;
        const QString prefix = QString::fromLatin1(section);
        const auto group = m_root.value(prefix);
        if (!prefix.isEmpty() && group.isUndefined())
            return;
        if (!prefix.isEmpty() && !group.isObject()) {
            m_error = invalidValue(prefix, group, QStringLiteral("an object"));
            return;
        }
        const auto values = prefix.isEmpty() ? m_root : group.toObject();
        for (const char *name : keys) {
            const QString key = QString::fromLatin1(name);
            const auto value = values.value(key);
            if (!value.isUndefined() && !valid(value)) {
                const auto field = prefix.isEmpty() ? key : prefix + QLatin1Char('.') + key;
                m_error = invalidValue(field, value, QString::fromLatin1(description));
                return;
            }
        }
    }

    QString error() const { return m_error; }

  private:
    const QJsonObject &m_root;
    QString m_error;
};

QString validateThemeFile(const QJsonObject &json) {
    ThemeFileValidation validation(json);
    const auto color = [](const QJsonValue &v) { return v.isString() && QColor(v.toString()).isValid(); };
    const auto text = [](const QJsonValue &v) { return v.isString(); };
    const auto boolean = [](const QJsonValue &v) { return v.isBool(); };
    const auto decimal = [](double maximum) {
        return [maximum](const QJsonValue &v) {
            return v.isDouble() && v.toDouble() >= 0.0 && v.toDouble() <= maximum;
        };
    };
    const auto oneOf = [](QStringList allowed) {
        return [allowed = std::move(allowed)](const QJsonValue &v) {
            return v.isString() && allowed.contains(v.toString());
        };
    };

    validation.fields("", {"displayName", "description", "parentThemeId"}, text, "a string");
    validation.fields("", {"builtin"}, boolean, "true or false");
    validation.fields("", {"globalBrightness", "globalSaturation"}, decimal(2.0), "a number between 0 and 2");
    validation.fields("", {"gridMode"}, oneOf({"packed", "wide"}), "packed or wide");
    validation.fields("", {"cellGridColor"}, color, "a valid color");
    validation.fields("background", {"mode"}, oneOf({"color", "image"}), "color or image");
    validation.fields("background", {"color"}, color, "a valid color");
    validation.fields("background", {"imageLayout"}, oneOf({"stretch", "tile", "center", "fit"}),
                      "stretch, tile, center, or fit");
    validation.fields("background", {"imageOpacity", "screenOpacity"}, decimal(1.0), "a number between 0 and 1");
    validation.fields("background", {"imageData"}, text, "a base64-encoded image");
    validation.fields("font", {"family"}, text, "a string");
    validation.fields("font", {"size"}, [](const QJsonValue &v) { return v.toInt(-1) > 0; },
                      "a positive integer");
    validation.fields("colors", {"black", "blue", "green", "cyan", "red", "pink", "yellow", "white", "cursor"},
                      color, "a valid color");
    validation.fields("selection", {"background", "foreground", "border", "fieldIndicator"}, color, "a valid color");
    validation.fields("columnSeparator", {"enabled"}, boolean, "true or false");
    validation.fields("columnSeparator", {"color"}, color, "a valid color");
    validation.fields("columnSeparator", {"style"}, oneOf({"solid", "dotted", "dimmed"}), "solid, dotted, or dimmed");
    validation.fields("cursor", {"shape"}, oneOf({"block", "underline", "bar"}), "block, underline, or bar");
    validation.fields("cursor", {"blinkMs"}, [](const QJsonValue &v) { return v.toInt(-1) >= 0; },
                      "a non-negative integer");
    validation.fields("crtEffect", {"enabled"}, boolean, "true or false");
    validation.fields("crtEffect", {"scanlineIntensity", "glowRadius", "curvature", "phosphorBloom"},
                      decimal(1.0), "a number between 0 and 1");
    validation.fields("monochrome", {"enabled"}, boolean, "true or false");
    validation.fields("monochrome", {"color"}, color, "a valid color");
    validation.fields("hrule", {"color"}, color, "a valid color");
    validation.fields("footer", {"kbdStateColor", "systemNameColor", "historyColor", "macroColor", "coordinatesColor"},
                      color, "a valid color");
    return validation.error();
}

void appendSuppliedFields(QSet<QString> &fields, const QJsonObject &source,
                          const QString &prefix = {}) {
    for (auto field = source.begin(); field != source.end(); ++field) {
        const QString path = prefix + field.key();
        if (field->isObject())
            appendSuppliedFields(fields, field->toObject(), path + QLatin1Char('.'));
        else
            fields.insert(path);
    }
}

void appendDefaultedFields(QStringList &fields, const QSet<QString> &supplied,
                           const QJsonObject &defaults, const QJsonObject &resolved,
                           const QString &prefix = {}) {
    for (auto it = defaults.begin(); it != defaults.end(); ++it) {
        const auto key = it.key();
        if (key == "id" || key == "builtin")
            continue;
        const QString path = prefix + key;
        const auto value = resolved.value(key);
        if (it->isObject()) {
            appendDefaultedFields(fields, supplied, it->toObject(), value.toObject(), path + QLatin1Char('.'));
        } else if (!supplied.contains(path) && (value.isUndefined() || value == *it || key == "displayName")) {
            fields.append(path);
        }
    }
}

QByteArray readImage(const QString &path) {
    if (!QFileInfo(path).isFile())
        return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const auto bytes = file.readAll();
    return file.error() == QFileDevice::NoError && !QImage::fromData(bytes).isNull()
        ? bytes : QByteArray{};
}

QString managedImagePath(const QDir &library, const TerminalTheme &theme) {
    const QFileInfo image(theme.backgroundImagePath);
    const QFileInfo images(library.absoluteFilePath("images"));
    if (!image.isFile() || image.isSymLink() || images.isSymLink()
        || image.absolutePath() != images.absoluteFilePath()
        || image.suffix() != QStringLiteral("png")) {
        return {};
    }
    const QString path = image.absoluteFilePath();
    const QString markerPath = path + QStringLiteral(".imported");
    const QFileInfo markerInfo(markerPath);
    if (markerInfo.isSymLink())
        return {};
    if (!markerInfo.exists()
        && (image.completeBaseName() != theme.id || theme.backgroundImageData.isEmpty()))
        return {};

    QFile file(path);
    QCryptographicHash digest(QCryptographicHash::Sha256);
    if (core::openRegularFileForRead(file) != core::RegularFileOpenResult::Opened || !digest.addData(&file))
        return {};

    if (markerInfo.exists()) {
        QFile marker(markerPath);
        if (core::openRegularFileForRead(marker) == core::RegularFileOpenResult::Opened
            && marker.read(digest.result().size() + 1) == digest.result())
            return path;
        return {};
    }

    // Existing imports stored both the image and its embedded source. The
    // exact bytes and ID-derived filename identify those earlier copies.
    if (QCryptographicHash::hash(theme.backgroundImageData, QCryptographicHash::Sha256) != digest.result())
        return {};

    // Keep ownership discoverable after deleting the original theme if
    // another theme references the image without embedding it.
    if (!writeAtomic(markerPath, digest.result()).isEmpty())
        return {};
    return path;
}

bool usesImageOnDisk(const QDir &library, const QString &imagePath) {
    for (const QString &name : library.entryList({"*.json", "*.5250theme"}, QDir::Files)) {
        QFile file(library.filePath(name));
        if (core::openRegularFileForRead(file) != core::RegularFileOpenResult::Opened)
            return true;
        const auto background = QJsonDocument::fromJson(file.readAll())
                                    .object().value("background").toObject();
        const QFileInfo image(background.value("imagePath").toString());
        if (image.canonicalFilePath() == imagePath)
            return true;
    }
    return false;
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
    return uniqueIdLocked(baseId, [](const QString &) { return false; });
}

QString TerminalThemeManager::uniqueIdLocked(
    const QString &baseId, const std::function<bool(const QString &)> &occupied) const {
    auto available = [&](const QString &id) { return !m_themes.contains(id) && !occupied(id); };
    if (available(baseId))
        return baseId;
    for (int i = 1; i < 1000; ++i) {
        const QString candidate = baseId + QLatin1Char('_') + QString::number(i);
        if (available(candidate))
            return candidate;
    }
    QString candidate;
    do {
        candidate = baseId + QLatin1Char('_') + QUuid::createUuid().toString(QUuid::Id128).left(8);
    } while (!available(candidate));
    return candidate;
}

bool TerminalThemeManager::saveUserTheme(const TerminalTheme &theme) {
    QMutexLocker locker(&m_mutex);
    const QDir library(userThemesDir());
    if (!library.exists() && !library.mkpath("."))
        return false;
    QLockFile libraryLock(library.absoluteFilePath(".import.lock"));
    if (!libraryLock.tryLock() || !saveUserThemeLocked(theme).isEmpty())
        return false;
    libraryLock.unlock();
    locker.unlock();
    emit themeRegistered(theme.id);
    return true;
}

QString TerminalThemeManager::saveUserThemeLocked(const TerminalTheme &theme) {
    QDir dir(userThemesDir());
    if (!dir.exists() && !dir.mkpath("."))
        return QStringLiteral("Could not create theme directory '%1'").arg(dir.absolutePath());

    auto paths = m_userThemePaths.value(theme.id);
    QString path;
    while (!paths.isEmpty()) {
        const auto source = checkThemeSource(paths.last(), theme.id);
        if (source == ThemeSource::Unreadable)
            return QStringLiteral("Could not read the previous theme file '%1'").arg(paths.last());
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
            return QStringLiteral("Theme file '%1' is a directory").arg(path);
        auto occupied = [this](const QString &candidate) {
            const QFileInfo info(candidate);
            return info.exists() || info.isSymLink()
                || std::any_of(m_userThemePaths.cbegin(), m_userThemePaths.cend(),
                               [&](const QStringList &sources) { return sources.contains(candidate); });
        };
        for (int suffix = 1; occupied(path); ++suffix)
            path = dir.absoluteFilePath(QStringLiteral("%1_%2.json").arg(filename).arg(suffix));
        paths.append(path);
    }
    // Saving a copied theme must not write through a link outside the library.
    if (QFileInfo(path).isSymLink())
        return QStringLiteral("Theme file '%1' is a symbolic link").arg(path);

    TerminalTheme saved = theme;
    saved.builtin = false;
    const auto error = writeAtomic(path, QJsonDocument(saved.toJson()).toJson(QJsonDocument::Indented));
    if (!error.isEmpty())
        return QStringLiteral("Could not save theme file '%1': %2").arg(path, error);

    m_userThemePaths.insert(saved.id, paths);
    m_themes.insert(saved.id, saved);
    return {};
}

bool TerminalThemeManager::deleteUserTheme(const QString &id) {
    QMutexLocker locker(&m_mutex);
    if (!m_themes.contains(id)) {
        return false;
    }
    if (m_themes.value(id).builtin) {
        return false; // Cannot delete builtin themes
    }
    const QDir library(userThemesDir());
    QLockFile libraryLock(library.absoluteFilePath(".import.lock"));
    if (library.exists() && !libraryLock.tryLock())
        return false;
    const QString managedImage = managedImagePath(library, m_themes.value(id));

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
    if (!managedImage.isEmpty()) {
        const QString canonical = QFileInfo(managedImage).canonicalFilePath();
        const bool registered = canonical.isEmpty() || std::any_of(m_themes.cbegin(), m_themes.cend(), [&](const TerminalTheme &other) {
            return QFileInfo(other.backgroundImagePath).canonicalFilePath() == canonical;
        });
        if (!registered && !usesImageOnDisk(library, canonical) && QFile::remove(managedImage))
            QFile::remove(managedImage + QStringLiteral(".imported"));
    }
    libraryLock.unlock();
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

LoadedThemeFile TerminalThemeManager::loadThemeFile(const QString &path) const {
    LoadedThemeFile loaded;
    loaded.path = QFileInfo(path).absoluteFilePath();
    auto fail = [&](const QString &reason) {
        loaded.error = QStringLiteral("Theme file '%1': %2").arg(loaded.path, reason);
        return loaded;
    };

    QFile file(loaded.path);
    if (path.isEmpty())
        return fail(QStringLiteral("path must be a non-empty file path"));
    const QFileInfo info(loaded.path);
    if (info.exists() && !info.isFile())
        return fail(QStringLiteral("expected a regular file"));
    if (!file.open(QIODevice::ReadOnly))
        return fail(file.errorString());
    const QByteArray bytes = file.readAll();
    if (file.error() != QFileDevice::NoError)
        return fail(file.errorString());

    QJsonParseError parseError;
    const auto doc = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError)
        return fail(QStringLiteral("invalid JSON at byte %1 (%2)").arg(parseError.offset).arg(parseError.errorString()));
    if (!doc.isObject())
        return fail(QStringLiteral("expected a JSON object"));

    auto json = doc.object();
    const auto id = json.value("id");
    if (!id.isString() || id.toString().trimmed().isEmpty())
        return fail(id.isUndefined() ? QStringLiteral("missing id")
                                     : invalidValue(QStringLiteral("id"), id, QStringLiteral("a non-empty string")));
    const auto validationError = validateThemeFile(json);
    if (!validationError.isEmpty())
        return fail(validationError);

    auto background = json.value("background").toObject();
    background.remove("imagePath");
    if (background.contains("imageData")) {
        const auto encoded = background.value("imageData").toString();
        const auto decoded = QByteArray::fromBase64Encoding(encoded.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
        if (!decoded || decoded.decoded.isEmpty()) {
            return fail(invalidValue(QStringLiteral("background.imageData"), background.value("imageData"),
                                     QStringLiteral("a base64-encoded image")));
        }
    }
    if (json.contains("background"))
        json["background"] = background;
    json["builtin"] = false;

    QSet<QString> supplied;
    appendSuppliedFields(supplied, json);
    TerminalTheme theme = TerminalTheme::fromJson(json);
    {
        QMutexLocker locker(&m_mutex);
        if (!theme.parentThemeId.isEmpty() && !m_themes.contains(theme.parentThemeId)) {
            return fail(QStringLiteral("unknown parentThemeId '%1'").arg(theme.parentThemeId));
        }
        // A portable theme can intentionally derive from an installed
        // theme whose ID it shares. The imported theme gets a unique ID.
        const auto loadedId = theme.id;
        theme.id.clear();
        theme = theme.resolved([this, &supplied](const QString &id) {
            const auto parent = m_themes.value(id);
            if (!parent.id.isEmpty()) {
                auto source = parent.m_loadedJson.isEmpty() ? parent.toJson() : parent.m_loadedJson;
                // The selected theme supplies its own identity.
                source.remove("displayName");
                appendSuppliedFields(supplied, source);
            }
            return parent;
        });
        theme.id = loadedId;
    }
    // A trusted installed parent can contribute a local image, but an
    // external theme file never supplies a local path.
    if (theme.backgroundMode == TerminalTheme::Image && theme.backgroundImageData.isEmpty()
        && !theme.backgroundImagePath.isEmpty()) {
        theme.backgroundImageData = readImage(theme.backgroundImagePath);
    }
    theme.backgroundImagePath.clear();
    if (!theme.backgroundImageData.isEmpty() && QImage::fromData(theme.backgroundImageData).isNull()) {
        return fail(QStringLiteral("Invalid background.imageData. Expected a base64-encoded image."));
    }
    TerminalTheme defaults;
    auto defaultsJson = defaults.toJson();
    defaultsJson["monochrome"] = QJsonObject{{"enabled", defaults.monochrome},
                                             {"color", defaults.monochromeColor.name()}};
    appendDefaultedFields(loaded.defaultedFields, supplied, defaultsJson, theme.toJson());
    loaded.theme = std::move(theme);
    return loaded;
}

ThemeImportResult TerminalThemeManager::importThemeFile(const QString &path) {
    return saveImportedTheme(loadThemeFile(path));
}

ThemeImportResult TerminalThemeManager::saveImportedTheme(const LoadedThemeFile &loaded) {
    if (!loaded)
        return {{}, {}, loaded.error.isEmpty() ? QStringLiteral("No validated theme was supplied") : loaded.error};

    TerminalTheme theme = loaded.theme;
    const QString originalId = theme.id;
    auto fail = [&](const QString &reason) {
        return ThemeImportResult{{}, originalId, QStringLiteral("Could not import '%1': %2").arg(loaded.path, reason)};
    };
    theme.id.replace(QRegularExpression("[^a-zA-Z0-9_-]"), "_");
    if (theme.id.count('_') == theme.id.size())
        theme.id = QStringLiteral("imported_theme");
    theme.builtin = false;
    theme.backgroundImagePath.clear();

    QMutexLocker locker(&m_mutex);
    const QDir themesDir(userThemesDir());
    const QDir images(themesDir.absoluteFilePath("images"));
    const bool createdThemesDir = !themesDir.exists();
    QLockFile libraryLock(themesDir.absoluteFilePath(".import.lock"));
    QString extractedPath;
    bool createdImagesDir = false;
    auto removePartial = qScopeGuard([&] {
        if (!extractedPath.isEmpty()) {
            QFile::remove(extractedPath + QStringLiteral(".imported"));
            QFile::remove(extractedPath);
        }
        if (createdImagesDir)
            QDir().rmdir(images.absolutePath());
        libraryLock.unlock();
        if (createdThemesDir)
            QDir().rmdir(themesDir.absolutePath());
    });
    if (createdThemesDir && !themesDir.mkpath("."))
        return fail(QStringLiteral("Could not create theme directory '%1'").arg(themesDir.absolutePath()));
    if (!libraryLock.tryLock())
        return fail(QStringLiteral("Could not lock the theme directory '%1'").arg(themesDir.absolutePath()));

    // Other application instances can save themes after this registry loaded.
    QSet<QString> idsOnDisk;
    for (const auto &name : themesDir.entryList({"*.json", "*.5250theme"}, QDir::Files)) {
        QFile file(themesDir.filePath(name));
        if (file.open(QIODevice::ReadOnly))
            idsOnDisk.insert(QJsonDocument::fromJson(file.readAll()).object().value("id").toString());
    }
    auto imagePath = [&images](const QString &id) { return images.absoluteFilePath(id + ".png"); };
    theme.id = uniqueIdLocked(theme.id, [&](const QString &id) {
        const QFileInfo info(imagePath(id));
        const QFileInfo marker(info.absoluteFilePath() + QStringLiteral(".imported"));
        return idsOnDisk.contains(id) || info.exists() || info.isSymLink() || marker.exists() || marker.isSymLink();
    });

    if (!theme.backgroundImageData.isEmpty()) {
        if (QFileInfo(images.absolutePath()).isSymLink())
            return fail(QStringLiteral("Image directory '%1' is a symbolic link").arg(images.absolutePath()));
        if (!images.exists()) {
            if (!images.mkpath("."))
                return fail(QStringLiteral("Could not create image directory '%1'").arg(images.absolutePath()));
            createdImagesDir = true;
        }

        const QString path = imagePath(theme.id);
        const auto error = writeAtomic(path, theme.backgroundImageData);
        if (!error.isEmpty())
            return fail(QStringLiteral("Could not save image '%1': %2").arg(path, error));
        extractedPath = path;
        const auto digest = QCryptographicHash::hash(theme.backgroundImageData, QCryptographicHash::Sha256);
        const auto markerError = writeAtomic(path + QStringLiteral(".imported"), digest);
        if (!markerError.isEmpty())
            return fail(QStringLiteral("Could not record ownership of '%1': %2").arg(path, markerError));
        theme.backgroundImagePath = path;
    }

    const auto error = saveUserThemeLocked(theme);
    if (!error.isEmpty())
        return fail(error);
    removePartial.dismiss();
    libraryLock.unlock();
    locker.unlock();
    emit themeRegistered(theme.id);
    return {theme.id, originalId, {}};
}

ThemeExportResult TerminalThemeManager::exportThemeFile(const QString &id, const QString &path) const {
    const auto resolved = resolvedTheme(id);
    if (resolved.id.isEmpty()) {
        return {QFileInfo(path).absoluteFilePath(), id, false,
                QStringLiteral("Could not export theme '%1' to '%2': unknown theme ID").arg(id, path)};
    }
    return exportThemeFile(resolved, path);
}

ThemeExportResult TerminalThemeManager::exportThemeFile(const TerminalTheme &theme, const QString &path) const {
    ThemeExportResult result{QFileInfo(path).absoluteFilePath(), theme.id, false, {}};
    auto fail = [&](const QString &reason) {
        result.error = QStringLiteral("Could not export theme '%1' to '%2': %3").arg(result.id, result.path, reason);
        return result;
    };
    if (path.isEmpty())
        return fail(QStringLiteral("path must be a non-empty file path"));
    if (theme.id.isEmpty())
        return fail(QStringLiteral("missing theme ID"));

    TerminalTheme copy;
    {
        QMutexLocker locker(&m_mutex);
        copy = theme.resolved([this](const QString &id) { return m_themes.value(id); });
    }
    if (copy.backgroundMode == TerminalTheme::Image && copy.backgroundImageData.isEmpty()
        && !copy.backgroundImagePath.isEmpty()) {
        copy.backgroundImageData = readImage(copy.backgroundImagePath);
    }

    if (!copy.backgroundImageData.isEmpty() && QImage::fromData(copy.backgroundImageData).isNull())
        return fail(QStringLiteral("Invalid background.imageData. Expected image bytes."));

    // All values are explicit in the portable file. It works even when the
    // receiving machine has no copy of the original parent or image.
    copy.parentThemeId.clear();
    copy.backgroundImagePath.clear();
    const auto json = copy.toJson();
    const auto invalid = validateThemeFile(json);
    if (!invalid.isEmpty())
        return fail(invalid);
    const auto error = writeAtomic(result.path, QJsonDocument(json).toJson(QJsonDocument::Indented));
    if (!error.isEmpty())
        return fail(error);
    result.imageEmbedded = !copy.backgroundImageData.isEmpty();
    return result;
}

bool TerminalThemeManager::importTheme(const QString &filePath) {
    return bool(importThemeFile(filePath));
}

bool TerminalThemeManager::exportTheme(const QString &id, const QString &filePath) const {
    return bool(exportThemeFile(id, filePath));
}

bool TerminalThemeManager::exportTheme(const TerminalTheme &theme, const QString &filePath) const {
    return bool(exportThemeFile(theme, filePath));
}

} // namespace ui::themes
