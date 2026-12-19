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
#include "core/aid_key_map.h"
#include "core/macro_to_script.h"
#include "core/script_config.h"
#include "core/script_library.h"
#include "ui/dialogs/script_editor_window.h"
#include "ui/dialogs/script_input_dialog.h"
#include <5250script/script_compiler.h>
#include <5250script/script_executor.h>
#include <5250script/script_parser.h>
#include <QtUiStyle/BaseFramelessDialog.h>
#include <QtUiStyle/StyledMessageBox.h>
#include "ui/widgets/Q5250ScreenWidget/screen_buffer_adapter.h"
#include <QApplication>
#include <QDesktopServices>
#include <QDir>
#include "core/read_text_file.h"
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <memory>

static QString scriptsDir() { return core::scriptsDirectory(); }

// ---------------------------------------------------------------------------
// Record
// ---------------------------------------------------------------------------

void MainWindow::onRecordScript() {
    if (m_activeIndex < 0 || m_activeIndex >= m_sessions.size()) return;
    Session *s = m_sessions[m_activeIndex];

    if (!s->macroRecorder) {
        s->macroRecorder = new core::MacroRecorder(s->container);
    }

    // Prevent recording during playback
    if (s->macroRecorder->isPlaying()) {
        qt_ui_style::StyledMessageBox::information(this, "Recording",
            "Cannot record while a macro is playing.");
        m_scriptRecordAction->setChecked(false);
        return;
    }

    if (s->macroRecorder->isRecording()) {
        // Stop recording
        s->macroRecorder->stopRecording();

        // Ask for script name
        auto *dlg = new qt_ui_style::BaseFramelessDialog(this);
        dlg->setWindowTitle("Save Script");
        dlg->setFixedWidth(360);

        auto *label = new QLabel("Script name:", dlg);
        auto *nameEdit = new QLineEdit(dlg);
        nameEdit->setText("Untitled");
        nameEdit->selectAll();

        auto *btnLayout = new QHBoxLayout();
        auto *saveBtn = new QPushButton("Save", dlg);
        auto *cancelBtn = new QPushButton("Discard", dlg);
        btnLayout->addStretch();
        btnLayout->addWidget(saveBtn);
        btnLayout->addWidget(cancelBtn);

        dlg->contentLayout()->setContentsMargins(12, 8, 12, 12);
        dlg->contentLayout()->setSpacing(8);
        dlg->contentLayout()->addWidget(label);
        dlg->contentLayout()->addWidget(nameEdit);
        dlg->contentLayout()->addLayout(btnLayout);

        connect(saveBtn, &QPushButton::clicked, dlg, &QDialog::accept);
        connect(cancelBtn, &QPushButton::clicked, dlg, &QDialog::reject);
        connect(nameEdit, &QLineEdit::returnPressed, dlg, &QDialog::accept);

        int result = dlg->exec();
        QString name = nameEdit->text().trimmed();
        delete dlg;

        // Session may have been closed while the dialog was open
        if (m_activeIndex < 0 || m_activeIndex >= m_sessions.size()
            || m_sessions[m_activeIndex] != s) {
            return;
        }

        m_scriptRecordAction->setChecked(false);
        m_scriptStopAction->setEnabled(false);
        if (s->macroLabel) s->macroLabel->setText("");

        if (result == QDialog::Accepted && !name.isEmpty()) {
            core::Macro macro = s->macroRecorder->finishRecording(name);
            const QString scriptText = core::macroToScript(macro);
            QString path;
            if (core::saveLibraryScript(name, scriptText, path)) {
                qt_ui_style::StyledMessageBox::information(this, "Script Saved",
                    QString("Script '%1' saved with %2 steps.")
                        .arg(name).arg(macro.steps.size()));
            } else {
                qt_ui_style::BaseFramelessDialog recovery(this);
                recovery.setWindowTitle("Save Failed");
                recovery.resize(560, 360);
                auto *message = new QLabel(QString("Could not save script to:\n%1\n\n"
                                                   "Copy the generated script below to recover it.").arg(path),
                                           &recovery);
                message->setTextFormat(Qt::PlainText);
                message->setWordWrap(true);
                auto *script = new QPlainTextEdit(scriptText, &recovery);
                script->setReadOnly(true);
                auto *close = new QPushButton("Close", &recovery);
                connect(close, &QPushButton::clicked, &recovery, &QDialog::accept);
                recovery.contentLayout()->setContentsMargins(12, 8, 12, 12);
                recovery.contentLayout()->setSpacing(8);
                recovery.contentLayout()->addWidget(message);
                recovery.contentLayout()->addWidget(script);
                recovery.contentLayout()->addWidget(close, 0, Qt::AlignRight);
                recovery.exec();
            }
        } else {
            s->macroRecorder->discardRecording();
        }
    } else {
        // Start recording
        s->macroRecorder->startRecording();
        m_scriptRecordAction->setChecked(true);
        m_scriptStopAction->setEnabled(true);
        if (s->macroLabel) {
            s->macroLabel->setText("REC");
        }
    }
}

