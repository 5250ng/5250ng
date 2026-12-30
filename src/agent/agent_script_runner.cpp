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

#include "agent_script_runner.h"
#include <5250script/script_executor.h>
#include <5250script/script_parser.h>
#include "core/aid_key_map.h"
#include "core/keyboard_mapping.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include "ui/widgets/Q5250ScreenWidget/screen_buffer_adapter.h"
#include <QApplication>
#include <QKeyEvent>
#include <QPointer>
#include <QScopeGuard>

namespace agent {

AgentScriptRunner::AgentScriptRunner(ui::widgets::Q5250ScreenWidget *display,
                                     QObject *parent)
    : QObject(parent), m_display(display) {}

AgentScriptRunner::~AgentScriptRunner() {
    stop();
}

void AgentScriptRunner::runScript(const QString &scriptText) {
    if (m_running) {
        emit finished(false, "A script is already running.");
        return;
    }

    // If the target widget was destroyed between construction and this call
    // (e.g. the tab was closed), abort cleanly rather than dereferencing a
    // dead pointer when we wire up signals below.
    if (!m_display || !m_display->screenBuffer()) {
        emit finished(false, "Terminal session is unavailable.");
        return;
    }

    // Parse
    core::scripting::ScriptParser parser;
    auto parseResult = parser.parse(scriptText);
    if (parseResult.hasErrors()) {
        QStringList errMsgs;
        for (const auto &e : parseResult.errors)
            errMsgs << QStringLiteral("Line %1: %2").arg(e.line).arg(e.message);
        emit finished(false, "Parse error:\n" + errMsgs.join("\n"));
        return;
    }

    if (!parseResult.root || (parseResult.root->children.isEmpty() && parseResult.functions.isEmpty())) {
        emit finished(false, QStringLiteral("A script must contain at least one statement."));
        return;
    }

    if (!m_display->acquireScript(this)) {
        emit finished(false, QStringLiteral("Another script is already running on this terminal session."));
        return;
    }

    m_logMessages.clear();
    m_running = true;

    // Create executor and screen adapter
    m_executor = new core::scripting::ScriptExecutor(this);
    m_screenAdapter = new core::scripting::ScreenBufferAdapter(m_display);
    m_executor->setScreen(m_screenAdapter);

    QPointer<ui::widgets::Q5250ScreenWidget> displayGuard = m_display;

    // Script input is authorized by the Agent Panel, including on read-only tabs.
    const auto inject = [this, displayGuard](int key, Qt::KeyboardModifiers mods, const QString &text) {
        if (!displayGuard)
            return;
        const bool wasInjecting = displayGuard->isMcpInjecting();
        displayGuard->setMcpInjecting(true);
        auto restore = qScopeGuard([displayGuard, wasInjecting] {
            if (displayGuard)
                displayGuard->setMcpInjecting(wasInjecting);
        });
        const auto action = core::KeyboardMapping::scriptAction(key, mods);
        if (!displayGuard->acceptsInput(action)) {
            if (displayGuard->keyboardState() == ui::widgets::KeyboardState::Locked) {
                displayGuard->setMcpInjecting(wasInjecting);
                restore.dismiss();
                stop(QStringLiteral("The terminal keyboard is locked by the host. Input was not sent. "
                                    "Wait for the keyboard to unlock and try again."));
            }
            return;
        }
        if (action != core::MappedAction::None) {
            displayGuard->dispatchScriptAction(action);
        } else if (!text.isEmpty()) {
            const QChar character = text.front();
            // The terminal's text input ignores control characters.
            if (character.category() == QChar::Other_Control)
                return;
            const auto &codePage = displayGuard->codePage();
            if (!codePage.canEncodeGraphic(character)) {
                stop(QStringLiteral("Script input contains a character that cannot be represented in code page %1.")
                         .arg(static_cast<int>(codePage.id())));
                return;
            }
            QKeyEvent event(QEvent::KeyPress, 0, Qt::NoModifier, text);
            QApplication::sendEvent(displayGuard.data(), &event);
        }
    };
    m_connections.append(
        connect(m_executor, &core::scripting::ScriptExecutor::injectKeyPress, this, inject));
    m_connections.append(
        connect(m_executor, &core::scripting::ScriptExecutor::injectAIDKey, this,
            [inject](uint8_t aid) {
                int qtKey = 0;
                Qt::KeyboardModifiers mods = Qt::NoModifier;
                if (core::aidToQtKey(aid, qtKey, mods))
                    inject(qtKey, mods, {});
            }));

    // Cursor movement
    m_connections.append(
        connect(m_executor, &core::scripting::ScriptExecutor::moveCursor, this,
            [displayGuard](int row, int col) {
                if (displayGuard.isNull()) return;
                displayGuard->moveCursor(row, col);
            }));

    m_connections.append(
        connect(m_executor, &core::scripting::ScriptExecutor::moveCursorStep, this,
            [displayGuard](const QString &dir) {
                if (displayGuard.isNull()) return;
                if (dir == "UP") displayGuard->moveCursorUp();
                else if (dir == "DOWN") displayGuard->moveCursorDown();
                else if (dir == "LEFT") displayGuard->moveCursorLeft();
                else if (dir == "RIGHT") displayGuard->moveCursorRight();
            }));

    // GOTO INPUTFIELD
    m_connections.append(
        connect(m_executor, &core::scripting::ScriptExecutor::gotoInputField, this,
            [this, displayGuard](int fieldIndex) {
                if (displayGuard.isNull()) return;
                auto *buf = displayGuard->screenBuffer();
                if (!buf) return;
                const auto &fields = buf->fields();
                QVector<const ui::widgets::ScreenBuffer::Field *> inputFields;
                for (const auto &f : fields) {
                    if (!f.protected_field)
                        inputFields.append(&f);
                }
                if (fieldIndex >= 1) {
                    // A numbered field that the screen does not have must end
                    // the script: going on would type into whatever field the
                    // cursor happens to be in.
                    if (fieldIndex > inputFields.size()) {
                        stop(QStringLiteral("MOVE CURSOR AT INPUTFIELD %1: the screen has %2 input field(s).")
                                 .arg(fieldIndex).arg(inputFields.size()));
                        return;
                    }
                    auto *f = inputFields[fieldIndex - 1];
                    displayGuard->moveCursor(f->startRow, f->startCol);
                    return;
                }
                if (inputFields.isEmpty()) return;
                if (fieldIndex == -1) {
                    displayGuard->moveToNextField();
                } else if (fieldIndex == -2) {
                    displayGuard->moveToPreviousField();
                }
            }));

    m_connections.append(connect(m_executor, &core::scripting::ScriptExecutor::delayScheduled,
                                 this, &AgentScriptRunner::delayScheduled));

    // Screen change notifications
    m_connections.append(
        connect(m_display, &ui::widgets::Q5250ScreenWidget::screenContentsChanged,
            m_executor, &core::scripting::ScriptExecutor::notifyScreenChanged));

    m_connections.append(
        connect(m_display, &ui::widgets::Q5250ScreenWidget::terminalStateChanged,
            m_executor, &core::scripting::ScriptExecutor::notifyTerminalStateChanged));

    // Log messages
    m_connections.append(
        connect(m_executor, &core::scripting::ScriptExecutor::logMessage, this,
            [this](const QString &msg) {
                m_logMessages.append(msg);
            }));

    // Execution finished
    m_connections.append(
        connect(m_executor, &core::scripting::ScriptExecutor::executionFinished, this,
            [this]() {
                QString log = m_logMessages.join("\n");
                cleanup();
                emit finished(true, log.isEmpty() ? "Script completed successfully." : log);
            }));

    // Execution error
    m_connections.append(
        connect(m_executor, &core::scripting::ScriptExecutor::executionError, this,
            [this](int line, const QString &msg) {
                QString log = m_logMessages.join("\n");
                if (!log.isEmpty()) log += "\n";
                log += QStringLiteral("Error at line %1: %2").arg(line).arg(msg);
                if (m_display && m_display->keyboardState() == ui::widgets::KeyboardState::ErrorLocked &&
                    m_display->operatorErrorCode() != 0) {
                    log += QStringLiteral("\nOperator error %1.")
                        .arg(m_display->operatorErrorCode(), 4, 10, QLatin1Char('0'));
                }
                cleanup();
                emit finished(false, log);
            }));

    // PAUSE and INPUT are not supported in agent scripts.
    m_connections.append(
        connect(m_executor, &core::scripting::ScriptExecutor::pauseRequested, this, [this] {
            stop("PAUSE is not supported in agent-generated scripts.");
        }));
    m_connections.append(
        connect(m_executor, &core::scripting::ScriptExecutor::inputRequested, this,
            [this](const QStringList &, const QStringList &, const QList<bool> &) {
                stop("INPUT is not supported in agent-generated scripts.");
            }));

    m_executor->execute(parseResult);
}

void AgentScriptRunner::stop(const QString &reason) {
    if (!m_running)
        return;

    QStringList log = m_logMessages;
    log.append(reason);
    cleanup();
    emit finished(false, log.join("\n"));
}

bool AgentScriptRunner::isRunning() const {
    return m_running;
}

void AgentScriptRunner::cleanup() {
    m_running = false;

    // Disconnect all signals first — prevents any further callbacks
    // into the executor or screen adapter after this point.
    for (auto &conn : m_connections)
        QObject::disconnect(conn);
    m_connections.clear();

    // Defer actual deletion to after the current signal chain unwinds.
    // cleanup() is called from signal handlers (executionFinished, executionError)
    // which may still be on the call stack. Deleting the executor or screen
    // adapter here can cause use-after-free.
    auto *adapter = m_screenAdapter;
    m_screenAdapter = nullptr;
    auto *executor = m_executor;
    m_executor = nullptr;

    // Reparent the executor so deleting the runner doesn't double-free it.
    if (executor) {
        executor->setParent(nullptr);
        if (executor->isRunning())
            executor->stop();
    }
    if (m_display)
        m_display->releaseScript(this);

    // Defer deletion to after the current signal chain unwinds.
    QTimer::singleShot(0, qApp, [adapter, executor]() {
        delete adapter;
        delete executor;
    });
}

} // namespace agent
