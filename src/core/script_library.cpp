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
#include "script_library.h"
#include "core/macro_recorder.h"
#include <5250script/script_compiler.h>
#include <QDir>
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>

namespace core {

QString scriptsDirectory() {
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                  + "/scripts";
    QDir().mkpath(dir);
    return dir;
}

QFileInfoList listLibraryScripts() {
    return QDir(scriptsDirectory()).entryInfoList({"*.5250script"}, QDir::Files, QDir::Name);
}

static QString availableScriptPath(const QDir &dir, const QString &name) {
    QString path = dir.filePath(name + ".5250script");
    int suffix = 1;
    while (QFile::exists(path))
        path = dir.filePath(name + "_" + QString::number(suffix++) + ".5250script");
    return path;
}

static QString libraryLockPath(const QDir &dir) {
    return dir.filePath(".save.lock");
}

bool saveLibraryScript(const QString &name, const QString &script, QString &path) {
    const QString safeName = MacroRecorder::sanitizeFileName(name);
    const QDir dir(scriptsDirectory());
    path = dir.filePath(safeName + ".5250script");
    QLockFile lock(libraryLockPath(dir));
    lock.setStaleLockTime(0);
    if (!lock.tryLock(1000))
        return false;
    path = availableScriptPath(dir, safeName);

    QSaveFile file(path);
    const QByteArray data = script.toUtf8();
    return file.open(QIODevice::WriteOnly | QIODevice::Text)
        && file.write(data) == data.size() && file.flush() && file.commit();
}

QString importLibraryScript(const QString &sourcePath) {
    const QFileInfo source(sourcePath);
    const QString base = MacroRecorder::sanitizeFileName(
        source.completeBaseName().isEmpty() ? source.fileName() : source.completeBaseName());
    const QDir dir(scriptsDirectory());
    QLockFile lock(libraryLockPath(dir));
    lock.setStaleLockTime(0);
    if (!lock.tryLock(1000))
        return {};
    const QString path = availableScriptPath(dir, base);
    return QFile::copy(sourcePath, path) ? path : QString();
}

QString createScriptFromTemplate(const QString &name) {
    const QString script = QString(
        "# @script.name = %1\n"
        "# @script.description = \"\"\n"
        "# @script.version = \"1.0\"\n"
        "# @menu.path = %1\n"
        "\n"
        "EXPECT KEYBOARD UNLOCKED\n"
        "TYPE \"hello\"\n"
        "PRESS ENTER\n"
    ).arg(core::scripting::ScriptCompiler::quoteMetadataValue(name));
    QString path;
    return saveLibraryScript(name, script, path) ? path : QString();
}

} // namespace core