// ---------------------------------------------------------------------------
// Stop (recording or playback)
// ---------------------------------------------------------------------------

void MainWindow::onStopExecution() {
    if (m_activeIndex < 0 || m_activeIndex >= m_sessions.size()) return;
    Session *s = m_sessions[m_activeIndex];

    if (s->macroRecorder && s->macroRecorder->isRecording()) {
        s->macroRecorder->stopRecording();
        s->macroRecorder->discardRecording();
        m_scriptRecordAction->setChecked(false);
    }
    if (s->macroRecorder && s->macroRecorder->isPlaying()) {
        s->macroRecorder->stopPlayback();
    }
    // Stop also cancels a startup script queued behind the running one,
    // rather than starting it the moment the user stopped scripting
    if (s->startupScriptQueued) {
        QObject::disconnect(s->startupScriptQueued);
        s->startupScriptQueued = {};
        LOG_INFO("Startup script: queued run cancelled by Stop");
    }
    if (s->scriptExecutor && s->scriptExecutor->isRunning()) {
        s->scriptExecutor->stop();
    }
    m_scriptStopAction->setEnabled(false);
    if (s->macroLabel) s->macroLabel->setText("");
}

// ---------------------------------------------------------------------------
// Dynamic Scripts submenu
// ---------------------------------------------------------------------------

void MainWindow::rebuildScriptsSubmenu() {
    m_scriptsSubmenu->clear();

    QDir dir(scriptsDir());
    QFileInfoList entries = dir.entryInfoList({"*.5250script"}, QDir::Files, QDir::Name);

    if (entries.isEmpty()) {
        QAction *empty = m_scriptsSubmenu->addAction("(No scripts)");
        empty->setEnabled(false);
        return;
    }

    // Track created submenus by path prefix for reuse
    QMap<QString, QMenu *> submenus;

    for (const QFileInfo &fi : entries) {
        QString path = fi.absoluteFilePath();

        // Read file to extract metadata
        QFile file(path);
        core::scripting::ScriptMetadata meta;
        if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            meta = core::scripting::ScriptCompiler::extractMetadata(
                QString::fromUtf8(file.readAll()));
            file.close();
        }

        QString displayName = meta.name().isEmpty() ? fi.baseName() : meta.name();
        QString menuPath = meta.menuPath().isEmpty() ? displayName : meta.menuPath();

        // Split menu path and create nested submenus
        QStringList parts = menuPath.split(QRegularExpression(QStringLiteral("[/\\\\]")), Qt::SkipEmptyParts);
        if (parts.isEmpty())
            parts << displayName;

        // The leaf name is the last part
        QString leafName = parts.takeLast();

        // Walk the path, creating submenus as needed
        QMenu *parent = m_scriptsSubmenu;
        QString currentPath;
        for (const QString &part : parts) {
            if (!currentPath.isEmpty())
                currentPath += '/';
            currentPath += part;
            if (!submenus.contains(currentPath)) {
                submenus[currentPath] = parent->addMenu(part);
            }
            parent = submenus[currentPath];
        }

        // Add the leaf menu with Run/Edit/Delete actions
        QMenu *leaf = parent->addMenu(leafName);
        connect(leaf->addAction("Run"), &QAction::triggered, this,
            [this, path]() { onRunScript(path); });
        connect(leaf->addAction("Edit"), &QAction::triggered, this,
            [this, path]() { onEditScript(path); });
        connect(leaf->addAction("Delete"), &QAction::triggered, this,
            [this, path]() { onDeleteScript(path); });
    }
}

// ---------------------------------------------------------------------------
// Run script
// ---------------------------------------------------------------------------

