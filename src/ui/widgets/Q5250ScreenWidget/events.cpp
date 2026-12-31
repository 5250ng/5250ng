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

#include "Q5250ScreenWidget.h"
#include "core/ebcdic.h"
#include "core/keyboard_mapping.h"
#include "logger/logger.h"
#include "tn5250/protocol_constants.h"
#include <climits>
#include <QApplication>
#include <QClipboard>
#include <QDebug>
#include <QDesktopServices>
#include <QFocusEvent>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMouseEvent>
#include <QMessageBox>
#include <QPaintEvent>
#include <QPainter>
#include <QMenu>
#include <QResizeEvent>
#include <QWheelEvent>
#include <utility>

namespace ui::widgets {

void Q5250ScreenWidget::setLocalPrintHandler(std::function<bool(bool)> handler) {
    m_localPrintHandler = std::move(handler);
}

bool Q5250ScreenWidget::requestLocalPrint(bool activate) const {
    return m_localPrintHandler && m_localPrintHandler(activate);
}

bool Q5250ScreenWidget::handleLocalPrint(const QKeyEvent &event, core::MappedAction action) const {
    return action == core::MappedAction::Print && event.spontaneous()
        && requestLocalPrint(event.type() != QEvent::ShortcutOverride && !event.isAutoRepeat());
}

bool Q5250ScreenWidget::event(QEvent *ev) {
    // A chord bound to a 5250 action belongs to the session while the
    // screen has focus and would act on it: accepting the override keeps
    // window and menu shortcuts (F11 Full Screen, ...) from taking it first.
    // Only explicit bindings count, so a modified F-key that merely follows
    // its base key (Ctrl+F6 switches tabs) stays with the window. A locked
    // or read-only screen can still handle an available local Print.
    if (ev->type() == QEvent::ShortcutOverride) {
        const auto *ke = static_cast<QKeyEvent *>(ev);
        const auto chord = core::KeyChord::fromEvent(*ke);
        if (!chord.isControlTap())
            m_modifierTap = {};
        const auto mapped = chord.isControlTap() ? core::MappedAction::None
                                                : core::KeyboardMapping::instance().lookup(chord);
        if (handleLocalPrint(*ke, mapped) || (mapped != core::MappedAction::None && acceptsInput(mapped))) {
            ev->accept();
            return true;
        }
    }
    if (ev->type() == QEvent::KeyPress) {
        auto *ke = static_cast<QKeyEvent *>(ev);
        const auto chord = core::KeyChord::fromEvent(*ke);
        if (!chord.isControlTap()) {
            m_modifierTap = {};
            if (handleLocalPrint(*ke, core::KeyboardMapping::instance().lookup(chord))) {
                ev->accept();
                return true;
            }
        }

        // Qt would use Tab and Backtab to move focus before keyPressEvent.
        if (m_readOnly && !m_mcpInjecting) return QWidget::event(ev);
        if (ke->key() == Qt::Key_Tab || ke->key() == Qt::Key_Backtab) {
            keyPressEvent(ke);
            return true;
        }
    }
    return QWidget::event(ev);
}

bool Q5250ScreenWidget::eventFilter(QObject *watched, QEvent *event) {
    if (rect().contains(m_hoverPosition)) {
        if (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease) {
            const auto *key = static_cast<QKeyEvent *>(event);
            if (key->key() == Qt::Key_Control && !key->isAutoRepeat()) {
                const bool down = event->type() == QEvent::KeyPress;
                if (down != m_hoverControl) {
                    m_hoverControl = down;
                    updateHoverCursor();
                }
            }
        } else if (event->type() == QEvent::ApplicationStateChange && m_hoverControl
                   && QApplication::applicationState() != Qt::ApplicationActive) {
            m_hoverControl = false;
            updateHoverCursor();
        }
    }
    return QWidget::eventFilter(watched, event);
}

void Q5250ScreenWidget::paintEvent(QPaintEvent *event) {
    Q_UNUSED(event);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, false);

    // Fill background color (with opacity for background image transparency)
    if (m_bgOpacity < 1.0) {
        QColor bg = m_appearance.background;
        bg.setAlphaF(m_bgOpacity);
        painter.fillRect(rect(), bg);
    } else {
        painter.fillRect(rect(), m_appearance.background);
    }

    // Render screen content
    renderScreen(painter, {}, m_linksEnabled && !m_paintingCapture);
}

void Q5250ScreenWidget::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    // Recalculate cell size to fit the new window size
    calculateCellSize();
    updateHoverCursor();
    updateCursorWidget();
    update(); // Trigger repaint with new cell sizes
    emit cellSizeChanged();
}

void Q5250ScreenWidget::keyPressEvent(QKeyEvent *event) {
    const auto chord = core::KeyChord::fromEvent(*event);
    if (chord.isControlTap()) {
        if (!event->isAutoRepeat())
            m_modifierTap = !m_modifierTap.isValid() && chord.modifiers == Qt::NoModifier
                ? chord : core::KeyChord{};
        event->ignore();
        return;
    }
    // A past screen in history view is read-only: a key returns to the live
    // screen instead of acting on a screen the host is no longer showing.
    // Modifiers alone (the start of Ctrl+C or an Alt menu chord) and Copy,
    // which copies the screen shown, stay in history view.
    if (isViewingHistory() && !m_mcpInjecting) {
        const int key = event->key();
        if (key == Qt::Key_Shift || key == Qt::Key_Control || key == Qt::Key_Alt ||
            key == Qt::Key_Meta || key == Qt::Key_AltGr || key == Qt::Key_CapsLock) {
            QWidget::keyPressEvent(event);
            return;
        }
        if (event->matches(QKeySequence::Copy) && hasSelection())
            copySelection();
        else
            exitHistoryView();
        event->accept();
        return;
    }

    // In read-only mode, only allow copy (MCP-injected input bypasses this)
    if (m_readOnly && !m_mcpInjecting) {
        if (event->matches(QKeySequence::Copy)) {
            if (hasSelection()) {
                copySelection();
                event->accept();
                return;
            }
        }
        event->ignore();
        return;
    }

    // Handle the platform copy shortcut (Command+C on macOS, Ctrl+C elsewhere)
    if (event->matches(QKeySequence::Copy)) {
        if (hasSelection()) {
            copySelection();
            event->accept();
            return;
        }
    }

    if (m_hostInputPaused) {
        event->accept();
        return;
    }

    const auto mods = chord.modifiers;
    auto mapped = core::KeyboardMapping::instance().lookup(chord);
    // Qt also calls Shift+Insert Paste on some platforms. Honor the 5250 Dup
    // binding on that alternate chord and keep the standard Paste key.
    const bool dupOnShiftInsert = event->key() == Qt::Key_Insert && mods == Qt::ShiftModifier
        && mapped == core::MappedAction::Dup;
    if (event->matches(QKeySequence::Paste) && !dupOnShiftInsert) {
        handlePaste();
        event->accept();
        return;
    }

    // Escape is an Error Reset or a local selection dismissal.
    if (event->key() == Qt::Key_Escape && event->modifiers() == Qt::NoModifier) {
        if (m_hexDigitsRemaining > 0) {
            m_hexDigitsRemaining = 0;
            event->accept();
            return;
        }
        if (m_keyboardState == KeyboardState::ErrorLocked && acceptsInput(core::MappedAction::Reset)) {
            resetOperatorError();
            event->accept();
            return;
        }
        if (hasSelection()) {
            clearSelection();
            event->accept();
            return;
        }
    }

    // A key the encoder turns into an AID (F-keys, Enter, Roll, ...) pressed
    // with an unbound modifier combination follows the binding of its base
    // key, as the encoder ignores those modifiers: Shift+Enter is Enter and
    // Ctrl+F5 is whatever F5 is bound to. Once the base key is unbound in
    // Remap Keyboard, the key does nothing (see below).
    bool unboundAidKey = false;
    if (mapped == core::MappedAction::None && isEncoderAidChord(event->key(), mods)) {
        const core::KeyChord base = encoderBaseChord(event->key(), mods);
        if (base.modifiers != mods)
            mapped = core::KeyboardMapping::instance().lookup(base);
        unboundAidKey = (mapped == core::MappedAction::None);
    }

    // Keyboard lock enforcement: only Attn and SysReq are allowed through.
    if (keyboardState() == KeyboardState::Locked) {
        if (mapped != core::MappedAction::Attn && mapped != core::MappedAction::SysReq) {
            event->accept();
            return;
        }
    }
    if (m_keyboardState == KeyboardState::ErrorLocked) {
        // Escape (Error Reset) was already consumed above; Attn and Help remain.
        if (!acceptsInput(mapped)) {
            event->accept();
            return;
        }
    }

    // A data chord in a non-display field can reveal the character through
    // either its text or its key code. Only record a placeholder after the
    // terminal actually accepts an edit to that field.
    const QPoint cursor = m_screenBuffer ? m_screenBuffer->cursorPosition() : QPoint();
    const bool secretDataKey = mapped == core::MappedAction::None && m_screenBuffer
        && m_screenBuffer->attributes(cursor.y(), cursor.x()).nonDisplay;
    if (!secretDataKey)
        emit keyRecorded(event->key(), event->modifiers(), event->text());

    if (mapped != core::MappedAction::None) {
        LOG_DEBUG(QString("[Q5250Widget] keyPressEvent: chord key=0x%1 mods=0x%2 -> action=%3")
            .arg(event->key(), 0, 16).arg(static_cast<int>(mods), 0, 16)
            .arg(core::KeyboardMapping::actionName(mapped)));
        dispatchMappedAction(mapped);
        event->accept();
        return;
    }

    // Unmapped chord typed by the user: only character input remains. The
    // encoder still turns F-keys, Enter, Page Up/Down, Ctrl+Esc and SysReq
    // into AIDs; for a chord the user unbound in Remap Keyboard that would
    // bring the removed binding back. Synthetic events (scripts and MCP
    // replaying PRESS F12, ...) keep the encoder's meaning.
    if (event->spontaneous() && unboundAidKey) {
        LOG_DEBUG(QString("[Q5250Widget] keyPressEvent: unbound chord key=0x%1 mods=0x%2 ignored")
            .arg(event->key(), 0, 16).arg(static_cast<int>(mods), 0, 16));
        event->accept();
        return;
    }

    // Unmapped chord: treat as character input (EBCDIC-encoded to the host).
    LOG_DEBUG(QString("[Q5250Widget] keyPressEvent: character input length=%1 mods=0x%2")
        .arg(event->text().size()).arg(static_cast<int>(event->modifiers()), 0, 16));
    processKeyEvent(event);
    QWidget::keyPressEvent(event);
}

