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

#include "../main_window.h"
#include "agent/tool_definitions.h"
#include "ui/themes/terminal_theme_manager.h"

#include <QBuffer>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QRegularExpression>

#ifdef Q_OS_UNIX
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#elif defined(Q_OS_WIN)
#include <io.h>
#include <qt_windows.h>
#endif

namespace {

// Keep QImageReader's suffix hint when QFile opens an existing descriptor.
class BackgroundImageFile : public QFile {
public:
    explicit BackgroundImageFile(const QString &path) : QFile(path), m_path(path) {}

    QString fileName() const override { return m_path; }

private:
    const QString m_path;
};

bool openBackgroundImageFile(QFile &file, QString &error) {
    const QString path = file.fileName();
    const QFileInfo source(path);
    const auto notRegular = QStringLiteral("The path must refer to a regular file.");
    if (path.contains(QChar::Null) || !source.isFile()) {
        error = notRegular;
        return false;
    }

#ifdef Q_OS_UNIX
    if (source.isNativePath()) {
        // A regular file can be replaced by a FIFO after the path check.
        const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            error = QString::fromLocal8Bit(std::strerror(errno));
            return false;
        }
        struct stat status {};
        if (::fstat(fd, &status) != 0 || !S_ISREG(status.st_mode)) {
            ::close(fd);
            error = notRegular;
            return false;
        }
        if (file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle))
            return true;
        ::close(fd);
        error = file.errorString();
        return false;
    }
#endif

    if (!file.open(QIODevice::ReadOnly)) {
        error = file.errorString();
        return false;
    }

#ifdef Q_OS_WIN
    if (source.isNativePath() &&
        (file.handle() < 0 || GetFileType(reinterpret_cast<HANDLE>(_get_osfhandle(file.handle()))) != FILE_TYPE_DISK)) {
        file.close();
        error = notRegular;
        return false;
    }
#endif
    return true;
}


std::optional<double> themeFraction(const QJsonObject &args, const char *key, QString &error) {
    const auto value = args.value(QLatin1String(key));
    if (value.isUndefined())
        return {};
    if (!value.isDouble() || value.toDouble() < 0 || value.toDouble() > 1) {
        if (error.isEmpty())
            error = QString("Parameter %1 must be a number from 0 to 1.").arg(QLatin1String(key));
        return {};
    }
    return value.toDouble();
}

} // namespace