void MainWindow::onRunScript(const QString &path) {
    if (m_activeIndex < 0 || m_activeIndex >= m_sessions.size()) return;
    Session *s = m_sessions[m_activeIndex];

    // Stop any running script first
    if (s->scriptExecutor && s->scriptExecutor->isRunning()) {
        s->scriptExecutor->stop();
        if (s->macroLabel) s->macroLabel->setText("");
    }

    // Load script text
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        qt_ui_style::StyledMessageBox::information(this, "Run Script",
            "Could not open script file.");
        return;
    }
    QString scriptText = QString::fromUtf8(file.readAll());
    file.close();

    // Parse
    core::scripting::ScriptParser parser;
    auto parseResult = parser.parse(scriptText);
    if (parseResult.hasErrors()) {
        QStringList errMsgs;
        for (const auto &e : parseResult.errors)
            errMsgs << QString("Line %1: %2").arg(e.line).arg(e.message);
        qt_ui_style::StyledMessageBox::information(this, "Script Error",
            "Script has errors:\n\n" + errMsgs.join("\n"));
        return;
    }

    // Create executor
    if (!s->scriptExecutor) {
        s->scriptExecutor = new core::scripting::ScriptExecutor(s->container);
    }
    if (!s->displayWidget || !s->displayWidget->acquireScript(s->scriptExecutor)) {
        qt_ui_style::StyledMessageBox::information(this, "Run Script",
            "Another script is already running on this terminal session.");
        return;
    }
    auto *screenAdapter = new core::scripting::ScreenBufferAdapter(s->displayWidget);
    s->scriptExecutor->setScreen(screenAdapter);

    // Wire signals
    QPointer<ui::widgets::Q5250ScreenWidget> displayGuard = s->displayWidget;
    QPointer<core::scripting::ScriptExecutor> execGuard = s->scriptExecutor;
    QPointer<QLabel> macroLabelGuard = s->macroLabel;
    QPointer<QAction> stopActionGuard = m_scriptStopAction;

    auto connKeyPress = std::make_shared<QMetaObject::Connection>();
    auto connAID = std::make_shared<QMetaObject::Connection>();
    auto connMoveCursor = std::make_shared<QMetaObject::Connection>();
    auto connMoveStep = std::make_shared<QMetaObject::Connection>();
    auto connMoveField = std::make_shared<QMetaObject::Connection>();
    auto connScreen = std::make_shared<QMetaObject::Connection>();
    auto connState = std::make_shared<QMetaObject::Connection>();
    auto connFinish = std::make_shared<QMetaObject::Connection>();
    auto connError = std::make_shared<QMetaObject::Connection>();
    auto connLog = std::make_shared<QMetaObject::Connection>();
    auto connPause = std::make_shared<QMetaObject::Connection>();
    auto connInput = std::make_shared<QMetaObject::Connection>();

    // Key injection
    *connKeyPress = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::injectKeyPress, this,
        [displayGuard](int key, Qt::KeyboardModifiers mods, const QString &text) {
            if (displayGuard.isNull()) return;
            QKeyEvent ev(QEvent::KeyPress, key, mods, text);
            QApplication::sendEvent(displayGuard.data(), &ev);
        });

    // AID key injection
    *connAID = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::injectAIDKey, this,
        [displayGuard](uint8_t aid) {
            if (displayGuard.isNull()) return;
            int qtKey = 0;
            Qt::KeyboardModifiers mods = Qt::NoModifier;
            if (!core::aidToQtKey(aid, qtKey, mods)) return;
            QKeyEvent ev(QEvent::KeyPress, qtKey, mods, QString());
            QApplication::sendEvent(displayGuard.data(), &ev);
        });

    // Cursor movement
    *connMoveCursor = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::moveCursor, this,
        [displayGuard](int row, int col) {
            if (displayGuard.isNull()) return;
            displayGuard->moveCursor(row, col);
        });

    *connMoveStep = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::moveCursorStep, this,
        [displayGuard](const QString &dir) {
            if (displayGuard.isNull()) return;
            if (dir == "UP") displayGuard->moveCursorUp();
            else if (dir == "DOWN") displayGuard->moveCursorDown();
            else if (dir == "LEFT") displayGuard->moveCursorLeft();
            else if (dir == "RIGHT") displayGuard->moveCursorRight();
        });

    // GOTO INPUTFIELD n / NEXT / PREVIOUS
    *connMoveField = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::gotoInputField, this,
        [displayGuard](int fieldIndex) {
            if (displayGuard.isNull()) return;
            auto *buf = displayGuard->screenBuffer();
            if (!buf) return;
            const auto &fields = buf->fields();

            QVector<const ui::widgets::ScreenBuffer::Field *> inputFields;
            for (const auto &f : fields) {
                if (!f.protected_field)
                    inputFields.append(&f);
            }
            if (inputFields.isEmpty()) return;

            if (fieldIndex == -1) {
                displayGuard->moveToNextField();
            } else if (fieldIndex == -2) {
                displayGuard->moveToPreviousField();
            } else if (fieldIndex >= 1 && fieldIndex <= inputFields.size()) {
                auto *f = inputFields[fieldIndex - 1];
                displayGuard->moveCursor(f->startRow, f->startCol);
            }
        });

    // Screen change notifications to executor
    *connScreen = connect(s->displayWidget, &ui::widgets::Q5250ScreenWidget::screenContentsChanged,
        s->scriptExecutor, &core::scripting::ScriptExecutor::notifyScreenChanged);

    *connState = connect(s->displayWidget, &ui::widgets::Q5250ScreenWidget::terminalStateChanged,
        s->scriptExecutor, &core::scripting::ScriptExecutor::notifyTerminalStateChanged);

    // Finish
    *connFinish = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::executionFinished, this,
        [=, screenAdapter = screenAdapter]() {
            QObject::disconnect(*connKeyPress);
            QObject::disconnect(*connAID);
            QObject::disconnect(*connMoveCursor);
            QObject::disconnect(*connMoveStep);
            QObject::disconnect(*connMoveField);
            QObject::disconnect(*connScreen);
            QObject::disconnect(*connState);
            QObject::disconnect(*connFinish);
            QObject::disconnect(*connError);
            QObject::disconnect(*connLog);
            QObject::disconnect(*connPause);
            QObject::disconnect(*connInput);
            delete screenAdapter;
            if (displayGuard)
                displayGuard->releaseScript(execGuard.data());
            if (!macroLabelGuard.isNull()) macroLabelGuard->setText("");
            if (!stopActionGuard.isNull()) stopActionGuard->setEnabled(false);
        });

    // Error
    *connError = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::executionError, this,
        [this](int line, const QString &msg) {
            qt_ui_style::StyledMessageBox::information(this, "Script Error",
                QString("Line %1: %2").arg(line).arg(msg));
        });

    QPointer<core::SessionLogger> loggerGuard = s->sessionLogger;
    *connLog = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::logMessage, this,
        [loggerGuard](const QString &msg) {
            if (loggerGuard)
                loggerGuard->logEvent(QString("[SCRIPT] %1").arg(msg));
        });

    // Pause
    *connPause = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::pauseRequested, this,
        [this, execGuard]() {
            qt_ui_style::StyledMessageBox::information(this, "Script Paused",
                "Script execution paused.\nClick OK to continue.");
            if (!execGuard.isNull()) execGuard->resumeAfterPause();
        });

    // Input
    *connInput = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::inputRequested, this,
        [this, execGuard](const QStringList &labels, const QStringList &varNames,
                          const QList<bool> &masked) {
            if (execGuard.isNull()) return;

            QStringList values;
            if (ui::dialogs::ScriptInputDialog::ask(labels, masked, &values, this))
                execGuard->resumeAfterInput(varNames, values);
            else
                execGuard->stop();
        });

    // Show indicator
    if (s->macroLabel) {
        s->macroLabel->setText("SCRIPT");
    }
    m_scriptStopAction->setEnabled(true);

    // Settings > Scripts defaults; the script's GLOBAL commands override them
    s->scriptExecutor->setDefaults(core::ScriptConfig::instance().executionDefaults());
    s->scriptExecutor->execute(parseResult);
}