void Q5250ScreenWidget::keyReleaseEvent(QKeyEvent *event) {
    const auto chord = core::KeyChord::fromEvent(*event);
    if (chord.isControlTap() && chord == m_modifierTap && !event->isAutoRepeat()) {
        m_modifierTap = {};
        const auto action = core::KeyboardMapping::instance().lookup(chord);
        if (handleLocalPrint(*event, action)) {
            event->accept();
            return;
        }
        if (action != core::MappedAction::None && acceptsInput(action)) {
            dispatchMappedAction(action);
            event->accept();
            return;
        }
    }
    m_modifierTap = {};
    QWidget::keyReleaseEvent(event);
}

bool Q5250ScreenWidget::acceptsInput(core::MappedAction action) const {
    using core::MappedAction;
    if (m_hostInputPaused || (m_readOnly && !m_mcpInjecting))
        return false;
    // History view shows a past screen; input would act on the live one
    if (isViewingHistory() && !m_mcpInjecting)
        return false;
    if (m_gddmGraphicsMode && action != MappedAction::Attn && action != MappedAction::SysReq)
        return false;
    switch (m_keyboardState) {
    case KeyboardState::Locked:
        return action == MappedAction::Attn || action == MappedAction::SysReq;
    case KeyboardState::ErrorLocked:
        return action == MappedAction::Attn || action == MappedAction::Help
               || action == MappedAction::Reset;
    default:
        return true;
    }
}

void Q5250ScreenWidget::dispatchMappedAction(core::MappedAction action) {
    using core::MappedAction;
    if (m_hostInputPaused ||
        ((m_gddmGraphicsMode || m_keyboardState == KeyboardState::ErrorLocked) && !acceptsInput(action)))
        return;
    if (action != MappedAction::HexInput)
        m_hexDigitsRemaining = 0;
    if (action != MappedAction::None)
        emit sessionKeyUsed(core::KeyboardMapping::actionName(action));

    // PF1..PF24 are AID keys sent to the host.
    if (action >= MappedAction::PF1 && action <= MappedAction::PF24) {
        int pfNumber = static_cast<int>(action) - static_cast<int>(MappedAction::PF1) + 1;
        if (m_encoder) {
            QByteArray encoded = m_encoder->encodePFKey(pfNumber);
            if (!encoded.isEmpty()) processEncodedInput(encoded, /*isAID=*/true);
        }
        return;
    }

    switch (action) {
    case MappedAction::Enter:
    case MappedAction::Clear:
    case MappedAction::RollUp:
    case MappedAction::RollDown:
    case MappedAction::Attn:
    case MappedAction::SysReq:
    case MappedAction::Print: {
        if (!m_encoder) return;
        core::KeyboardAction kbd = core::KeyboardAction::Enter;
        switch (action) {
        case MappedAction::Enter:    kbd = core::KeyboardAction::Enter; break;
        case MappedAction::Clear:    kbd = core::KeyboardAction::Clear; break;
        case MappedAction::RollUp:   kbd = core::KeyboardAction::RollUp; break;
        case MappedAction::RollDown: kbd = core::KeyboardAction::RollDown; break;
        case MappedAction::Attn:     kbd = core::KeyboardAction::Attn; break;
        case MappedAction::SysReq:   kbd = core::KeyboardAction::SysReq; break;
        case MappedAction::Print:    kbd = core::KeyboardAction::Print; break;
        default: return;
        }
        QByteArray encoded = m_encoder->encodeAction(kbd);
        if (!encoded.isEmpty()) processEncodedInput(encoded, /*isAID=*/true);
        return;
    }
    case MappedAction::Help: {
        if (m_operatorErrorCode != 0) {
            if (!m_operatorHelpPending) {
                // RFC 1205 sends the four-digit operator code in packed decimal.
                const int code = m_operatorErrorCode;
                const char high = static_cast<char>(((code / 1000) << 4) | ((code / 100) % 10));
                const char low = static_cast<char>((((code / 10) % 10) << 4) | (code % 10));
                const char packed[] {high, low};
                m_operatorHelpPending = true;
                emit operatorHelpRequested(QByteArray(packed, sizeof(packed)));
            }
            return;
        }
        // 5250 Help AID (0xF3). KeyboardEncoder has no action enum for it yet,
        // so emit the AID byte directly through the same AID response path.
        QByteArray aid;
        aid.append(static_cast<char>(0xF3));
        processEncodedInput(aid, /*isAID=*/true);
        return;
    }

    // Local (block-mode) actions — never go to the host.
    case MappedAction::FieldMark:
        processEncodedInput(QByteArray(1, char(0x1E)), /*isAID=*/false);
        return;
    case MappedAction::CursorSelect:
        handleCursorSelect();
        return;
    case MappedAction::RecordBackspace:
        processEncodedInput(QByteArray(1, char(0xF8)), /*isAID=*/true);
        return;
    case MappedAction::TestRequest:
        emit testRequestRequested();
        return;
    case MappedAction::HexInput:
        m_hexDigitsRemaining = 2;
        m_hexByte = 0;
        return;
    case MappedAction::NewLine:
        moveToNextInputLine();
        return;
    case MappedAction::Tab:         moveToNextField(); return;
    case MappedAction::BackTab:     moveToPreviousField(); return;
    case MappedAction::Home:        moveToFieldStart(); return;
    case MappedAction::End:         moveToFieldEnd(); return;
    case MappedAction::FieldExit:   handleFieldExit(); return;
    case MappedAction::FieldPlus:   handleFieldPlus(); return;
    case MappedAction::FieldMinus:  handleFieldMinus(); return;
    case MappedAction::ArrowUp:     moveCursorUp(); return;
    case MappedAction::ArrowDown:   moveCursorDown(); return;
    case MappedAction::ArrowLeft:   moveCursorLeft(); return;
    case MappedAction::ArrowRight:  moveCursorRight(); return;
    case MappedAction::Backspace:   handleBackspace(); return;
    case MappedAction::Delete:      handleDelete(); return;
    case MappedAction::EraseEOF:    handleEraseEOF(); return;
    case MappedAction::EraseField:  handleEraseField(); return;
    case MappedAction::EraseInput:  handleEraseInput(); return;
    case MappedAction::Dup:         handleDup(); return;
    case MappedAction::Insert:
        m_insertMode = !m_insertMode;
        notifyTerminalStateChanged();
        return;
    case MappedAction::Reset:
        m_hexDigitsRemaining = 0;
        resetOperatorError();
        return;

    case MappedAction::None:
    default:
        return;
    }
}

void Q5250ScreenWidget::dispatchScriptAction(core::MappedAction action) {
    if (action == core::MappedAction::None || !acceptsInput(action))
        return;

    // AIDs are recorded from the terminal response itself.
    const QPointer<Q5250ScreenWidget> display(this);
    if (action > core::MappedAction::SysReq)
        emit logicalKeyRecorded(action);
    if (display)
        dispatchMappedAction(action);
}

void Q5250ScreenWidget::dispatchCharacter(QChar ch, bool recordText) {
    if (!m_screenBuffer || !m_encoder) return;
    if (m_readOnly && !m_mcpInjecting) return;
    if (keyboardState() == KeyboardState::Locked ||
        keyboardState() == KeyboardState::ErrorLocked) {
        return;
    }
    QByteArray encoded = m_encoder->encodeCharacter(ch);
    if (!encoded.isEmpty()) processEncodedInput(encoded, /*isAID=*/false, recordText);
}

QString Q5250ScreenWidget::enterBarcode(const QString &text, ScanCompletion completion) {
    using core::MappedAction;
    if (!m_screenBuffer || m_readOnly || isViewingHistory() || !acceptsInput(MappedAction::None))
        return tr("The terminal is not accepting input.");
    if (m_hexDigitsRemaining > 0)
        return tr("Finish hexadecimal entry before scanning a barcode.");

    const QPoint start = m_screenBuffer->cursorPosition();
    const auto field = m_screenBuffer->getField(start.y(), start.x());
    if (field.length <= 0 || m_screenBuffer->isProtected(start.y(), start.x()))
        return tr("Place the cursor in an editable terminal field.");
    const int columns = m_screenBuffer->cols();
    const int startAddress = start.y() * columns + start.x();
    const int fieldEnd = field.startRow * columns + field.startCol + ScreenBuffer::inputLength(field);
    if (text.isEmpty() || text.size() > fieldEnd - startAddress)
        return tr("The barcode does not fit in the active terminal field.");

    QByteArray encoded;
    encoded.reserve(text.size());
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar character = text.at(i);
        const auto byte = m_codePage.fromUnicode(character);
        if (!character.isPrint() || m_codePage.toUnicode(byte) != character)
            return tr("The barcode contains a character this session cannot type.");
        const int address = startAddress + i;
        if (characterError(field, QPoint(address % columns, address / columns), byte, false))
            return tr("The barcode contains input the active field does not accept.");
        if (m_insertMode) {
            const int last = fieldEnd - 1 - i;
            const auto occupied = m_screenBuffer->character(last / columns, last % columns);
            if (occupied != 0x00 && occupied != 0x40)
                return tr("There is insufficient space to insert the barcode into the field.");
        }
        encoded.append(char(byte));
    }

    for (char byte : encoded)
        processEncodedInput(QByteArray(1, byte), false, true, false);

    if (m_keyboardState == KeyboardState::ErrorLocked)
        return tr("The barcode was entered, but the terminal rejected the completion key.");
    // A host-defined auto-enter field can already have submitted the screen.
    if (!acceptsInput(MappedAction::None))
        return {};
    if (completion == ScanCompletion::Stay) {
        if (m_pendingFieldExit.x() < 0)
            moveCursor(start.y(), start.x());
    } else {
        const auto key = completion == ScanCompletion::Tab ? MappedAction::Tab : MappedAction::Enter;
        emit logicalKeyRecorded(key);
        dispatchMappedAction(key);
        if (m_keyboardState == KeyboardState::ErrorLocked)
            return tr("The barcode was entered, but the terminal rejected the completion key.");
    }
    return {};
}

