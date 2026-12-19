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

#include "ui/themes/terminal_theme.h"
#include "ui/themes/terminal_theme_manager.h"
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest/QtTest>
#ifdef Q_OS_UNIX
#include <csignal>
#include <sys/resource.h>
#endif

using ui::themes::TerminalTheme;
using ui::themes::TerminalThemeManager;

// A theme file is untrusted input: its id must not pick where the embedded
// image is written, and a path it names must not be embedded on re-export.
class TestThemeImportPaths : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        QVERIFY(m_tmp.isValid());
        m_imagesDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                      + "/terminal_themes/images";
    }

    void traversalIdCannotWriteOutsideImagesDir() {
        // From <AppData>/terminal_themes/images, climb to the test's temporary
        // directory.
        const QString target = m_tmp.filePath("pwn");
        const QString relative = QDir(m_imagesDir).relativeFilePath(target);
        QVERIFY(relative.startsWith(".."));

        const QString id = importFile(themeJson(relative, pngData(), QString()));
        QVERIFY(!id.isEmpty());
        QVERIFY2(!QFile::exists(target + ".png"), "image written outside the themes directory");

        const TerminalTheme t = TerminalThemeManager::instance().theme(id);
        QVERIFY(!t.id.contains('/') && !t.id.contains('.'));
        const QFileInfo image(t.backgroundImagePath);
        QVERIFY(image.exists());
        QCOMPARE(image.absolutePath(), QFileInfo(m_imagesDir).absoluteFilePath());
        QVERIFY(TerminalThemeManager::instance().deleteUserTheme(id));
        QFile::remove(image.absoluteFilePath());
    }

    void deletingImportedThemeReleasesImageAndId() {
        auto &manager = TerminalThemeManager::instance();
        const auto json = themeJson("reusable-background", pngData(), {});
        const QString id = importFile(json);
        QVERIFY(!id.isEmpty());
        TerminalTheme edited = manager.theme(id);
        const QString path = edited.backgroundImagePath;
        QVERIFY(QFile::exists(path));
        edited.backgroundImageData.clear(); // Session Settings saves the image path.
        QVERIFY(manager.saveUserTheme(edited));
        QVERIFY(manager.deleteUserTheme(id));
        QVERIFY(!QFile::exists(path));
        const QString reimported = importFile(json);
        QCOMPARE(reimported, id);
        QVERIFY(manager.deleteUserTheme(reimported));
    }

    void sharedImportedImageSurvivesUntilLastReference() {
        auto &manager = TerminalThemeManager::instance();
        const QString id = importFile(themeJson("shared-background", pngData(), {}));
        QVERIFY(!id.isEmpty());
        const QString path = manager.theme(id).backgroundImagePath;
        TerminalTheme other;
        other.id = QStringLiteral("shared-background-user");
        other.backgroundMode = TerminalTheme::Image;
        other.backgroundImagePath = path;
        QVERIFY(manager.saveUserTheme(other));
        QVERIFY(manager.deleteUserTheme(id));
        QVERIFY(QFile::exists(path));
        QVERIFY(manager.deleteUserTheme(other.id));
        QVERIFY(!QFile::exists(path));
    }

    void deletingThemeKeepsOrdinaryLocalImage() {
        auto &manager = TerminalThemeManager::instance();
        QVERIFY(QDir().mkpath(m_imagesDir));
        const QString path = QDir(m_imagesDir).filePath("local-background.png");
        const auto remove = qScopeGuard([&] { QFile::remove(path); });
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write(pngData()) > 0);
        file.close();
        TerminalTheme theme;
        theme.id = "local-background";
        theme.backgroundMode = TerminalTheme::Image;
        theme.backgroundImagePath = path;
        QVERIFY(manager.saveUserTheme(theme));
        QVERIFY(manager.deleteUserTheme(theme.id));
        QVERIFY(QFile::exists(path));
    }

    void idWithNothingUsableGetsGeneratedName() {
        const QString id = importFile(themeJson(QString::fromUtf8("\xe4\xb8\xbb\xe9\xa2\x98"),
                                                QByteArray(), QString()));
        QVERIFY(id.startsWith(QStringLiteral("imported_theme")));
        QVERIFY(TerminalThemeManager::instance().deleteUserTheme(id));
    }

    void importedPathIsNotEmbeddedOnExport() {
        // A theme that only names a local file (no embedded data), such as a
        // private key, must not carry that file out on export.
        const QString secret = m_tmp.filePath("id_rsa");
        {
            QFile f(secret);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("-----BEGIN OPENSSH PRIVATE KEY-----\nsecret\n");
        }
        const QString id = importFile(themeJson("leaky", QByteArray(), secret));
        QVERIFY(!id.isEmpty());

        const QString out = m_tmp.filePath("exported.5250theme");
        QVERIFY(TerminalThemeManager::instance().exportTheme(id, out));
        QFile f(out);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray exported = f.readAll();
        QVERIFY2(!exported.contains(QByteArray("secret").toBase64().left(6)),
                 "private file embedded in the exported theme");
        const QJsonObject bg = QJsonDocument::fromJson(exported).object()
                                   .value("background").toObject();
        QVERIFY(!bg.contains("imageData"));
        QVERIFY(TerminalThemeManager::instance().deleteUserTheme(id));
    }

    // A theme the user points at a non-image file is not embedded either.
    void exportEmbedsOnlyImages() {
        const QString notImage = m_tmp.filePath("notes.txt");
        {
            QFile f(notImage);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("not an image");
        }
        TerminalTheme t = TerminalThemeManager::instance().resolvedTheme(
            TerminalThemeManager::defaultThemeId());
        t.id = QStringLiteral("export_only_images");
        t.builtin = false;
        t.backgroundMode = TerminalTheme::Image;
        t.backgroundImagePath = notImage;
        QVERIFY(TerminalThemeManager::instance().saveUserTheme(t));
        const QString out = m_tmp.filePath("only-images.5250theme");
        QVERIFY(TerminalThemeManager::instance().exportTheme(t.id, out));
        QFile f(out);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject bg = QJsonDocument::fromJson(f.readAll()).object()
                                   .value("background").toObject();
        QVERIFY(!bg.contains("imageData"));
        QVERIFY(TerminalThemeManager::instance().deleteUserTheme(t.id));
    }

    void failedExportPreservesPreviousTheme() {
#ifndef Q_OS_UNIX
        QSKIP("Needs RLIMIT_FSIZE to fail a buffered write");
#else
        const QString path = m_tmp.filePath("previous.5250theme");
        auto &manager = TerminalThemeManager::instance();
        TerminalTheme theme;
        theme.id = "previous";
        QVERIFY(manager.exportTheme(theme, path));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray previous = file.readAll();
        QVERIFY(!previous.isEmpty());
        file.close();

        struct rlimit original;
        QCOMPARE(getrlimit(RLIMIT_FSIZE, &original), 0);
        const auto handler = std::signal(SIGXFSZ, SIG_IGN);
        const auto restore = qScopeGuard([&] {
            setrlimit(RLIMIT_FSIZE, &original);
            std::signal(SIGXFSZ, handler);
        });
        struct rlimit limit = original;
        limit.rlim_cur = 0;
        QCOMPARE(setrlimit(RLIMIT_FSIZE, &limit), 0);
        theme.displayName = "Replacement";
        const bool exported = manager.exportTheme(theme, path);
        QCOMPARE(setrlimit(RLIMIT_FSIZE, &original), 0);

        QVERIFY(!exported);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), previous);