// ---------------------------------------------------------------------------
// Edit script (open in external editor)
// ---------------------------------------------------------------------------

void MainWindow::onEditScript(const QString &path) {
    // Built-in editor or the system's default application (Settings > Scripts)
    ScriptEditorWindow::editScript(path);
}

// ---------------------------------------------------------------------------
// Delete script
// ---------------------------------------------------------------------------

void MainWindow::onDeleteScript(const QString &path) {
    QFileInfo fi(path);
    if (core::ScriptConfig::instance().confirmDelete()) {
        auto answer = qt_ui_style::StyledMessageBox::question(this, "Delete Script",
            QString("Delete script '%1'?").arg(fi.baseName()));
        if (answer != qt_ui_style::StyledMessageBox::Yes)
            return;
    }
    QFile file(path);
    if (!file.remove()) {
        qt_ui_style::StyledMessageBox::warning(this, "Delete Script",
            QString("<p>Could not delete '%1':<br>%2</p>")
                .arg(fi.fileName().toHtmlEscaped(), file.errorString().toHtmlEscaped()));
    }
}

// ---------------------------------------------------------------------------
// New Script (create template and open)
// ---------------------------------------------------------------------------

void MainWindow::onNewScript() {
    auto *dlg = new qt_ui_style::BaseFramelessDialog(this);
    dlg->setWindowTitle("New Script");
    dlg->setFixedWidth(360);

    auto *label = new QLabel("Script name:", dlg);
    auto *nameEdit = new QLineEdit(dlg);
    nameEdit->setText("my_script");
    nameEdit->selectAll();

    auto *btnLayout = new QHBoxLayout();
    auto *createBtn = new QPushButton("Create", dlg);
    auto *cancelBtn = new QPushButton("Cancel", dlg);
    btnLayout->addStretch();
    btnLayout->addWidget(createBtn);
    btnLayout->addWidget(cancelBtn);

    dlg->contentLayout()->setContentsMargins(12, 8, 12, 12);
    dlg->contentLayout()->setSpacing(8);
    dlg->contentLayout()->addWidget(label);
    dlg->contentLayout()->addWidget(nameEdit);
    dlg->contentLayout()->addLayout(btnLayout);

    connect(createBtn, &QPushButton::clicked, dlg, &QDialog::accept);
    connect(cancelBtn, &QPushButton::clicked, dlg, &QDialog::reject);
    connect(nameEdit, &QLineEdit::returnPressed, dlg, &QDialog::accept);

    int result = dlg->exec();
    QString name = nameEdit->text().trimmed();
    delete dlg;

    if (result != QDialog::Accepted || name.isEmpty()) return;

    QString path = core::createScriptFromTemplate(name);
    if (path.isEmpty()) {
        qt_ui_style::StyledMessageBox::warning(this, "New Script",
            QString("Could not create script '%1'.").arg(name));
        return;
    }
    onEditScript(path);
}