void Q5250ScreenWidget::activateMenuOption(const QString &number) {
    if (!m_screenBuffer || number.isEmpty()) return;
    if (!acceptsInput(core::MappedAction::Enter)) return;

    // The menu's selection field: where the host put the insert cursor
    // (the cursor itself may have been moved anywhere since), else the
    // field under the cursor; it must be an input field the option fits in
    auto inputField = [this, &number](int row, int col, ScreenBuffer::Field *out) {
        const ScreenBuffer::Field f = m_screenBuffer->getField(row, col);
        if (f.length < number.size() || f.protected_field || f.bypass) return false;
        *out = f;
        return true;
    };
    ScreenBuffer::Field field;
    const QPoint cursor = m_screenBuffer->cursorPosition();
    if (!(m_hasICAddress && inputField(m_icRow, m_icCol, &field)) &&
        !inputField(cursor.y(), cursor.x(), &field))
        return;
    if (field.shiftType == 6) {
        raiseOperatorError(OperatorError::InputOutputField);
        return;
    }
    if (field.shiftType == 1) {
        raiseOperatorError(OperatorError::AlphabeticOnly);
        return;
    }

    // Replace the whole field's content with the option, then send it
    moveCursor(field.startRow, field.startCol);
    emit cursorPositionRecorded(QPoint(field.startCol, field.startRow));
    emit logicalKeyRecorded(core::MappedAction::EraseEOF);
    dispatchMappedAction(core::MappedAction::EraseEOF);
    for (QChar ch : number)
        dispatchCharacter(ch, /*recordText=*/true);
    if (m_keyboardState == KeyboardState::Unlocked)
        dispatchMappedAction(core::MappedAction::Enter);
}

void Q5250ScreenWidget::mousePressEvent(QMouseEvent *event) {
    m_hoverPosition = QPoint(-1, -1);
    updateHoverCursor();
    if (event->button() == Qt::RightButton) {
        QMenu menu(this);
        QAction *copyAction = menu.addAction("Copy");
        copyAction->setEnabled(hasSelection());
        QAction *pasteAction = menu.addAction("Paste");
        pasteAction->setEnabled(!m_readOnly && !isViewingHistory());
        QAction *selectAllAction = menu.addAction("Select All");
        menu.addSeparator();
        QAction *clearSelAction = menu.addAction("Clear Selection");
        clearSelAction->setEnabled(hasSelection());

        QAction *chosen = menu.exec(event->globalPosition().toPoint());
        if (chosen == copyAction) {
            copySelection();
        } else if (chosen == pasteAction) {
            handlePaste();
        } else if (chosen == selectAllAction) {
            selectAll();
        } else if (chosen == clearSelAction) {
            clearSelection();
        }
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton) {
        m_linkPressCell = QPoint(-1, -1);
        QPoint cellPos = screenToCell(event->pos());
        if (cellPos.x() >= 0 && cellPos.y() >= 0) {
            if (m_linksEnabled && event->modifiers() == Qt::ControlModifier) {
                m_pressedLink = linkAt(cellPos);
                if (!m_pressedLink.isEmpty()) {
                    m_linkPressCell = cellPos;
                    m_modifierTap = {};
                }
            }
            if (m_selectionEnabled) {
                // Prepare for click-or-drag: start selection at pressed cell
                m_selecting = true;
                m_selectSingleCell = event->modifiers().testFlag(Qt::AltModifier);
                m_selectionStart = cellPos;
                m_selectionEnd = cellPos;
                update();
                event->accept();
                return;
            }
            if (m_linkPressCell == cellPos) {
                event->accept();
                return;
            }
        }
    }
    QWidget::mousePressEvent(event);
}

void Q5250ScreenWidget::mouseMoveEvent(QMouseEvent *event) {
    if (m_linkPressCell.x() >= 0 && screenToCell(event->pos()) != m_linkPressCell)
        m_linkPressCell = QPoint(-1, -1);
    if (m_selectionEnabled && m_selecting && (event->buttons() & Qt::LeftButton)) {
        QPoint cellPos = screenToCell(event->pos());
        if (cellPos.x() >= 0 && cellPos.y() >= 0) {
            m_selectionEnd = cellPos;
            update(); // Repaint to show updated selection
        }
    }
    m_hoverPosition = event->buttons() == Qt::NoButton ? event->pos() : QPoint(-1, -1);
    m_hoverControl = event->modifiers().testFlag(Qt::ControlModifier);
    updateHoverCursor();
    QWidget::mouseMoveEvent(event);
}

void Q5250ScreenWidget::updateHoverCursor() {
    const QPoint cell = rect().contains(m_hoverPosition) ? screenToCell(m_hoverPosition) : QPoint(-1, -1);
    if (m_linksEnabled && m_hoverControl && !linkAt(cell).isEmpty()) {
        setCursor(Qt::PointingHandCursor);
        return;
    }
    if (m_hotspotDetector.isEnabled() && !isViewingHistory() && cell.x() >= 0) {
        const auto *hotspot = m_selectionEnabled && !m_readOnly
            ? core::HotspotDetector::hotspotAt(m_hotspots, cell.y(), cell.x()) : nullptr;
        setCursor(hotspot ? Qt::PointingHandCursor : Qt::IBeamCursor);
        return;
    }
    if (testAttribute(Qt::WA_SetCursor))
        unsetCursor();
}

void Q5250ScreenWidget::leaveEvent(QEvent *event) {
    m_hoverPosition = QPoint(-1, -1);
    updateHoverCursor();
    QWidget::leaveEvent(event);
}

void Q5250ScreenWidget::mouseReleaseEvent(QMouseEvent *event) {
    m_hoverPosition = event->buttons() == Qt::NoButton ? event->pos() : QPoint(-1, -1);
    m_hoverControl = event->modifiers().testFlag(Qt::ControlModifier);
    updateHoverCursor();
    if (event->button() == Qt::LeftButton) {
        const QPoint linkCell = std::exchange(m_linkPressCell, QPoint(-1, -1));
        const QUrl pressedLink = std::exchange(m_pressedLink, QUrl());
        if (linkCell.x() >= 0 && m_hoverControl && linkCell == screenToCell(event->pos())
            && pressedLink == linkAt(linkCell)) {
            m_modifierTap = {};
            clearSelection();
            event->accept();
            openLink(pressedLink);
            return;
        }
        if (m_selecting && !m_selectSingleCell && m_selectionEnabled && m_screenBuffer) {
            // An unmodified single click retains normal cursor and hotspot behavior.
            if (m_selectionStart == m_selectionEnd &&
                m_selectionStart.x() >= 0 && m_selectionStart.y() >= 0) {
                // Neither hotspots nor cursor moves act on a past screen
                if (!m_readOnly && !isViewingHistory()) {
                    // Check for hotspot click
                    if (m_hotspotDetector.isEnabled()) {
                        const core::Hotspot *hs = core::HotspotDetector::hotspotAt(
                            m_hotspots, m_selectionStart.y(), m_selectionStart.x());
                        if (hs) {
                            emit hotspotActivated(*hs);
                            m_selectionStart = QPoint(-1, -1);
                            m_selectionEnd = QPoint(-1, -1);
                            m_selecting = false;
                            update();
                            event->accept();
                            return;
                        }
                    }
                    // Move cursor on simple click
                    m_screenBuffer->setCursorPosition(m_selectionStart.y(), m_selectionStart.x());
                }
                // Clear selection on simple click
                m_selectionStart = QPoint(-1, -1);
                m_selectionEnd = QPoint(-1, -1);
            }
        }
        m_selecting = false;
        update(); // Final repaint (either cursor moved or selection finalized)
    }
    QWidget::mouseReleaseEvent(event);
}

void Q5250ScreenWidget::openLink(const QUrl &url) {
    if (m_linkOpenConfirm) {
        QMessageBox prompt(QMessageBox::Question, tr("Open terminal link"), url.toString(QUrl::FullyEncoded),
                           QMessageBox::Open | QMessageBox::Cancel, this);
        prompt.setTextFormat(Qt::PlainText);
        prompt.setDefaultButton(QMessageBox::Cancel);
        if (prompt.exec() != QMessageBox::Open)
            return;
    }
    QDesktopServices::openUrl(url);
}

void Q5250ScreenWidget::wheelEvent(QWheelEvent *event) {
    // Mouse scroll up/down → PageUp/PageDown (RollUp/RollDown) for AS/400 menu scrolling.
    // Ctrl+wheel is left to the parent (zoom).
    QPoint delta = event->angleDelta();
    // A new trackpad gesture starts a new notch (its first event has no delta).
    if (event->phase() == Qt::ScrollBegin)
        m_wheelAccumulator = 0;
    if (delta.y() == 0 || (event->modifiers() & Qt::ControlModifier)) {
        QWidget::wheelEvent(event);
        return;
    }
    event->accept();
    // A Roll is sent to the host and locks the keyboard, so scrolling that
    // arrives meanwhile (trackpad momentum) is dropped, not queued.
    if (keyboardState() != KeyboardState::Unlocked
        && keyboardState() != KeyboardState::SystemRequest) {
        m_wheelAccumulator = 0;
        return;
    }
    // High-resolution wheels and trackpads deliver a notch (120) in many
    // small events: send one Roll per full notch, not one per event. A change
    // of direction starts a new notch.
    if ((m_wheelAccumulator > 0) != (delta.y() > 0))
        m_wheelAccumulator = 0;
    m_wheelAccumulator += delta.y();
    if (qAbs(m_wheelAccumulator) < QWheelEvent::DefaultDeltasPerStep)
        return;
    int key = (m_wheelAccumulator > 0) ? Qt::Key_PageUp : Qt::Key_PageDown;
    m_wheelAccumulator = 0;
    QKeyEvent synth(QEvent::KeyPress, key, Qt::NoModifier);
    keyPressEvent(&synth);
}