#endif
    }

    void deletesLoadedSourcesAfterSavingEdits() {
        QDir directory(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                       + "/terminal_themes");
        QVERIFY(directory.mkpath("."));
        TerminalTheme theme;
        theme.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString json = directory.filePath("backup-" + theme.id + ".json");
        const QString legacy = directory.filePath("copied-" + theme.id + ".5250theme");
        const auto cleanup = qScopeGuard([&] {
            QFile::remove(json);
            QFile::remove(legacy);
        });
        auto &manager = TerminalThemeManager::instance();
        QVERIFY(manager.exportTheme(theme, json));
        QVERIFY(manager.exportTheme(theme, legacy));
        manager.loadUserThemes();
        QVERIFY(manager.hasTheme(theme.id));
        theme.displayName = "Edited";
        QVERIFY(manager.saveUserTheme(theme));
        QVERIFY(!QFile::exists(directory.filePath(theme.id + ".json")));

        QVERIFY(manager.deleteUserTheme(theme.id));
        QVERIFY(!QFile::exists(json));
        QVERIFY(!QFile::exists(legacy));
        manager.loadUserThemes();
        QVERIFY(!manager.hasTheme(theme.id));
    }

    void keepsThemeRegisteredWhenSourceRemovalFails() {
        QDir directory(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                       + "/terminal_themes");
        QVERIFY(directory.mkpath("."));
        TerminalTheme theme;
        theme.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString path = directory.filePath("copied-" + theme.id + ".5250theme");
        const auto cleanup = qScopeGuard([&] {
            QFile::remove(path);
            QDir().rmdir(path);
        });
        auto &manager = TerminalThemeManager::instance();
        QVERIFY(manager.exportTheme(theme, path));
        manager.loadUserThemes();
        QVERIFY(manager.hasTheme(theme.id));
        QVERIFY(QFile::remove(path));
        QVERIFY(QDir().mkdir(path));
        QSignalSpy removed(&manager, &TerminalThemeManager::themeRemoved);
        QVERIFY(!manager.deleteUserTheme(theme.id));
        QVERIFY(manager.hasTheme(theme.id));
        QVERIFY(removed.isEmpty());

        QVERIFY(QDir().rmdir(path));
        QVERIFY(manager.deleteUserTheme(theme.id));
        QCOMPARE(removed.size(), 1);
    }

    void preservesSourceOfAnotherThemeWhenFilenameMatchesId() {
        QDir directory(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                       + "/terminal_themes");
        QVERIFY(directory.mkpath("."));
        TerminalTheme newcomer;
        newcomer.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString path = directory.filePath(newcomer.id + ".json");
        const QString newPath = directory.filePath(newcomer.id + "_1.json");
        const auto cleanup = qScopeGuard([&] {
            QFile::remove(path);
            QFile::remove(newPath);
        });
        TerminalTheme existing;
        existing.id = newcomer.id + "-existing";
        auto &manager = TerminalThemeManager::instance();
        QVERIFY(manager.exportTheme(existing, path));
        manager.loadUserThemes();
        QVERIFY(manager.saveUserTheme(newcomer));
        QVERIFY(manager.deleteUserTheme(existing.id));
        QVERIFY(!QFile::exists(path));
        QVERIFY(QFile::exists(newPath));
        manager.loadUserThemes();
        QVERIFY(manager.hasTheme(newcomer.id));
        QVERIFY(manager.deleteUserTheme(newcomer.id));
    }

    void leavesSourceAloneWhenFileNowContainsAnotherTheme() {
        QDir directory(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                       + "/terminal_themes");
        QVERIFY(directory.mkpath("."));
        TerminalTheme theme;
        theme.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString path = directory.filePath("copied-" + theme.id + ".5250theme");
        const auto cleanup = qScopeGuard([&] { QFile::remove(path); });
        auto &manager = TerminalThemeManager::instance();
        QVERIFY(manager.exportTheme(theme, path));
        manager.loadUserThemes();
        QVERIFY(manager.hasTheme(theme.id));

        TerminalTheme replacement;
        replacement.id = theme.id + "-replacement";
        QVERIFY(manager.exportTheme(replacement, path));
        QVERIFY(manager.deleteUserTheme(theme.id));
        QVERIFY(QFile::exists(path));
        manager.loadUserThemes();
        QVERIFY(manager.hasTheme(replacement.id));
        QVERIFY(manager.deleteUserTheme(replacement.id));
    }

    void loadThemeFileReportsErrorsAndDefaults() {
        auto &manager = TerminalThemeManager::instance();
        const QString path = m_tmp.filePath("validate.5250theme");

        const auto missing = manager.loadThemeFile(path);
        QVERIFY(!missing);
        QVERIFY(missing.error.contains(path));

        auto writeAndLoad = [&](const QByteArray &bytes) {
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
                qFatal("Could not write validation fixture");
            file.close();
            return manager.loadThemeFile(path);
        };

        QVERIFY(writeAndLoad("{broken").error.contains("invalid JSON"));
        QVERIFY(writeAndLoad("[]").error.contains("JSON object"));
        QVERIFY(writeAndLoad("{}").error.contains("missing id"));
        auto invalid = writeAndLoad(R"({"id":"theme","colors":{"green":"not-a-color"}})");
        QVERIFY(!invalid);
        QVERIFY(invalid.error.contains("colors.green"));
        QVERIFY(invalid.error.contains("not-a-color"));

        invalid = writeAndLoad(R"({"id":"theme","parentThemeId":"missing-parent"})");
        QVERIFY(!invalid);
        QVERIFY(invalid.error.contains("missing-parent"));
        invalid = writeAndLoad(R"({"id":"theme","background":{"imageData":"invalid"}})");
        QVERIFY(!invalid);
        QVERIFY(invalid.error.contains("background.imageData"));
        invalid = writeAndLoad(R"({"id":"theme","background":{"screenOpacity":1.5}})");
        QVERIFY(!invalid);
        QVERIFY(invalid.error.contains("background.screenOpacity"));

        const auto loaded = writeAndLoad(themeJson("theme-defaults-test", pngData(), "/foreign/file.png"));
        QVERIFY(loaded);
        QCOMPARE(loaded.theme.displayName, QString("Imported"));
        QVERIFY(loaded.theme.backgroundImagePath.isEmpty());
        QCOMPARE(QImage::fromData(loaded.theme.backgroundImageData).pixelColor(0, 0), QColor(Qt::red));
        QVERIFY(loaded.defaultedFields.contains("font.family"));
        QVERIFY(loaded.defaultedFields.contains("background.imageOpacity"));
        QVERIFY(!loaded.defaultedFields.contains("background.color"));
        QVERIFY(!manager.hasTheme(loaded.theme.id));
        QVERIFY(!QFile::exists(QDir(m_imagesDir).absoluteFilePath(loaded.theme.id + ".png")));
    }

    void importReportsAssignedIdAndRollsBackImageOnFailure() {
        auto &manager = TerminalThemeManager::instance();
        QDir directory(QFileInfo(m_imagesDir).absolutePath());
        QVERIFY(directory.mkpath("."));
        const QString originalId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString inputPath = m_tmp.filePath("import.5250theme");
        QFile input(inputPath);
        QVERIFY(input.open(QIODevice::WriteOnly));
        const auto originalJson = themeJson(originalId, pngData(), QString());
        QCOMPARE(input.write(originalJson), originalJson.size());
        input.close();

        const QString blockedDestination = originalId + ".json";
        QVERIFY(directory.mkdir(blockedDestination));
        const auto removeDirectory = qScopeGuard([&] { directory.rmdir(blockedDestination); });
        const auto before = manager.availableThemes();
        const auto failed = manager.importThemeFile(inputPath);
        QVERIFY(!failed);
        QVERIFY(failed.error.contains(inputPath));
        QVERIFY(failed.error.contains(blockedDestination));
        QCOMPARE(manager.availableThemes(), before);
        QVERIFY(!QFile::exists(QDir(m_imagesDir).filePath(originalId + ".png")));
        QVERIFY(directory.rmdir(blockedDestination));

        const auto first = manager.importThemeFile(inputPath);
        QVERIFY(first);
        QCOMPARE(first.originalId, originalId);
        QCOMPARE(first.id, originalId);
        const auto second = manager.importThemeFile(inputPath);
        QVERIFY(second);
        QCOMPARE(second.originalId, first.originalId);
        QVERIFY(second.id != first.id);
        const auto firstTheme = manager.theme(first.id);
        const auto secondTheme = manager.theme(second.id);
        QVERIFY(!firstTheme.builtin && !secondTheme.builtin);
        QVERIFY(QFile::exists(firstTheme.backgroundImagePath));
        QVERIFY(QFile::exists(secondTheme.backgroundImagePath));
        QVERIFY(firstTheme.backgroundImagePath != secondTheme.backgroundImagePath);
        QVERIFY(manager.deleteUserTheme(first.id));
        QVERIFY(manager.deleteUserTheme(second.id));
        QVERIFY(!QFile::exists(firstTheme.backgroundImagePath));
        QVERIFY(!QFile::exists(secondTheme.backgroundImagePath));
    }

    void exportRejectsInvalidEmbeddedImageWithoutReplacingFile() {
        auto &manager = TerminalThemeManager::instance();
        const QString path = m_tmp.filePath("existing-output.5250theme");
        QFile original(path);
        QVERIFY(original.open(QIODevice::WriteOnly));
        QCOMPARE(original.write("existing"), qint64(8));
        original.close();

        TerminalTheme theme;
        theme.id = "invalid-embedded-image";
        theme.backgroundMode = TerminalTheme::Image;
        theme.backgroundImageData = "not an image";
        const auto result = manager.exportThemeFile(theme, path);
        QVERIFY(!result);
        QVERIFY(result.error.contains(path));
        QVERIFY(result.error.contains("background.imageData"));
        QVERIFY(original.open(QIODevice::ReadOnly));
        QCOMPARE(original.readAll(), QByteArray("existing"));
    }

    void portableThemeCanDeriveFromAnInstalledThemeWithTheSameId() {
        auto &manager = TerminalThemeManager::instance();
        TerminalTheme parent;
        parent.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        parent.backgroundColor = QColor("#aec3db");
        manager.registerTheme(parent);
        const auto removeParent = qScopeGuard([&] { manager.deleteUserTheme(parent.id); });

        const QString path = m_tmp.filePath("same-id-child.5250theme");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        const auto input = QJsonDocument(QJsonObject{{"id", parent.id}, {"parentThemeId", parent.id}}).toJson();
        QCOMPARE(file.write(input), input.size());
        file.close();

        const auto loaded = manager.loadThemeFile(path);
        QVERIFY(loaded);
        QCOMPARE(loaded.theme.id, parent.id);
        QCOMPARE(loaded.theme.backgroundColor, parent.backgroundColor);
        const auto imported = manager.saveImportedTheme(loaded);
        QVERIFY(imported);
        const auto removeImported = qScopeGuard([&] { manager.deleteUserTheme(imported.id); });
        QCOMPARE(imported.originalId, parent.id);
        QVERIFY(imported.id != parent.id);
        QCOMPARE(manager.resolvedTheme(imported.id).backgroundColor, parent.backgroundColor);
    }

    void exportIsStandaloneAndEmbedsImages() {
        auto &manager = TerminalThemeManager::instance();
        TerminalTheme parent;
        parent.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        parent.backgroundMode = TerminalTheme::Image;
        parent.backgroundImageData = pngData();
        parent.fontSize = 21;
        parent.colorBlue = QColor("#abcdef");
        manager.registerTheme(parent);
        const auto deleteParent = qScopeGuard([&] { manager.deleteUserTheme(parent.id); });

        const QString inputPath = m_tmp.filePath("child.5250theme");
        QFile input(inputPath);
        QVERIFY(input.open(QIODevice::WriteOnly));
        const QJsonObject child{{"id", "portable-theme-child"}, {"parentThemeId", parent.id},
                                {"font", QJsonObject{{"family", "Monospace"}}}};
        const auto bytes = QJsonDocument(child).toJson();
        QCOMPARE(input.write(bytes), bytes.size());
        input.close();

        const auto loaded = manager.loadThemeFile(inputPath);
        QVERIFY(loaded);
        QCOMPARE(loaded.theme.fontFamily, QString("Monospace"));
        QCOMPARE(loaded.theme.fontSize, 21);
        QCOMPARE(loaded.theme.colorBlue, parent.colorBlue);
        QVERIFY(!loaded.defaultedFields.contains("font.size"));

        const QString outputPath = m_tmp.filePath("standalone.5250theme");
        const auto unknown = manager.exportThemeFile("unknown-theme-for-export-test", outputPath);
        QVERIFY(!unknown);
        QVERIFY(unknown.error.contains(outputPath));
        QVERIFY(!QFile::exists(outputPath));
        const auto output = manager.exportThemeFile(loaded.theme, outputPath);
        QVERIFY(output);
        QCOMPARE(output.path, outputPath);
        QCOMPARE(output.id, loaded.theme.id);
        QVERIFY(output.imageEmbedded);
        QVERIFY(manager.deleteUserTheme(parent.id));

        const auto portableTheme = manager.loadThemeFile(output.path);
        QVERIFY(portableTheme);
        QVERIFY(portableTheme.theme.parentThemeId.isEmpty());
        QVERIFY(portableTheme.theme.backgroundImagePath.isEmpty());
        QCOMPARE(portableTheme.theme.backgroundImageData, parent.backgroundImageData);
        QCOMPARE(portableTheme.theme.fontSize, 21);
        QCOMPARE(portableTheme.theme.colorBlue, parent.colorBlue);

        const auto unwritable = manager.exportThemeFile(loaded.theme, m_tmp.path());
        QVERIFY(!unwritable);
        QVERIFY(unwritable.error.contains(m_tmp.path()));
    }

  private:
    static QByteArray pngData() {
        QImage img(2, 2, QImage::Format_RGB32);
        img.fill(Qt::red);
        QByteArray data;
        QBuffer buf(&data);
        buf.open(QIODevice::WriteOnly);
        img.save(&buf, "PNG");
        return data;
    }

    static QByteArray themeJson(const QString &id, const QByteArray &image,
                                const QString &imagePath) {
        QJsonObject bg{{"mode", "image"}, {"color", "#000000"}};
        if (!image.isEmpty())
            bg["imageData"] = QString::fromLatin1(image.toBase64());
        if (!imagePath.isEmpty())
            bg["imagePath"] = imagePath;
        QJsonObject theme{{"id", id}, {"displayName", "Imported"}, {"background", bg}};
        return QJsonDocument(theme).toJson();
    }

    // Imports the JSON and returns the id the manager registered for it.
    QString importFile(const QByteArray &json) {
        const QString path = m_tmp.filePath("in.5250theme");
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly))
            return QString();
        f.write(json);
        f.close();
        const QStringList before = TerminalThemeManager::instance().availableThemes();
        if (!TerminalThemeManager::instance().importTheme(path))
            return QString();
        for (const QString &id : TerminalThemeManager::instance().availableThemes())
            if (!before.contains(id))
                return id;
        return QString();
    }

    QTemporaryDir m_tmp;
    QString m_imagesDir;
};

QTEST_MAIN(TestThemeImportPaths)
#include "test_theme_import_paths.moc"