// ---------------------------------------------------------------------------
// Import Script (copy .5250script into scripts dir)
// ---------------------------------------------------------------------------

void MainWindow::onImportScript() {
    QString filePath = QFileDialog::getOpenFileName(this, "Import Script",
        QString(), "5250Script files (*.5250script);;All files (*)");
    if (filePath.isEmpty()) return;

    const QFileInfo source(filePath);
    const QString base = core::MacroRecorder::sanitizeFileName(
        source.completeBaseName().isEmpty() ? source.fileName() : source.completeBaseName());
    QDir dir(scriptsDir());
    QString destPath = dir.filePath(base + ".5250script");
    int suffix = 1;
    while (QFile::exists(destPath)) {
        destPath = dir.filePath(base + "_" + QString::number(suffix++) + ".5250script");
    }

    if (QFile::copy(filePath, destPath)) {
        qt_ui_style::StyledMessageBox::information(this, "Import Script",
            QString("Script '%1' imported.").arg(QFileInfo(destPath).completeBaseName()));
    } else {
        qt_ui_style::StyledMessageBox::information(this, "Import Script",
            "Could not import script file.");
    }
}

// ---------------------------------------------------------------------------
// Open Scripts Folder
// ---------------------------------------------------------------------------

void MainWindow::onOpenScriptsFolder() {
    QDesktopServices::openUrl(QUrl::fromLocalFile(scriptsDir()));
}

// ---------------------------------------------------------------------------
// Start a session's startup script at the moment its trigger asks for
// ---------------------------------------------------------------------------

static bool hasInputScreen(const ui::widgets::Q5250ScreenWidget *display) {
    if (display->keyboardState() != ui::widgets::KeyboardState::Unlocked)
        return false;
    const auto *buffer = display->screenBuffer();
    if (!buffer)
        return false;
    for (const auto &field : buffer->fields()) {
        if (!field.protected_field)
            return true;
    }
    return false;
}