void Q5250ScreenWidget::focusInEvent(QFocusEvent *event) {
    QWidget::focusInEvent(event);
    // Widget now has focus and can receive keyboard input
}

void Q5250ScreenWidget::focusOutEvent(QFocusEvent *event) {
    m_modifierTap = {};
    QWidget::focusOutEvent(event);
    // Widget lost focus
}

// Integrated input handling (moved from core::InputHandler)
core::KeyChord Q5250ScreenWidget::encoderBaseChord(int key, Qt::KeyboardModifiers mods) {
    // The encoder reads Shift+F1..F12 as PF13..PF24 and Ctrl+Esc as Attn;
    // every other modifier is ignored.
    if (key >= Qt::Key_F1 && key <= Qt::Key_F12 && (mods & Qt::ShiftModifier))
        return {key, Qt::ShiftModifier};
    if (key == Qt::Key_Escape)
        return {key, Qt::ControlModifier};
    return {key, mods & Qt::KeypadModifier};
}

bool Q5250ScreenWidget::isEncoderAidChord(int key, Qt::KeyboardModifiers mods) const {
    if (m_encoder && m_encoder->isPFKey(key))
        return true;
    switch (key) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_PageUp:
    case Qt::Key_PageDown:
    case Qt::Key_SysReq:
        return true;
    case Qt::Key_Escape:
        return (mods & Qt::ControlModifier) != 0;
    default:
        return false;
    }
}

void Q5250ScreenWidget::processKeyEvent(QKeyEvent *event) {
    if (!m_screenBuffer || !m_encoder) {
        return;
    }

    // Local-only keys handled in keyPressEvent - never encode as characters
    int key = event->key();
    switch (key) {
    case Qt::Key_Tab:
    case Qt::Key_Backtab:
    case Qt::Key_Backspace:
    case Qt::Key_Delete:
    case Qt::Key_Insert:
    case Qt::Key_Home:
    case Qt::Key_End:
    case Qt::Key_Left:
    case Qt::Key_Right:
    case Qt::Key_Up:
    case Qt::Key_Down:
        return;
    default:
        break;
    }

    bool shiftPressed = (event->modifiers() & Qt::ShiftModifier) != 0;
    bool ctrlPressed = (event->modifiers() & Qt::ControlModifier) != 0;
    bool altPressed = (event->modifiers() & Qt::AltModifier) != 0;

    // Determine if this is an AID key from the Qt key type, not the encoded byte.
    bool isAID = m_encoder->isPFKey(key) ||
                 key == Qt::Key_Return || key == Qt::Key_Enter ||
                 key == Qt::Key_PageUp || key == Qt::Key_PageDown ||
                 (key == Qt::Key_Escape && ctrlPressed) ||
                 key == Qt::Key_SysReq;

    QByteArray encoded =
        m_encoder->encodeKeyEvent(event, shiftPressed, ctrlPressed, altPressed);

    if (!encoded.isEmpty()) {
        // Byte values are not logged: they are the typed characters,
        // including those entered in non-display (password) fields.
        LOG_DEBUG(QString("[Q5250Widget] processKeyEvent: encoded=%1 bytes, isAID=%2")
            .arg(encoded.size()).arg(isAID));
        processEncodedInput(encoded, isAID);
    }
}

void Q5250ScreenWidget::setErrorLineRow(int row) {
    if (m_errorLineRow == row)
        return;
    restoreErrorLine();
    m_errorLineRow = row;
    showOperatorErrorLine();
}

void Q5250ScreenWidget::saveErrorLine() {
    m_operatorErrorCode = 0;
    m_operatorHelpPending = false;
    captureErrorLine();
}

void Q5250ScreenWidget::captureErrorLine() {
    if (!m_screenBuffer || !m_savedErrorLine.isEmpty())
        return;
    m_savedErrorLineRow = m_errorLineRow < 0 || m_errorLineRow >= m_screenBuffer->rows()
        ? m_screenBuffer->rows() - 1 : m_errorLineRow;
    m_savedErrorLine.reserve(m_screenBuffer->cols());
    for (int col = 0; col < m_screenBuffer->cols(); ++col)
        m_savedErrorLine.append(m_screenBuffer->cell(m_savedErrorLineRow, col));
}

void Q5250ScreenWidget::restoreErrorLine() {
    if (m_savedErrorLine.isEmpty())
        return;
    if (m_screenBuffer && m_savedErrorLineRow >= 0 && m_savedErrorLineRow < m_screenBuffer->rows()) {
        for (int col = 0; col < m_screenBuffer->cols() && col < m_savedErrorLine.size(); ++col)
            m_screenBuffer->cell(m_savedErrorLineRow, col) = m_savedErrorLine[col];
    }
    m_savedErrorLine.clear();
    m_savedErrorLineRow = -1;
    onScreenChanged();
}

void Q5250ScreenWidget::hideOperatorErrorLine() {
    if (m_operatorErrorCode != 0)
        restoreErrorLine();
}

void Q5250ScreenWidget::clearLocalOperatorError() {
    hideOperatorErrorLine();
    m_operatorErrorCode = 0;
    m_operatorHelpPending = false;
}

void Q5250ScreenWidget::resetOperatorError() {
    if (m_keyboardState != KeyboardState::ErrorLocked)
        return;
    restoreErrorLine();
    setKeyboardState(KeyboardState::Unlocked);
    m_screenBuffer->setCursorVisible(true);
    updateCursorWidget();
}

void Q5250ScreenWidget::showOperatorErrorLine() {
    if (m_operatorErrorCode == 0 || m_hostScreenUpdateInProgress || !m_savedErrorLine.isEmpty())
        return;
    captureErrorLine();
    const QString code = QStringLiteral("%1").arg(m_operatorErrorCode, 4, 10, QLatin1Char('0'));
    CellAttributes attributes;
    attributes.color = 12;
    const int row = m_savedErrorLineRow;
    for (int col = 0; col < m_screenBuffer->cols(); ++col) {
        const auto byte = col < code.size() ? static_cast<uint8_t>(0xF0 + code[col].digitValue())
                                            : static_cast<uint8_t>(0x40);
        m_screenBuffer->writeChar(row, col, byte, attributes);
    }
}

QString Q5250ScreenWidget::operatorErrorDescription() const {
    if (m_operatorErrorCode == 0)
        return {};
    switch (static_cast<OperatorError>(m_operatorErrorCode)) {
    case OperatorError::InputOutputField:      return tr("this field accepts data from an input device only");
    case OperatorError::Protected:             return tr("cursor in protected area of display");
    case OperatorError::MandatoryEnter:        return tr("a mandatory input field is empty");
    case OperatorError::AlphabeticOnly:        return tr("character is invalid in the alphabetic field");
    case OperatorError::NumericOnly:           return tr("character is invalid in the numeric field");
    case OperatorError::SignedDigitsOnly:      return tr("the signed field accepts only digits");
    case OperatorError::SignPosition:          return tr("a digit cannot replace the field sign");
    case OperatorError::InsertFull:            return tr("the field is full in insert mode");
    case OperatorError::MandatoryFillExit:     return tr("the field must be filled before exit");
    case OperatorError::FieldExitRequired:     return tr("the field requires Field Exit");
    case OperatorError::DupDisallowed:        return tr("the field does not allow Dup");
    case OperatorError::MandatoryEnterExit:    return tr("the field requires input before exit");
    case OperatorError::InvalidHex:            return tr("invalid hexadecimal input");
    case OperatorError::DigitsOnly:            return tr("the field accepts only digits");
    case OperatorError::FieldMinusUnits:       return tr("Field Minus requires a digit in the last position");
    case OperatorError::CursorSelectNeedsExit: return tr("exit the input field before Cursor Select");
    case OperatorError::CursorSelectUnavailable: return tr("Cursor Select is unavailable at this position");
    }
    return tr("unknown operator error");
}

void Q5250ScreenWidget::raiseOperatorError(OperatorError error) {
    if (!m_screenBuffer || m_keyboardState == KeyboardState::ErrorLocked)
        return;
    m_operatorErrorCode = static_cast<int>(error);
    showOperatorErrorLine();
    setKeyboardState(KeyboardState::ErrorLocked);
    m_screenBuffer->setCursorVisible(true);
    updateCursorWidget();
}

std::optional<Q5250ScreenWidget::OperatorError> Q5250ScreenWidget::characterError(
        const ScreenBuffer::Field &field, const QPoint &cursor, uint8_t byte, bool enteringHex) const {
    if (m_screenBuffer->isProtected(cursor.y(), cursor.x()))
        return OperatorError::Protected;
    if (enteringHex && field.shiftType != 0 && field.shiftType != 2 && field.shiftType != 4)
        return OperatorError::InvalidHex;
    if (field.shiftType == 6)
        return OperatorError::InputOutputField;
    if (field.fieldExitReq && cursor == m_pendingFieldExit)
        return OperatorError::FieldExitRequired;

    const int columns = m_screenBuffer->cols();
    if (ScreenBuffer::isSignedNumeric(field) && cursor.y() * columns + cursor.x() >=
            field.startRow * columns + field.startCol + ScreenBuffer::inputLength(field))
        return OperatorError::SignPosition;
    if (byte == 0x1E)
        return (field.ffw1 & 0x10) ? std::nullopt : std::optional{OperatorError::DupDisallowed};
    if (field.length <= 0)
        return std::nullopt;

    const bool digit = byte >= 0xF0 && byte <= 0xF9;
    switch (field.shiftType) {
    case 1: {
        const auto typed = m_codePage.toUnicode(byte);
        if (!typed.isLetter() && typed != u' ' && typed != u',' && typed != u'.' && typed != u'-' && typed != u'\'')
            return OperatorError::AlphabeticOnly;
        break;
    }
    case 3:
        if (!digit && byte != 0x40 && byte != 0x6B && byte != 0x4B && byte != 0x4E && byte != 0x60)
            return OperatorError::NumericOnly;
        break;
    case 5:
        if (!digit)
            return OperatorError::DigitsOnly;
        break;
    case 7:
        if (!digit)
            return OperatorError::SignedDigitsOnly;
        break;
    default:
        break;
    }
    return std::nullopt;
}