QJsonObject MainWindow::runSessionThemeTool(Session *session, const QString &name, const QJsonObject &args) {
    if (name == agent::kToolThemeSetImage) {
        const QString path = args.value("path").toString();
        if (path.trimmed().isEmpty())
            return {{"error", "Parameter path must be a non-empty image file path."}};
        const auto layoutArg = args.value("layout");
        const QString layout = layoutArg.isUndefined() ? QStringLiteral("stretch") : layoutArg.toString();
        if (layout != "stretch" && layout != "tile" && layout != "center" && layout != "fit")
            return {{"error", "Parameter layout must be stretch, tile, center or fit."}};
        QString error;
        const auto opacity = themeFraction(args, "opacity", error);
        const auto screenOpacity = themeFraction(args, "screen_opacity", error);
        if (!error.isEmpty())
            return {{"error", error}};

        BackgroundImageFile file(path);
        if (!openBackgroundImageFile(file, error))
            return {{"error", QString("Could not read background image '%1': %2").arg(path, error)}};
        QImageReader reader(&file);
        reader.setAutoTransform(true);
        const auto image = reader.read();
        if (image.isNull())
            return {{"error", QString("Could not read background image '%1': %2").arg(path, reader.errorString())}};
        QByteArray encoded;
        QBuffer buffer(&encoded);
        if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG"))
            return {{"error", QString("Could not decode background image '%1' for session use.").arg(path)}};

        auto &settings = session->themeOverrides;
        settings.backgroundImage = std::move(encoded);
        settings.imagePath = QFileInfo(path).absoluteFilePath();
        settings.imageLayout = ui::themes::TerminalTheme::imageLayoutFromString(layout);
        settings.imageOpacity = opacity;
        settings.screenOpacity = screenOpacity;
        refreshSessionTheme(session);
        return {{"path", settings.imagePath}, {"layout", layout}};
    }

    if (name == agent::kToolThemeSetColor) {
        const QString color = args.value("color").toString();
        static const QRegularExpression rgb(QStringLiteral("\\A#[0-9A-Fa-f]{6}\\z"));
        if (!rgb.match(color).hasMatch())
            return {{"error", "Parameter color must be a #RRGGBB color."}};
        session->themeOverrides.backgroundColor = QColor(color);
        refreshSessionTheme(session);
        return {{"color", color}};
    }

    if (name == agent::kToolThemeRemoveImage) {
        auto &settings = session->themeOverrides;
        settings.backgroundImage = QByteArray();
        settings.imagePath.clear();
        settings.imageOpacity.reset();
        settings.screenOpacity.reset();
        refreshSessionTheme(session);
        return {{"hasImage", false}};
    }

    if (name == agent::kToolThemeSetCrt) {
        QString error;
        const auto scanlines = themeFraction(args, "scanline_intensity", error);
        const auto glow = themeFraction(args, "glow_radius", error);
        const auto curvature = themeFraction(args, "curvature", error);
        const auto bloom = themeFraction(args, "phosphor_bloom", error);
        if (!error.isEmpty())
            return {{"error", error}};

        auto &settings = session->themeOverrides;
        settings.crtEnabled = true;
        settings.scanlines = scanlines;
        settings.glow = glow;
        settings.curvature = curvature;
        settings.bloom = bloom;
        refreshSessionTheme(session);
        return {{"enabled", true}};
    }

    if (name == agent::kToolThemeRemoveCrt) {
        session->themeOverrides.crtEnabled = false;
        refreshSessionTheme(session);
        return {{"enabled", false}};
    }

    if (name == agent::kToolThemeReset) {
        const auto &settings = session->themeOverrides;
        QJsonArray cleared;
        if (settings.backgroundImage) cleared.append("background_image");
        if (settings.backgroundColor.isValid()) cleared.append("background_color");
        if (settings.screenOpacity) cleared.append("screen_opacity");
        if (settings.crtEnabled) cleared.append("crt");
        if (settings.fileTheme) cleared.append("theme");
        session->themeOverrides = {};
        refreshSessionTheme(session);
        return {{"id", effectiveTerminalTheme(session).id}, {"cleared", cleared}};
    }

    if (name == agent::kToolThemeSetFromFile) {
        const QString path = args.value("path").toString();
        if (path.trimmed().isEmpty())
            return {{"error", "Parameter path must be a non-empty theme file path."}};
        const auto save = args.value("save_as_user_theme");
        if (!save.isUndefined() && !save.isBool())
            return {{"error", "Parameter save_as_user_theme must be a boolean."}};
        auto &manager = ui::themes::TerminalThemeManager::instance();
        const auto loaded = manager.loadThemeFile(path);
        if (!loaded)
            return {{"error", loaded.error}};

        auto theme = loaded.theme;
        QString userId;
        if (save.toBool()) {
            const auto imported = manager.saveImportedTheme(loaded);
            if (!imported)
                return {{"error", QString("Could not save theme from '%1': %2").arg(path, imported.error)}};
            userId = imported.id;
            theme = manager.resolvedTheme(userId);
        }

        auto &settings = session->themeOverrides;
        settings.fileTheme = std::move(theme);
        settings.filePath = QFileInfo(path).absoluteFilePath();
        settings.userThemeId = userId;
        refreshSessionTheme(session);
        const auto current = effectiveTerminalTheme(session);
        QJsonObject result{{"id", current.id}, {"displayName", current.displayName},
            {"original_id", loaded.theme.id}, {"has_background_image", !session->bgImage.isNull()},
            {"crt_enabled", current.crtEffectEnabled},
            {"defaulted_fields", QJsonArray::fromStringList(loaded.defaultedFields)}};
        if (!userId.isEmpty())
            result["user_theme_id"] = userId;
        return result;
    }

    if (name == agent::kToolThemeExport) {
        const auto exported = ui::themes::TerminalThemeManager::instance().exportThemeFile(
            effectiveTerminalTheme(session), args.value("path").toString());
        if (!exported)
            return {{"error", exported.error}};
        return {{"id", exported.id}, {"path", exported.path}, {"image_embedded", exported.imageEmbedded}};
    }

    const auto theme = effectiveTerminalTheme(session);
    using Theme = ui::themes::TerminalTheme;
    const auto &overrides = session->themeOverrides;
    const bool hasImage = !session->bgImage.isNull();
    QJsonObject background{{"color", theme.backgroundColor.name()},
                                 {"hasImage", hasImage},
                                 {"layout", Theme::imageLayoutToString(theme.backgroundImageLayout)},
                                 {"opacity", theme.backgroundImageOpacity},
                                 {"screen_opacity", theme.screenBackgroundOpacity}};
    if (hasImage && !overrides.imagePath.isEmpty())
        background["path"] = overrides.imagePath;
    const QJsonObject crt{{"enabled", theme.crtEffectEnabled},
                          {"scanline_intensity", theme.crtScanlineIntensity},
                          {"glow_radius", theme.crtGlowRadius},
                          {"curvature", theme.crtCurvature},
                          {"phosphor_bloom", theme.crtPhosphorBloom}};
    QJsonObject result{{"id", theme.id}, {"displayName", theme.displayName},
                       {"background", background}, {"crt", crt}};
    if (!overrides.userThemeId.isEmpty()) {
        result["source"] = "user_theme";
        result["user_theme_id"] = overrides.userThemeId;
    } else if (overrides.fileTheme) {
        result["source"] = "file";
        result["path"] = overrides.filePath;
    } else {
        result["source"] = "profile";
    }
    return result;
}