void MainWindow::scheduleStartupScript(Session *s) {
    if (!s || !s->displayWidget) return;

    QPointer<ui::widgets::Q5250ScreenWidget> display = s->displayWidget;
    auto start = [this, s, display]() {
        // The tab may have been closed while we were waiting
        if (display.isNull() || !m_sessions.contains(s)) return;
        runStartupScript(s);
    };

    if (s->config.startupScriptTrigger() != session::StartupScriptTrigger::FirstScreen) {
        // Delay to let the terminal finish setup
        QTimer::singleShot(500, this, start);
        return;
    }

    // Wait for the host's first input screen (normally sign-on) with the
    // keyboard unlocked. Give up waiting after a while and run anyway so a
    // host that never shows input fields still gets its script.
    constexpr int kFirstScreenTimeoutMs = 30000;
    auto done = std::make_shared<bool>(false);
    auto conns = std::make_shared<QVector<QMetaObject::Connection>>();
    auto *timeout = new QTimer(display);
    timeout->setSingleShot(true);

    auto finish = [this, s, display, done, conns, timeout, start](bool timedOut) {
        if (*done) return;
        *done = true;
        for (const auto &c : *conns)
            QObject::disconnect(c);
        timeout->deleteLater();
        if (timedOut) {
            LOG_WARNING("Startup script: no input screen after 30s, running anyway");
            if (m_sessions.contains(s) && s->sessionLogger)
                s->sessionLogger->logEvent("[SCRIPT] No input screen after 30s, running startup script anyway");
        }
        // Let the rest of the host's write land before the script reads the screen
        QTimer::singleShot(200, this, start);
    };
    auto check = [display, finish]() {
        if (!display.isNull() && hasInputScreen(display))
            finish(false);
    };

    conns->append(connect(display, &ui::widgets::Q5250ScreenWidget::terminalStateChanged,
                          timeout, check));
    conns->append(connect(display, &ui::widgets::Q5250ScreenWidget::screenContentsChanged,
                          timeout, check));
    connect(timeout, &QTimer::timeout, this, [finish]() { finish(true); });
    timeout->start(kFirstScreenTimeoutMs);
    check();
}

// ---------------------------------------------------------------------------
// Run startup script for a session (with $SESSION_* variables pre-seeded)
// ---------------------------------------------------------------------------