void Q5250ScreenWidget::processEncodedInput(const QByteArray &data, bool isAID, bool recordText, bool advanceOnFull) {
    if (m_hostInputPaused || data.isEmpty() || !m_screenBuffer) {
        return;
    }

    uint8_t firstByte = static_cast<uint8_t>(data[0]);
    if (m_gddmGraphicsMode) {
        const auto action = firstByte == 0x70 ? core::MappedAction::Attn
            : firstByte == 0x71 ? core::MappedAction::SysReq : core::MappedAction::None;
        if (!isAID || !acceptsInput(action))
            return;
    }

    // AID detection is determined by the caller (processKeyEvent) based on the
    // original Qt key event, NOT by the encoded byte value.

    if (isAID) {
        // Attn key - telnet-level signal, not a normal AID response
        if (firstByte == 0x70) { // AID_ATTN
            emit aidKeyRecorded(firstByte); // so macros replay it
            emit attentionRequested();
            setKeyboardState(KeyboardState::Locked, true);
            if (m_insertMode) {
                m_insertMode = false;
                notifyTerminalStateChanged();
            }
            return;
        }
        // SysReq key - telnet-level signal
        if (firstByte == 0x71) { // AID_SYSREQ
            emit aidKeyRecorded(firstByte); // so macros replay it
            emit systemRequestRequested();
            return;
        }

        if (!checkMandatoryEnter(firstByte))
            return;

        // Right-adjust the current field before sending (per spec)
        QPoint cursor = m_screenBuffer->cursorPosition();
        if (firstByte != 0xF8) // Record Backspace only sends the cursor and AID.
            rightAdjustField(cursor.y(), cursor.x());

        // AID key: build field response and send to host
        QByteArray aidResponse = buildAIDResponse(firstByte);
        // The response carries modified field data (sign-on password
        // included), so only its size is logged.
        LOG_DEBUG(QString("[Q5250Widget] AID key pressed: aid=0x%1 cursor=(%2,%3) response=%4 bytes")
            .arg(firstByte, 2, 16, QChar('0')).arg(cursor.y() + 1).arg(cursor.x() + 1)
            .arg(aidResponse.size()));
        emit inputReady(aidResponse);
        emit aidKeyRecorded(firstByte);
        // Lock keyboard after sending AID - host must unlock via CC bytes
        setKeyboardState(KeyboardState::Locked, true);

        // Reset insert mode on AID key press
        if (m_insertMode) {
            m_insertMode = false;
            notifyTerminalStateChanged();
        }
        emit aidResponseSent();
    } else {
        if (m_keyboardState == KeyboardState::ErrorLocked)
            return;
        const bool enteringHex = m_hexDigitsRemaining > 0;
        if (enteringHex) {
            const QChar digit = m_codePage.toUnicode(firstByte).toUpper();
            const int code = digit.unicode();
            const int value = code >= '0' && code <= '9' ? code - '0'
                : code >= 'A' && code <= 'F' ? code - 'A' + 10 : -1;
            if (value < 0 || (m_hexDigitsRemaining == 2 && value < 4)) {
                m_hexDigitsRemaining = 0;
                raiseOperatorError(OperatorError::InvalidHex);
                return;
            }
            m_hexByte = static_cast<uint8_t>((m_hexByte << 4) | value);
            if (--m_hexDigitsRemaining > 0)
                return;
            // The Functions Reference permits keyboard hex values 40 through FE.
            if (m_hexByte == 0xFF) {
                raiseOperatorError(OperatorError::InvalidHex);
                return;
            }
            firstByte = m_hexByte;
        }
        // Regular EBCDIC character: write locally to screen buffer
        QPoint cursor = m_screenBuffer->cursorPosition();
        int row = cursor.y();
        int col = cursor.x();

        // A log consumer only receives the display-safe character description.
        const bool hidden = m_screenBuffer->attributes(row, col).nonDisplay;
        const QChar typed = m_codePage.toUnicode(firstByte);
        emit sessionKeyUsed(hidden ? QStringLiteral("[redacted]")
                                   : typed.isPrint() ? QString(typed) : QStringLiteral("[control]"));

        const auto field = m_screenBuffer->getField(row, col);
        if (const auto error = characterError(field, cursor, firstByte, enteringHex)) {
            raiseOperatorError(*error);
            return;
        }
        const bool fieldMark = firstByte == 0x1E;
        if (field.length > 0 && !fieldMark) {
            // Monocase: convert EBCDIC lowercase to uppercase
            if (field.monocase) {
                if (firstByte >= 0x81 && firstByte <= 0x89)
                    firstByte = firstByte - 0x81 + 0xC1; // a-i -> A-I
                else if (firstByte >= 0x91 && firstByte <= 0x99)
                    firstByte = firstByte - 0x91 + 0xD1; // j-r -> J-R
                else if (firstByte >= 0xA2 && firstByte <= 0xA9)
                    firstByte = firstByte - 0xA2 + 0xE2; // s-z -> S-Z
            }
        }

        // Insert mode: shift field data right before writing
        if (m_insertMode && field.length > 0) {
            int fieldStart = field.startRow * m_screenBuffer->cols() + field.startCol;
            int fieldEnd = fieldStart + ScreenBuffer::inputLength(field);
            int curAddr = row * m_screenBuffer->cols() + col;

            // Check if last position has data - insert would overflow
            int lastAddr = fieldEnd - 1;
            int lastR = lastAddr / m_screenBuffer->cols();
            int lastC = lastAddr % m_screenBuffer->cols();
            uint8_t lastCh = m_screenBuffer->character(lastR, lastC);
            if (lastCh != 0x40 && lastCh != 0x00) {
                raiseOperatorError(OperatorError::InsertFull);
                return;
            }

            // Shift right from end of field to cursor position
            for (int addr = fieldEnd - 1; addr > curAddr; --addr) {
                int srcR = (addr - 1) / m_screenBuffer->cols();
                int srcC = (addr - 1) % m_screenBuffer->cols();
                int dstR = addr / m_screenBuffer->cols();
                int dstC = addr % m_screenBuffer->cols();
                m_screenBuffer->copyFieldCharacter(srcR, srcC, dstR, dstC);
            }
        }

        m_screenBuffer->writeChar(row, col, firstByte);
        m_screenBuffer->markFieldModified(row, col);
        if (!fieldMark) {
            if (hidden)
                emit secretInputRecorded(QPoint(field.startCol, field.startRow));
            else if (recordText)
                emit textInputRecorded(QString(m_codePage.toUnicode(firstByte)));
        }

        // Field boundary-aware cursor advancement; a signed numeric
        // field is full before its sign position
        if (field.length > 0) {
            int fieldStart = field.startRow * m_screenBuffer->cols() + field.startCol;
            int fieldEnd = fieldStart + ScreenBuffer::inputLength(field);
            int curAddr = row * m_screenBuffer->cols() + col;

            if (curAddr + 1 >= fieldEnd) {
                if (ScreenBuffer::isSignedNumeric(field)) {
                    // Leave the cursor on the reserved sign cell so an exit
                    // key can commit the full number and choose its sign.
                    m_screenBuffer->setCursorPosition(fieldEnd / m_screenBuffer->cols(),
                                                      fieldEnd % m_screenBuffer->cols());
                } else if (field.autoEnter) {
                    rightAdjustField(row, col);
                    sendAutoEnter();
                } else if (field.fieldExitReq) {
                    // Remember that the last character was already entered.
                    m_pendingFieldExit = cursor;
                } else {
                    rightAdjustField(row, col);
                    if (advanceOnFull) {
                        const auto nextField = findNextField(row, col);
                        if (nextField.length > 0)
                            m_screenBuffer->setCursorPosition(nextField.startRow, nextField.startCol);
                    }
                }
                update();
                return;
            }
        }

        // Normal advancement within field
        col++;
        if (col >= m_screenBuffer->cols()) {
            col = 0;
            row++;
            if (row >= m_screenBuffer->rows()) {
                row = m_screenBuffer->rows() - 1;
            }
        }
        m_screenBuffer->setCursorPosition(row, col);
        update();
    }
}

void Q5250ScreenWidget::moveToNextField() {
    if (!m_screenBuffer) {
        return;
    }

    // Right-adjust current field on exit
    m_cursorPos = m_screenBuffer->cursorPosition();
    rightAdjustField(m_cursorPos.y(), m_cursorPos.x());

    ScreenBuffer::Field nextField = findNextField(m_cursorPos.y(), m_cursorPos.x());
    if (nextField.length > 0) {
        LOG_DEBUG(QString("[Q5250Widget] Tab: moveToNextField from (%1,%2) -> field at (%3,%4) len=%5")
            .arg(m_cursorPos.y()).arg(m_cursorPos.x())
            .arg(nextField.startRow).arg(nextField.startCol).arg(nextField.length));
        moveCursor(nextField.startRow, nextField.startCol);
    }
}

void Q5250ScreenWidget::moveToNextInputLine() {
    if (!m_screenBuffer)
        return;
    const QPoint cursor = m_screenBuffer->cursorPosition();
    rightAdjustField(cursor.y(), cursor.x());
    const ScreenBuffer::Field next = findNextField(cursor.y(), m_screenBuffer->cols() - 1);
    if (next.length > 0)
        moveCursor(next.startRow, next.startCol);
}

void Q5250ScreenWidget::handleCursorSelect() {
    if (!m_screenBuffer)
        return;
    const QPoint cursor = m_screenBuffer->cursorPosition();
    const auto field = m_screenBuffer->getField(cursor.y(), cursor.x());
    if (field.fieldExitReq && cursor == m_pendingFieldExit) {
        raiseOperatorError(OperatorError::CursorSelectNeedsExit);
        return;
    }
    bool selectable = false;
    for (qsizetype i = 0; i + 1 < field.controlWords.size(); i += 2) {
        const auto value = static_cast<uint8_t>(field.controlWords.at(i + 1));
        if (static_cast<uint8_t>(field.controlWords.at(i)) == 0x81 && (value == 2 || value == 3)) {
            selectable = true;
            break;
        }
    }
    if (!selectable || field.protected_field || field.bypass) {
        raiseOperatorError(OperatorError::CursorSelectUnavailable);
        return;
    }

    // Select/deselect the designator without moving the text cursor.
    const auto designator = m_screenBuffer->character(field.startRow, field.startCol);
    const auto question = m_codePage.fromUnicode(QLatin1Char('?'));
    const auto greater = m_codePage.fromUnicode(QLatin1Char('>'));
    if (designator == question || designator == greater) {
        m_screenBuffer->writeChar(field.startRow, field.startCol, designator == question ? greater : question);
        m_screenBuffer->markFieldModified(field.startRow, field.startCol);
    }
    if (field.autoEnter)
        processEncodedInput(QByteArray(1, char(0x3F)), /*isAID=*/true);
}