void MainWindow::runStartupScript(Session *s) {
    if (!s || !s->displayWidget) return;

    if (s->displayWidget->hasActiveScript()) {
        if (s->startupScriptQueued) return;
        LOG_INFO("Startup script: another script is running, starting after it");
        s->startupScriptQueued = connect(s->displayWidget,
            &ui::widgets::Q5250ScreenWidget::scriptAvailable, this, [this, s]() {
                s->startupScriptQueued = {};
                QTimer::singleShot(0, this, [this, s]() {
                    if (m_sessions.contains(s)) runStartupScript(s);
                });
            }, Qt::SingleShotConnection);
        return;
    }

    // The script runs on this session whichever tab is shown. It must not
    // make itself the active session: the menus (Edit, Disconnect, Save,
    // Theme, ...) would then act on a tab the user cannot see. Its footer
    // shows SCRIPT, and switching to the tab enables Stop.
    auto isActive = [this, s]() {
        const int idx = m_sessions.indexOf(s);
        return idx >= 0 && idx == m_activeIndex;
    };

    // Set initial variables from session variables (parsed from script).
    // A blank value stays undefined so ISSET fallbacks run; profiles saved
    // before blank fields were dropped can still contain them.
    QHash<QString, QString> initialVars;
    const auto &sessionVars = s->config.sessionVariables();
    for (auto it = sessionVars.constBegin(); it != sessionVars.constEnd(); ++it) {
        if (!it.value().isEmpty())
            initialVars[it.key()] = it.value();
    }

    // A linked script is re-read from its file and falls back to the saved
    // copy when the file is unavailable.
    QString scriptText = s->config.startupScriptSource();
    const QString scriptPath = s->config.startupScriptPath();
    if (s->config.startupScriptLinked() && !scriptPath.isEmpty()) {
        QString error;
        if (const auto source = core::readToolTextFile(scriptPath, QStringLiteral("UTF-8"), error)) {
            scriptText = *source;
        } else {
            const QString message = QString("Cannot read %1: %2 Using the saved copy.").arg(scriptPath, error);
            LOG_WARNING(QString("Startup script: %1").arg(message));
            if (s->sessionLogger)
                s->sessionLogger->logEvent(QString("[SCRIPT] %1").arg(message));
        }
    }

    core::scripting::ScriptParser parser;
    auto parseResult = parser.parse(scriptText);
    if (parseResult.hasErrors()) {
        QStringList msgs;
        for (const auto &err : parseResult.errors)
            msgs << QString("Line %1: %2").arg(err.line).arg(err.message);
        const QString error = QString("The startup script '%1' was not run because it contains errors:\n\n%2")
            .arg(s->config.startupScriptName(), msgs.join("\n"));
        if (m_headless)
            LOG_WARNING(error);
        else
            qt_ui_style::StyledMessageBox::warning(this, "Startup Script", error);
        return;
    }

    // Create executor
    if (!s->scriptExecutor) {
        s->scriptExecutor = new core::scripting::ScriptExecutor(s->container);
    }
    if (!s->displayWidget->acquireScript(s->scriptExecutor)) {
        LOG_WARNING("Startup script: another script is already running on this terminal session");
        return;
    }
    auto *startupScreenAdapter = new core::scripting::ScreenBufferAdapter(s->displayWidget);
    s->scriptExecutor->setScreen(startupScreenAdapter);
    s->scriptExecutor->setInitialVariables(initialVars);

    // Wire signals (same as onRunScript)
    QPointer<ui::widgets::Q5250ScreenWidget> displayGuard = s->displayWidget;
    QPointer<core::scripting::ScriptExecutor> execGuard = s->scriptExecutor;
    QPointer<QLabel> macroLabelGuard = s->macroLabel;
    QPointer<QAction> stopActionGuard = m_scriptStopAction;

    auto connKeyPress = std::make_shared<QMetaObject::Connection>();
    auto connAID = std::make_shared<QMetaObject::Connection>();
    auto connMoveCursor = std::make_shared<QMetaObject::Connection>();
    auto connMoveStep = std::make_shared<QMetaObject::Connection>();
    auto connMoveField = std::make_shared<QMetaObject::Connection>();
    auto connScreen = std::make_shared<QMetaObject::Connection>();
    auto connState = std::make_shared<QMetaObject::Connection>();
    auto connFinish = std::make_shared<QMetaObject::Connection>();
    auto connError = std::make_shared<QMetaObject::Connection>();
    auto connLog = std::make_shared<QMetaObject::Connection>();
    auto connPause = std::make_shared<QMetaObject::Connection>();
    auto connInput = std::make_shared<QMetaObject::Connection>();

    *connKeyPress = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::injectKeyPress, this,
        [displayGuard](int key, Qt::KeyboardModifiers mods, const QString &text) {
            if (displayGuard.isNull()) return;
            QKeyEvent ev(QEvent::KeyPress, key, mods, text);
            QApplication::sendEvent(displayGuard.data(), &ev);
        });

    *connAID = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::injectAIDKey, this,
        [displayGuard](uint8_t aid) {
            if (displayGuard.isNull()) return;
            int qtKey = 0;
            Qt::KeyboardModifiers mods = Qt::NoModifier;
            if (!core::aidToQtKey(aid, qtKey, mods)) return;
            QKeyEvent ev(QEvent::KeyPress, qtKey, mods, QString());
            QApplication::sendEvent(displayGuard.data(), &ev);
        });

    *connMoveCursor = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::moveCursor, this,
        [displayGuard](int row, int col) {
            if (displayGuard.isNull()) return;
            displayGuard->moveCursor(row, col);
        });

    *connMoveStep = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::moveCursorStep, this,
        [displayGuard](const QString &dir) {
            if (displayGuard.isNull()) return;
            if (dir == "UP") displayGuard->moveCursorUp();
            else if (dir == "DOWN") displayGuard->moveCursorDown();
            else if (dir == "LEFT") displayGuard->moveCursorLeft();
            else if (dir == "RIGHT") displayGuard->moveCursorRight();
        });

    *connMoveField = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::gotoInputField, this,
        [displayGuard](int fieldIndex) {
            if (displayGuard.isNull()) return;
            auto *buf = displayGuard->screenBuffer();
            if (!buf) return;
            const auto &fields = buf->fields();
            QVector<const ui::widgets::ScreenBuffer::Field *> inputFields;
            for (const auto &f : fields) {
                if (!f.protected_field)
                    inputFields.append(&f);
            }
            if (inputFields.isEmpty()) return;
            if (fieldIndex == -1) {
                displayGuard->moveToNextField();
            } else if (fieldIndex == -2) {
                displayGuard->moveToPreviousField();
            } else if (fieldIndex >= 1 && fieldIndex <= inputFields.size()) {
                auto *f = inputFields[fieldIndex - 1];
                displayGuard->moveCursor(f->startRow, f->startCol);
            }
        });

    *connScreen = connect(s->displayWidget, &ui::widgets::Q5250ScreenWidget::screenContentsChanged,
        s->scriptExecutor, &core::scripting::ScriptExecutor::notifyScreenChanged);

    *connState = connect(s->displayWidget, &ui::widgets::Q5250ScreenWidget::terminalStateChanged,
        s->scriptExecutor, &core::scripting::ScriptExecutor::notifyTerminalStateChanged);

    *connFinish = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::executionFinished, this,
        [=, startupScreenAdapter = startupScreenAdapter]() {
            QObject::disconnect(*connKeyPress);
            QObject::disconnect(*connAID);
            QObject::disconnect(*connMoveCursor);
            QObject::disconnect(*connMoveStep);
            QObject::disconnect(*connMoveField);
            QObject::disconnect(*connScreen);
            QObject::disconnect(*connState);
            QObject::disconnect(*connFinish);
            QObject::disconnect(*connError);
            QObject::disconnect(*connLog);
            QObject::disconnect(*connPause);
            QObject::disconnect(*connInput);
            delete startupScreenAdapter;
            if (displayGuard)
                displayGuard->releaseScript(execGuard.data());
            if (!macroLabelGuard.isNull()) macroLabelGuard->setText("");
            if (!stopActionGuard.isNull() && isActive()) stopActionGuard->setEnabled(false);
        });

    *connError = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::executionError, this,
        [this](int line, const QString &msg) {
            const QString error = QString("Line %1: %2").arg(line).arg(msg);
            if (m_headless)
                LOG_WARNING(error);
            else
                qt_ui_style::StyledMessageBox::information(this, "Script Error", error);
        });

    // LOG lines go to this session's log, not to whichever tab is shown
    QPointer<core::SessionLogger> loggerGuard = s->sessionLogger;
    *connLog = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::logMessage, this,
        [loggerGuard](const QString &msg) {
            if (!loggerGuard.isNull())
                loggerGuard->logEvent(QString("[SCRIPT] %1").arg(msg));
        });

    *connPause = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::pauseRequested, this,
        [this, execGuard]() {
            if (m_headless) {
                if (execGuard)
                    QMetaObject::invokeMethod(execGuard.data(), [execGuard] {
                        if (execGuard)
                            execGuard->resumeAfterPause();
                    }, Qt::QueuedConnection);
                return;
            }
            qt_ui_style::StyledMessageBox::information(this, "Script Paused",
                "Script execution paused.\nClick OK to continue.");
            if (!execGuard.isNull()) execGuard->resumeAfterPause();
        });

    *connInput = connect(s->scriptExecutor, &core::scripting::ScriptExecutor::inputRequested, this,
        [this, execGuard](const QStringList &labels, const QStringList &varNames,
                          const QList<bool> &masked) {
            if (execGuard.isNull()) return;
            if (m_headless) {
                LOG_WARNING("Startup script stopped because interactive INPUT is unavailable in headless mode.");
                QMetaObject::invokeMethod(execGuard.data(), [execGuard] {
                    if (execGuard)
                        execGuard->stop();
                }, Qt::QueuedConnection);
                return;
            }

            QStringList values;
            if (ui::dialogs::ScriptInputDialog::ask(labels, masked, &values, this))
                execGuard->resumeAfterInput(varNames, values);
            else
                execGuard->stop();
        });

    if (s->macroLabel) {
        s->macroLabel->setText("SCRIPT");
    }
    if (isActive())
        m_scriptStopAction->setEnabled(true);

    // Settings > Scripts defaults; the script's GLOBAL commands override them
    s->scriptExecutor->setDefaults(core::ScriptConfig::instance().executionDefaults());
    s->scriptExecutor->execute(parseResult);
}