void Q5250ScreenWidget::moveToPreviousField() {
    if (!m_screenBuffer) {
        return;
    }

    // Right-adjust current field on exit
    m_cursorPos = m_screenBuffer->cursorPosition();
    rightAdjustField(m_cursorPos.y(), m_cursorPos.x());

    ScreenBuffer::Field prevField = findPreviousField(m_cursorPos.y(), m_cursorPos.x());
    if (prevField.length > 0) {
        LOG_DEBUG(QString("[Q5250Widget] Backtab: moveToPreviousField from (%1,%2) -> field at (%3,%4) len=%5")
            .arg(m_cursorPos.y()).arg(m_cursorPos.x())
            .arg(prevField.startRow).arg(prevField.startCol).arg(prevField.length));
        moveCursor(prevField.startRow, prevField.startCol);
    }
}

void Q5250ScreenWidget::moveToFieldStart() {
    if (!m_screenBuffer) {
        return;
    }
    m_cursorPos = m_screenBuffer->cursorPosition();
    ScreenBuffer::Field field = m_screenBuffer->getField(m_cursorPos.y(), m_cursorPos.x());
    if (field.length > 0) {
        moveCursor(field.startRow, field.startCol);
    }
}

void Q5250ScreenWidget::moveToFieldEnd() {
    if (!m_screenBuffer) {
        return;
    }
    m_cursorPos = m_screenBuffer->cursorPosition();
    ScreenBuffer::Field field = m_screenBuffer->getField(m_cursorPos.y(), m_cursorPos.x());
    if (field.length > 0) {
        // Compute end position accounting for fields that wrap across rows
        int cols = m_screenBuffer->cols();
        int linearStart = field.startRow * cols + field.startCol;
        int linearEnd = linearStart + field.length - 1;
        int endRow = linearEnd / cols;
        int endCol = linearEnd % cols;
        moveCursor(endRow, endCol);
    }
}

void Q5250ScreenWidget::moveCursor(int row, int col) {
    if (m_screenBuffer) {
        m_screenBuffer->setCursorPosition(row, col);
        m_cursorPos = m_screenBuffer->cursorPosition();
    }
}

void Q5250ScreenWidget::moveCursorLeft() {
    if (!m_screenBuffer)
        return;
    m_cursorPos = m_screenBuffer->cursorPosition();
    int row = m_cursorPos.y();
    int col = m_cursorPos.x();
    if (col > 0) {
        moveCursor(row, col - 1);
    } else if (row > 0) {
        moveCursor(row - 1, m_screenBuffer->cols() - 1);
    }
}

void Q5250ScreenWidget::moveCursorRight() {
    if (!m_screenBuffer)
        return;
    m_cursorPos = m_screenBuffer->cursorPosition();
    int row = m_cursorPos.y();
    int col = m_cursorPos.x();
    if (col + 1 < m_screenBuffer->cols()) {
        moveCursor(row, col + 1);
    } else if (row + 1 < m_screenBuffer->rows()) {
        moveCursor(row + 1, 0);
    }
}

void Q5250ScreenWidget::moveCursorUp() {
    if (!m_screenBuffer)
        return;
    m_cursorPos = m_screenBuffer->cursorPosition();
    int row = m_cursorPos.y();
    int col = m_cursorPos.x();
    if (row > 0) {
        moveCursor(row - 1, col);
    }
}

void Q5250ScreenWidget::moveCursorDown() {
    if (!m_screenBuffer)
        return;
    m_cursorPos = m_screenBuffer->cursorPosition();
    int row = m_cursorPos.y();
    int col = m_cursorPos.x();
    if (row + 1 < m_screenBuffer->rows()) {
        moveCursor(row + 1, col);
    }
}

// Auto-enter (FFW2 0x80, DDS CHECK(ER)) performs the Enter function, so the
// host receives the Enter AID. 0x3F is the selector light pen auto-enter
// AID and is rejected for keyboard input (CPF5257).
void Q5250ScreenWidget::sendAutoEnter() {
    constexpr uint8_t enter = 0xF1;
    if (m_hostInputPaused || !checkMandatoryEnter(enter))
        return;
    emit inputReady(buildAIDResponse(enter));
    setKeyboardState(KeyboardState::Locked, true);
    if (m_insertMode) {
        m_insertMode = false;
        notifyTerminalStateChanged();
    }
    emit aidResponseSent();
}

bool Q5250ScreenWidget::aidSendsNoFieldData(const uint8_t mask[3], uint8_t aidByte) {
    if (aidByte == 0xBD || aidByte == 0xF3 || aidByte == 0xF6 || aidByte == 0xF8)
        // Clear, Help, Print, Record Backspace
        return true;
    int pf = 0;
    if (aidByte >= 0x31 && aidByte <= 0x3C)
        pf = aidByte - 0x31 + 1;       // PF1-PF12
    else if (aidByte >= 0xB1 && aidByte <= 0xBC)
        pf = aidByte - 0xB1 + 13;      // PF13-PF24
    else
        return false;                  // Enter, Roll, and other data-bearing AIDs
    const int byte = 2 - (pf - 1) / 8;
    const uint8_t bit = uint8_t(1u << ((pf - 1) % 8));
    return (mask[byte] & bit) != 0;
}

bool Q5250ScreenWidget::checkMandatoryEnter(uint8_t aidByte) {
    if (aidSendsNoFieldData(m_cmdKeyMask, aidByte))
        return true;

    const auto fields = m_screenBuffer->fields();
    const ScreenBuffer::Field *first = nullptr;
    for (const auto &field : fields) {
        if (field.length <= 0 || !field.mandatoryEnter || field.modified
            || field.protected_field || field.bypass)
            continue;
        if (!first || field.startRow < first->startRow
            || (field.startRow == first->startRow && field.startCol < first->startCol))
            first = &field;
    }
    if (!first)
        return true;

    // IBM 5494 User’s Guide, operator error 0007 for a display with
    // unentered mandatory input when submitting its data to the host.
    // Raise it before moving the cursor: a script waiting for this key takes
    // a cursor notification with an unlocked keyboard for the host's answer.
    raiseOperatorError(OperatorError::MandatoryEnter);
    m_screenBuffer->setCursorPosition(first->startRow, first->startCol);
    return false;
}

QByteArray Q5250ScreenWidget::buildAIDResponse(uint8_t aidByte) {
    QByteArray response;

    if (!m_screenBuffer) {
        response.append(static_cast<char>(0));
        response.append(static_cast<char>(0));
        response.append(static_cast<char>(aidByte));
        return response;
    }

    QPoint cursor = m_screenBuffer->cursorPosition();
    // 5250 response format: row (1-based), col (1-based), AID byte
    response.append(static_cast<char>(cursor.y() + 1));
    response.append(static_cast<char>(cursor.x() + 1));
    response.append(static_cast<char>(aidByte));

    // Non-data AIDs send only the cursor address and the AID.
    if (aidSendsNoFieldData(m_cmdKeyMask, aidByte)) {
        LOG_DEBUG(QString("[Q5250Widget] buildAIDResponse: aid=0x%1 sends no field data")
            .arg(aidByte, 2, 16, QChar('0')));
        return response;
    }

    if (m_readType == tn5250::protocol::CC_READ_INPUT_FIELDS)
        return response + m_screenBuffer->getOrderedInputData();

    // Read MDT Fields prefixes each modified field with its data address.
    const auto fieldsToSend = m_screenBuffer->getModifiedFields();
    const auto format = m_readType == tn5250::protocol::CC_READ_MDT_FIELDS_ALT
        ? ScreenBuffer::InboundFieldFormat::ModifiedAlternate
        : ScreenBuffer::InboundFieldFormat::Modified;
    LOG_DEBUG(QString("[Q5250Widget] buildAIDResponse: aid=0x%1 cursor=(%2,%3) fields=%4 (readType=0x%5)")
        .arg(aidByte, 2, 16, QChar('0')).arg(cursor.y() + 1).arg(cursor.x() + 1)
        .arg(fieldsToSend.size()).arg(m_readType, 2, 16, QChar('0')));
    for (const auto &field : fieldsToSend) {
        response.append(static_cast<char>(0x11)); // SBA order
        response.append(static_cast<char>(field.startRow + 1));
        response.append(static_cast<char>(field.startCol + 1));
        response.append(m_screenBuffer->getInboundFieldData(field, format));
    }

    return response;
}

void Q5250ScreenWidget::handleBackspace() {
    if (!m_screenBuffer) return;

    QPoint cursor = m_screenBuffer->cursorPosition();
    int row = cursor.y();
    int col = cursor.x();

    // Move cursor back one position
    if (col > 0) {
        col--;
    } else if (row > 0) {
        row--;
        col = m_screenBuffer->cols() - 1;
    } else {
        return; // At position (0,0), nothing to do
    }

    // Only delete if position is unprotected
    if (!m_screenBuffer->isProtected(row, col)) {
        m_screenBuffer->writeChar(row, col, 0x40); // EBCDIC space
        m_screenBuffer->markFieldModified(row, col);
        m_screenBuffer->setCursorPosition(row, col);
        update();
    }
}

void Q5250ScreenWidget::handleDelete() {
    if (!m_screenBuffer) return;

    QPoint cursor = m_screenBuffer->cursorPosition();
    int row = cursor.y();
    int col = cursor.x();

    // Only delete if position is unprotected
    if (!m_screenBuffer->isProtected(row, col)) {
        // Shift field content left from cursor to end of field
        ScreenBuffer::Field field = m_screenBuffer->getField(row, col);
        if (field.length > 0) {
            int fieldStart = field.startRow * m_screenBuffer->cols() + field.startCol;
            // The sign of a signed numeric field stays where it is
            int fieldEnd = fieldStart + ScreenBuffer::inputLength(field);
            int curAddr = row * m_screenBuffer->cols() + col;
            if (curAddr >= fieldEnd) return;

            for (int addr = curAddr; addr < fieldEnd - 1; ++addr) {
                int srcR = (addr + 1) / m_screenBuffer->cols();
                int srcC = (addr + 1) % m_screenBuffer->cols();
                int dstR = addr / m_screenBuffer->cols();
                int dstC = addr % m_screenBuffer->cols();
                m_screenBuffer->copyFieldCharacter(srcR, srcC, dstR, dstC);
            }
            // Clear last position in field
            int lastAddr = fieldEnd - 1;
            int lastR = lastAddr / m_screenBuffer->cols();
            int lastC = lastAddr % m_screenBuffer->cols();
            m_screenBuffer->writeChar(lastR, lastC, 0x40); // EBCDIC space
            m_screenBuffer->markFieldModified(row, col);
            update();
        }
    }
}

// Private helpers
ScreenBuffer::Field Q5250ScreenWidget::findNextField(int startRow, int startCol) const {
    if (!m_screenBuffer) {
        return ScreenBuffer::Field();
    }
    const auto &fields = m_screenBuffer->fields();
    if (fields.isEmpty()) {
        return ScreenBuffer::Field();
    }
    int cols = m_screenBuffer->cols();
    int curAddr = startRow * cols + startCol;

    // First pass: find first eligible field strictly after cursor position
    ScreenBuffer::Field best;
    int bestAddr = INT_MAX;
    for (const auto &f : fields) {
        if (f.length <= 0 || f.protected_field || f.bypass) continue;
        int fAddr = f.startRow * cols + f.startCol;
        if (fAddr > curAddr && fAddr < bestAddr) {
            best = f;
            bestAddr = fAddr;
        }
    }
    if (best.length > 0) return best;

    // Wrap around: find the first eligible field from the top of the screen
    bestAddr = INT_MAX;
    for (const auto &f : fields) {
        if (f.length <= 0 || f.protected_field || f.bypass) continue;
        int fAddr = f.startRow * cols + f.startCol;
        if (fAddr < bestAddr) {
            best = f;
            bestAddr = fAddr;
        }
    }
    return best;
}

ScreenBuffer::Field Q5250ScreenWidget::findPreviousField(int startRow, int startCol) const {
    if (!m_screenBuffer) {
        return ScreenBuffer::Field();
    }
    const auto &fields = m_screenBuffer->fields();
    if (fields.isEmpty()) {
        return ScreenBuffer::Field();
    }
    int cols = m_screenBuffer->cols();
    int curAddr = startRow * cols + startCol;

    // First pass: find the closest eligible field strictly before cursor position
    ScreenBuffer::Field best;
    int bestAddr = -1;
    for (const auto &f : fields) {
        if (f.length <= 0 || f.protected_field || f.bypass) continue;
        int fAddr = f.startRow * cols + f.startCol;
        if (fAddr < curAddr && fAddr > bestAddr) {
            best = f;
            bestAddr = fAddr;
        }
    }
    if (best.length > 0) return best;

    // Wrap around: find the last eligible field on screen
    bestAddr = -1;
    for (const auto &f : fields) {
        if (f.length <= 0 || f.protected_field || f.bypass) continue;
        int fAddr = f.startRow * cols + f.startCol;
        if (fAddr > bestAddr) {
            best = f;
            bestAddr = fAddr;
        }
    }
    return best;
}

void Q5250ScreenWidget::handleEraseInput() {
    if (!m_screenBuffer) return;
    LOG_DEBUG(QString("[Q5250Widget] handleEraseInput: clearing modified input fields, moving cursor to IC=(%1,%2)")
        .arg(m_icRow).arg(m_icCol));

    // Null modified fields while retaining their MDT flags for the host.
    const auto fields = m_screenBuffer->fields();
    for (const auto &field : fields) {
        if (field.protected_field || !field.modified)
            continue;
        const int address = field.startRow * m_screenBuffer->cols() + field.startCol;
        for (int i = 0; i < field.length; ++i) {
            const int row = (address + i) / m_screenBuffer->cols();
            const int col = (address + i) % m_screenBuffer->cols();
            m_screenBuffer->writeChar(row, col, 0x00);
        }
    }

    // Move to the host's IC address when the current presentation space has
    // one.  Otherwise use the first eligible field; Clear Unit invalidates
    // the prior screen's IC address.
    if (m_hasICAddress) {
        m_screenBuffer->setCursorPosition(m_icRow, m_icCol);
    } else {
        for (const auto &field : fields) {
            if (field.length > 0 && !field.protected_field && !field.bypass) {
                m_screenBuffer->setCursorPosition(field.startRow, field.startCol);
                break;
            }
        }
    }
    update();
}

void Q5250ScreenWidget::rightAdjustField(int row, int col) {
    if (!m_screenBuffer) return;
    ScreenBuffer::Field field = m_screenBuffer->getField(row, col);
    // Layout adjustment must not count as operator entry in a mandatory field.
    if (field.mandatoryEnter && !field.modified)
        return;
    // Per SA21-9247-6 p.2-69, rightAdjust values (FFW2 bits 5-7):
    //   5 (101) = right adjust, zero fill
    //   6 (110) = right adjust, blank fill
    //   7 (111) = mandatory fill (not right-adjust)
    // A signed numeric field is right-adjusted even without those bits, and
    // its last position is the sign, which the digits never move into
    // (5494 Functions Reference, FFW "Signed numeric"; lib5250
    // tn5250_display_field_adjust, tn5250j Screen5250.fieldExit)
    const bool isSigned = ScreenBuffer::isSignedNumeric(field);
    if (field.length <= 0 || (field.rightAdjust != 5 && field.rightAdjust != 6 && !isSigned)) return;

    int fieldStart = field.startRow * m_screenBuffer->cols() + field.startCol;
    int fieldEnd = fieldStart + ScreenBuffer::inputLength(field);

    // Find last non-blank character
    int lastData = fieldStart - 1;
    for (int addr = fieldEnd - 1; addr >= fieldStart; --addr) {
        int r = addr / m_screenBuffer->cols();
        int c = addr % m_screenBuffer->cols();
        uint8_t ch = m_screenBuffer->character(r, c);
        if (ch != 0x40 && ch != 0x00) {
            lastData = addr;
            break;
        }
    }

    int dataLen = lastData - fieldStart + 1;
    if (dataLen <= 0) return;

    // Right-zero fields also zero-fill existing leading blanks when the
    // last position already contains data (for example after Dup).
    if (field.rightAdjust == 5) {
        const int cols = m_screenBuffer->cols();
        for (int addr = fieldStart; addr < lastData; ++addr) {
            const int r = addr / cols;
            const int c = addr % cols;
            const uint8_t byte = m_screenBuffer->character(r, c);
            if (byte != 0x40 && byte != 0x00)
                break;
            m_screenBuffer->writeChar(r, c, 0xF0);
            m_screenBuffer->markFieldModified(r, c);
        }
    }
    if (dataLen >= fieldEnd - fieldStart) return;

    // Fill character: EBCDIC '0' (0xF0) for zero-fill, EBCDIC space (0x40) for blank-fill
    uint8_t fillChar = (field.rightAdjust == 5) ? 0xF0 : 0x40;

    // Shift data to the right
    int shift = (fieldEnd - fieldStart) - dataLen;
    for (int addr = fieldEnd - 1; addr >= fieldStart; --addr) {
        int srcAddr = addr - shift;
        int r = addr / m_screenBuffer->cols();
        int c = addr % m_screenBuffer->cols();
        if (srcAddr >= fieldStart) {
            int srcR = srcAddr / m_screenBuffer->cols();
            int srcC = srcAddr % m_screenBuffer->cols();
            m_screenBuffer->copyFieldCharacter(srcR, srcC, r, c);
        } else {
            m_screenBuffer->writeChar(r, c, fillChar);
        }
    }
    m_screenBuffer->markFieldModified(field.startRow, field.startCol);
    update();
}

// Null the field from the cursor to its end. The sign position of a signed
// numeric field is left to the caller, which writes the sign
void Q5250ScreenWidget::clearToFieldEnd(const ScreenBuffer::Field &field, int row, int col) {
    const int cols = m_screenBuffer->cols();
    const int fieldEnd = field.startRow * cols + field.startCol + ScreenBuffer::inputLength(field);
    for (int addr = row * cols + col; addr < fieldEnd; ++addr)
        m_screenBuffer->writeChar(addr / cols, addr % cols, 0x00);
}

void Q5250ScreenWidget::writeSign(const ScreenBuffer::Field &field, uint8_t sign) {
    const int cols = m_screenBuffer->cols();
    const int signAddr = field.startRow * cols + field.startCol + field.length - 1;
    m_screenBuffer->writeChar(signAddr / cols, signAddr % cols, sign);
}

bool Q5250ScreenWidget::finishFieldInput(const ScreenBuffer::Field &field, const QPoint &cursor) {
    if (field.mandatoryEnter && !field.modified) {
        raiseOperatorError(OperatorError::MandatoryEnterExit);
        return false;
    }
    const QPoint start(field.startCol, field.startRow);
    const bool mustBeFull = field.rightAdjust == 7 && cursor != start;
    if (mustBeFull) {
        const int cols = m_screenBuffer->cols();
        const int address = field.startRow * cols + field.startCol;
        for (int i = 0; i < ScreenBuffer::inputLength(field); ++i) {
            const auto byte = m_screenBuffer->character((address + i) / cols, (address + i) % cols);
            if (byte == 0x00 || byte == 0x40) {
                raiseOperatorError(OperatorError::MandatoryFillExit);
                return false;
            }
        }
    }
    if (!mustBeFull && cursor != m_pendingFieldExit)
        clearToFieldEnd(field, cursor.y(), cursor.x());
    m_pendingFieldExit = QPoint(-1, -1);
    rightAdjustField(field.startRow, field.startCol);
    return true;
}

void Q5250ScreenWidget::handleFieldExit() {
    if (!m_screenBuffer) return;
    const QPoint cursor = m_screenBuffer->cursorPosition();
    const int row = cursor.y();
    const int col = cursor.x();
    if (m_screenBuffer->isProtected(row, col)) {
        raiseOperatorError(OperatorError::Protected);
        return;
    }

    const ScreenBuffer::Field field = m_screenBuffer->getField(row, col);
    if (!finishFieldInput(field, cursor))
        return;

    if (ScreenBuffer::isSignedNumeric(field))
        writeSign(field, 0x40);

    m_screenBuffer->markFieldModified(field.startRow, field.startCol);

    // Leaving an auto-enter field this way enters the screen too.
    if (field.autoEnter) {
        sendAutoEnter();
        update();
        return;
    }

    // Advance to next field
    ScreenBuffer::Field nextField = findNextField(row, col);
    if (nextField.length > 0) {
        m_screenBuffer->setCursorPosition(nextField.startRow, nextField.startCol);
    }
    update();
}

void Q5250ScreenWidget::handleEraseEOF() {
    if (!m_screenBuffer) return;
    QPoint cursor = m_screenBuffer->cursorPosition();
    int row = cursor.y();
    int col = cursor.x();
    if (m_screenBuffer->isProtected(row, col)) return;

    ScreenBuffer::Field field = m_screenBuffer->getField(row, col);
    if (field.length <= 0) return;

    int fieldStart = field.startRow * m_screenBuffer->cols() + field.startCol;
    int fieldEnd = fieldStart + field.length;
    int curAddr = row * m_screenBuffer->cols() + col;
    for (int addr = curAddr; addr < fieldEnd; ++addr) {
        int r = addr / m_screenBuffer->cols();
        int c = addr % m_screenBuffer->cols();
        m_screenBuffer->writeChar(r, c, 0x00);
    }
    m_screenBuffer->markFieldModified(field.startRow, field.startCol);
    update();
}

void Q5250ScreenWidget::handleEraseField() {
    if (!m_screenBuffer) return;
    QPoint cursor = m_screenBuffer->cursorPosition();
    int row = cursor.y();
    int col = cursor.x();
    if (m_screenBuffer->isProtected(row, col)) return;

    ScreenBuffer::Field field = m_screenBuffer->getField(row, col);
    if (field.length <= 0) return;

    int fieldStart = field.startRow * m_screenBuffer->cols() + field.startCol;
    for (int j = 0; j < field.length; ++j) {
        int r = (fieldStart + j) / m_screenBuffer->cols();
        int c = (fieldStart + j) % m_screenBuffer->cols();
        m_screenBuffer->writeChar(r, c, 0x00);
    }
    m_screenBuffer->markFieldModified(field.startRow, field.startCol);
    m_screenBuffer->setCursorPosition(field.startRow, field.startCol);
    update();
}

void Q5250ScreenWidget::handleDup() {
    if (!m_screenBuffer) return;
    const QPoint cursor = m_screenBuffer->cursorPosition();
    const int row = cursor.y();
    const int col = cursor.x();
    if (m_screenBuffer->isProtected(row, col)) {
        raiseOperatorError(OperatorError::Protected);
        return;
    }
    const ScreenBuffer::Field field = m_screenBuffer->getField(row, col);
    if (field.shiftType == 6) {
        raiseOperatorError(OperatorError::InputOutputField);
        return;
    }
    if ((field.ffw1 & 0x10) == 0) {
        raiseOperatorError(OperatorError::DupDisallowed);
        return;
    }
    if (field.fieldExitReq && cursor == m_pendingFieldExit) {
        raiseOperatorError(OperatorError::FieldExitRequired);
        return;
    }

    const int cols = m_screenBuffer->cols();
    const int begin = row * cols + col;
    const int end = field.startRow * cols + field.startCol + ScreenBuffer::inputLength(field);
    if (begin >= end) {
        raiseOperatorError(OperatorError::SignPosition);
        return;
    }
    for (int address = begin; address < end; ++address)
        m_screenBuffer->writeChar(address / cols, address % cols, 0x1C);
    m_screenBuffer->markFieldModified(field.startRow, field.startCol);

    if (field.fieldExitReq) {
        const int last = end - 1;
        m_screenBuffer->setCursorPosition(last / cols, last % cols);
        m_pendingFieldExit = QPoint(last % cols, last / cols);
    } else {
        rightAdjustField(field.startRow, field.startCol);
        if (field.autoEnter) {
            sendAutoEnter();
        } else {
            const ScreenBuffer::Field nextField = findNextField(row, col);
            if (nextField.length > 0)
                m_screenBuffer->setCursorPosition(nextField.startRow, nextField.startCol);
        }
    }
    update();
}

void Q5250ScreenWidget::handleFieldPlus() {
    if (!m_screenBuffer) return;
    QPoint cursor = m_screenBuffer->cursorPosition();
    int row = cursor.y();
    int col = cursor.x();
    if (m_screenBuffer->isProtected(row, col)) {
        raiseOperatorError(OperatorError::Protected);
        return;
    }

    ScreenBuffer::Field field = m_screenBuffer->getField(row, col);
    if (field.length <= 0) return;

    // Field Plus: clear from cursor to end and right-adjust. A signed
    // numeric field gets a blank (positive) sign in its last position;
    // otherwise a D-zone (negative) last digit goes back to F-zone
    if (!finishFieldInput(field, cursor))
        return;

    if (ScreenBuffer::isSignedNumeric(field)) {
        writeSign(field, 0x40);
    } else {
        int lastAddr = field.startRow * m_screenBuffer->cols() + field.startCol + field.length - 1;
        int lastR = lastAddr / m_screenBuffer->cols();
        int lastC = lastAddr % m_screenBuffer->cols();
        uint8_t lastCh = m_screenBuffer->character(lastR, lastC);
        if (lastCh >= 0xD0 && lastCh <= 0xD9) {
            // Change D-zone to F-zone (negative → positive)
            m_screenBuffer->writeChar(lastR, lastC, lastCh + 0x20);
        }
    }

    m_screenBuffer->markFieldModified(field.startRow, field.startCol);

    // Leaving an auto-enter field this way enters the screen too.
    if (field.autoEnter) {
        sendAutoEnter();
        update();
        return;
    }

    // Advance to next field
    ScreenBuffer::Field nextField = findNextField(row, col);
    if (nextField.length > 0) {
        m_screenBuffer->setCursorPosition(nextField.startRow, nextField.startCol);
    }
    update();
}

void Q5250ScreenWidget::handleFieldMinus() {
    if (!m_screenBuffer) return;
    QPoint cursor = m_screenBuffer->cursorPosition();
    int row = cursor.y();
    int col = cursor.x();
    if (m_screenBuffer->isProtected(row, col)) {
        raiseOperatorError(OperatorError::Protected);
        return;
    }

    ScreenBuffer::Field field = m_screenBuffer->getField(row, col);
    if (field.length <= 0) return;

    // Clear from cursor to end and right-adjust. A signed numeric field
    // gets '-' in its sign position (sent as a D zone on the last digit, see
    // ScreenBuffer::getInboundFieldData); otherwise the last digit's zone
    // becomes D (negative)
    if (!finishFieldInput(field, cursor))
        return;

    if (ScreenBuffer::isSignedNumeric(field)) {
        writeSign(field, 0x60);
    } else {
        int lastAddr = field.startRow * m_screenBuffer->cols() + field.startCol + field.length - 1;
        int lastR = lastAddr / m_screenBuffer->cols();
        int lastC = lastAddr % m_screenBuffer->cols();
        uint8_t lastCh = m_screenBuffer->character(lastR, lastC);
        if (lastCh >= 0xF0 && lastCh <= 0xF9) {
            // Change F-zone to D-zone (positive → negative)
            m_screenBuffer->writeChar(lastR, lastC, lastCh - 0x20);
        } else if (field.shiftType == 3) {
            raiseOperatorError(OperatorError::FieldMinusUnits);
            return;
        }
    }

    m_screenBuffer->markFieldModified(field.startRow, field.startCol);

    // Leaving an auto-enter field this way enters the screen too.
    if (field.autoEnter) {
        sendAutoEnter();
        update();
        return;
    }

    // Advance to next field
    ScreenBuffer::Field nextField = findNextField(row, col);
    if (nextField.length > 0) {
        m_screenBuffer->setCursorPosition(nextField.startRow, nextField.startCol);
    }
    update();
}

void Q5250ScreenWidget::handlePaste() {
    if (!m_screenBuffer) return;
    // Paste is typed input: refused in read-only mode and while the
    // keyboard is locked, like the keys it stands for
    if (!acceptsInput(core::MappedAction::None)) return;

    QString text = QApplication::clipboard()->text();
    if (text.isEmpty()) return;

    // Pasting from outside an input field starts in the next one, rather
    // than losing the characters typing would refuse there
    const QPoint start = m_screenBuffer->cursorPosition();
    if (m_screenBuffer->isProtected(start.y(), start.x())) {
        emit logicalKeyRecorded(core::MappedAction::Tab);
        moveToNextField();
    }

    // Each character goes through the typing path, so field rules,
    // monocase, insert mode and auto-enter apply. Line breaks and tabs
    // move to the next input field.
    for (int i = 0; i < text.size(); ++i) {
        // A character that filled an auto-enter field sent the screen and
        // locked the keyboard: the rest is not for this screen
        if (m_keyboardState == KeyboardState::Locked ||
            m_keyboardState == KeyboardState::ErrorLocked)
            break;
        QChar ch = text[i];
        if (ch == '\r' && i + 1 < text.size() && text[i + 1] == '\n')
            ++i; // \r\n is one line break
        if (ch == '\n' || ch == '\r' || ch == '\t') {
            emit logicalKeyRecorded(core::MappedAction::Tab);
            moveToNextField();
            continue;
        }
        if (!ch.isPrint())
            continue;
        dispatchCharacter(ch, /*recordText=*/true);
    }
    update();
}

bool Q5250ScreenWidget::isValidEditPosition(int row, int col) const {
    if (!m_screenBuffer) {
        return false;
    }
    if (row < 0 || row >= m_screenBuffer->rows() || col < 0 ||
        col >= m_screenBuffer->cols()) {
        return false;
    }
    if (m_screenBuffer->isProtected(row, col)) {
        return false;
    }
    return true;
}

} // namespace ui::widgets
