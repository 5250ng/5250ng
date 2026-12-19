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

#include "tn5250_command_handler.h"
#include "display_attributes.h"
#include "tn5250/start_field.h"
#include "core/codepage.h"
#include "logger/logger.h"
#include "tn5250/protocol_constants.h"
#include "ui/dialogs/pc_command_confirm_dialog.h"
#include <QApplication>
#include <algorithm>
#include <utility>
#include <vector>

namespace ui::rendering {

namespace {

void appendExtendedAttributes(QByteArray &data, uint8_t prefix,
                              const ui::widgets::ExtendedAttributes &extended) {
    const auto append = [&](uint8_t type, uint8_t value) {
        if (value) {
            data.append(static_cast<char>(prefix));
            data.append(static_cast<char>(type));
            data.append(static_cast<char>(value));
        }
    };
    append(kExtendedPrimary, extended.primary);
    append(kExtendedForeground, extended.foreground);
    append(kExtendedIdeographic, extended.ideographic);
}

// A Begin Graphics byte is meaningful only where a 5250 display order may
// begin. IBM i precedes Read Status graphics blocks with SBA/SF orders that
// define the MDT field; an 0xFF after ordinary EBCDIC text is character data.
int findGddmStart(const QByteArray &data) {
    int offset = 0;
    while (offset < data.size()) {
        const uint8_t byte = static_cast<uint8_t>(data[offset]);
        if (byte == 0xFF)
            return offset;

        if (byte == 0x11) { // SBA
            if (offset + 2 >= data.size())
                return -1;
            offset += 3;
            continue;
        }

        if (byte == 0x1D) { // SF
            const auto field = tn5250::protocol::readStartFieldHeader(
                reinterpret_cast<const uint8_t *>(data.constData() + offset), data.size() - offset);
            if (!field)
                return -1;
            offset += static_cast<int>(field->size());
            continue;
        }

        return -1;
    }
    return -1;
}

uint8_t completionAid(Gddm5292Decoder::Completion completion) {
    switch (completion) {
    case Gddm5292Decoder::Completion::SystemReset:
        return 0x38; // Command-8
    case Gddm5292Decoder::Completion::RecoverableError:
        return 0x39; // Command-9
    case Gddm5292Decoder::Completion::FatalError:
        return 0x3A; // Command-10
    case Gddm5292Decoder::Completion::Success:
        return 0x3C; // Command-12
    case Gddm5292Decoder::Completion::None:
        return 0;
    }
    return 0;
}

} // namespace

TN5250CommandHandler::TN5250CommandHandler(QObject *parent)
    : QObject(parent) {}

void TN5250CommandHandler::setDisplayWidget(ui::widgets::Q5250ScreenWidget *widget) {
    QObject::disconnect(m_aidResponseConnection);
    m_displayWidget = widget;
    m_renderer = widget ? std::make_unique<TN5250StreamRenderer>(widget) : nullptr;
    cancelPendingRead();
    if (widget)
        m_aidResponseConnection = connect(widget, &ui::widgets::Q5250ScreenWidget::aidResponseSent,
                                          this, &TN5250CommandHandler::onAidResponseSent);
}

void TN5250CommandHandler::setSendToHostCallback(SendToHostFn fn) {
    m_sendToHost = std::move(fn);
}

void TN5250CommandHandler::setSendGDSCallback(SendGDSFn fn) {
    m_sendGDS = std::move(fn);
}

void TN5250CommandHandler::deferHostAction(std::function<void()> dispatch, qsizetype replyBytes) {
    constexpr qsizetype maxDeferredActions = 4096;
    constexpr qsizetype maxDeferredReplyBytes = 4 * 1024 * 1024;
    if (m_deferredReplyOverflowed)
        return;
    if (m_deferredHostActions.size() >= maxDeferredActions ||
        m_deferredReplyBytes > maxDeferredReplyBytes - replyBytes) {
        m_deferredReplyOverflowed = true;
        m_deferredHostActions.clear();
        m_deferredReplyBytes = 0;
        if (m_decoder)
            m_decoder->abortPausedInput();
        return;
    }
    m_deferredReplyBytes += replyBytes;
    m_deferredHostActions.enqueue({std::move(dispatch), replyBytes});
}

void TN5250CommandHandler::dispatchHostReply(std::function<void()> reply, qsizetype replyBytes) {
    if (!m_pcCommandPending) {
        reply();
        return;
    }
    // A reply from the rest of the same GDS record follows the WAIT's ENTER.
    deferHostAction([this, reply = std::move(reply)] {
        const QPointer<TN5250CommandHandler> self(this);
        const auto generation = m_pcCommandGeneration;
        reply();
        if (self && generation == m_pcCommandGeneration)
            advancePcCommands();
    }, replyBytes);
}

void TN5250CommandHandler::sendToHost(const QByteArray &data) {
    dispatchHostReply([send = m_sendToHost, data] { send(data); }, data.size());
}

void TN5250CommandHandler::sendGds(uint8_t flagsHi, uint8_t opcode, const QByteArray &data) {
    dispatchHostReply([send = m_sendGDS, flagsHi, opcode, data] { send(flagsHi, opcode, data); }, data.size());
}

void TN5250CommandHandler::connectDecoder(tn5250::client::DecoderAdapter *parser) {
    if (!parser) return;
    m_decoder = parser;
    connect(parser, &tn5250::client::DecoderAdapter::parsingStarted, this, [this] {
        if (m_renderer)
            m_renderer->beginRecord();
        if (m_displayWidget)
            m_displayWidget->beginHostScreenUpdate();
    });
    connect(parser, &tn5250::client::DecoderAdapter::recordCompleted, this, [this] {
        // Clear Unit and a write of blank cells may leave the screen unchanged.
        const bool displayCommitted = std::exchange(m_explicitDisplayCommand, false);
        m_writeToDisplayStarted = false;
        if (m_renderer)
            m_renderer->resetRecordWriteAddress();
        if (m_displayWidget)
            m_displayWidget->finishHostScreenRecord();
        if (displayCommitted)
            emit hostDisplayCommitted();
    });
    connect(parser, &tn5250::client::DecoderAdapter::parsingFinished, this, [this] {
        if (m_renderer)
            m_renderer->endRecord();
        if (m_displayWidget)
            m_displayWidget->endHostScreenUpdate(/*captureFinalScreen=*/false);
    });
    connect(parser, &tn5250::client::DecoderAdapter::commandReceived,
            this, &TN5250CommandHandler::handleTN5250Command);
    connect(parser, &tn5250::client::DecoderAdapter::structuredFieldReceived,
            this, &TN5250CommandHandler::handleStructuredField);
    connect(parser, &tn5250::client::DecoderAdapter::rawScreenDataReceived,
            this, &TN5250CommandHandler::handleRawScreenData);
    connect(parser, &tn5250::client::DecoderAdapter::clearScreenRequested,
            this, &TN5250CommandHandler::onClearScreenRequested);
    connect(parser, &tn5250::client::DecoderAdapter::keyboardUnlockRequested,
            this, &TN5250CommandHandler::onKeyboardUnlockRequested);
    connect(parser, &tn5250::client::DecoderAdapter::controlCharactersReceived,
            this, &TN5250CommandHandler::onControlCharactersReceived);
    connect(parser, &tn5250::client::DecoderAdapter::sohReceived,
            this, &TN5250CommandHandler::onSohReceived);
    connect(parser, &tn5250::client::DecoderAdapter::rollRequested,
            this, &TN5250CommandHandler::onRollRequested);
    connect(parser, &tn5250::client::DecoderAdapter::writeErrorCodeRequested,
            this, &TN5250CommandHandler::onWriteErrorCode);
    connect(parser, &tn5250::client::DecoderAdapter::clearScreenAlternateRequested,
            this, &TN5250CommandHandler::onClearScreenAlternateRequested);
    connect(parser, &tn5250::client::DecoderAdapter::clearFormatTableRequested,
            this, &TN5250CommandHandler::onClearFormatTableRequested);
    connect(parser, &tn5250::client::DecoderAdapter::saveScreenRequested,
            this, &TN5250CommandHandler::onSaveScreenRequested);
    connect(parser, &tn5250::client::DecoderAdapter::inviteReceived,
            this, &TN5250CommandHandler::onInviteReceived);
    connect(parser, &tn5250::client::DecoderAdapter::cancelInviteReceived,
            this, &TN5250CommandHandler::onCancelInviteReceived);
    connect(parser, &tn5250::client::DecoderAdapter::messageLightOn,
            this, &TN5250CommandHandler::onMessageLightOn);
    connect(parser, &tn5250::client::DecoderAdapter::messageLightOff,
            this, &TN5250CommandHandler::onMessageLightOff);
    connect(parser, &tn5250::client::DecoderAdapter::readScreenRequested,
            this, &TN5250CommandHandler::onReadScreenRequested);
    connect(parser, &tn5250::client::DecoderAdapter::writeStructuredFieldReceived,
            this, &TN5250CommandHandler::onWriteStructuredFieldReceived);
    connect(parser, &tn5250::client::DecoderAdapter::strpccmdRequested,
            this, &TN5250CommandHandler::onStrpccmdRequested);
}

void TN5250CommandHandler::handleTN5250Command(tn5250::client::TN5250Command cmd,
                                                const QByteArray &data) {
    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        return;
    }

    logger::Logger::instance()->debug(
        QString("CommandHandler: Handling TN5250 command: %1, data size: %2")
            .arg(static_cast<int>(cmd))
            .arg(data.size()));

    switch (cmd) {
    case tn5250::client::TN5250Command::READ_MDT_FIELDS:
    case tn5250::client::TN5250Command::READ_INPUT_FIELDS:
    case tn5250::client::TN5250Command::READ_MDT_FIELDS_ALT:
        if (data.size() == 2) {
            m_pendingReadControls = ReadControls{static_cast<uint8_t>(data[0]), static_cast<uint8_t>(data[1])};
            m_displayWidget->setReadType(static_cast<uint8_t>(cmd));
        }
        break;

    case tn5250::client::TN5250Command::READ_MODIFIED_IMMEDIATE_ALT:
        if (m_sendToHost)
            sendToHost(buildFieldResponse(0x00, true, ui::widgets::ScreenBuffer::InboundFieldFormat::ModifiedAlternate));
        break;

    case tn5250::client::TN5250Command::ERASE_WRITE:
    case tn5250::client::TN5250Command::ERASE_WRITE_ALTERNATE:
        logger::Logger::instance()->debug("CommandHandler: ERASE_WRITE variant (not used in data path)");
        break;

    case tn5250::client::TN5250Command::READ_MODIFY:
    case tn5250::client::TN5250Command::READ_MODIFY_WRITE:
        logger::Logger::instance()->debug("CommandHandler: READ_MODIFY command (not yet implemented)");
        break;

    case tn5250::client::TN5250Command::READ_IMMEDIATE:
        if (m_sendToHost) {
            QByteArray response = buildFieldResponse(0x00, false);
            if (m_displayWidget && m_displayWidget->screenBuffer())
                response.append(m_displayWidget->screenBuffer()->getOrderedInputData());
            sendToHost(response);
        }
        logger::Logger::instance()->debug("CommandHandler: READ_IMMEDIATE - sent immediate response");
        break;

    case tn5250::client::TN5250Command::WRITE_STRUCTURED_FIELD:
        logger::Logger::instance()->debug("CommandHandler: WRITE_STRUCTURED_FIELD (handled by structuredFieldReceived)");
        break;

    default:
        logger::Logger::instance()->warning(
            QString("CommandHandler: Unknown TN5250 command: %1")
                .arg(static_cast<int>(cmd)));
        break;
    }
}

void TN5250CommandHandler::handleStructuredField(tn5250::client::StructuredFieldType type,
                                                  const QByteArray &data) {
    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        return;
    }

    logger::Logger::instance()->debug(
        QString("CommandHandler: Handling structured field type: %1, data size: %2")
            .arg(static_cast<int>(type))
            .arg(data.size()));

    switch (type) {
    case tn5250::client::StructuredFieldType::OUTBOUND_5250_DS:
        if (data.size() >= 3 && m_renderer) {
            m_renderer->render(data.mid(3));
        }
        break;

    case tn5250::client::StructuredFieldType::SCS:
        logger::Logger::instance()->debug("CommandHandler: SCS structured field (not yet implemented)");
        break;

    default:
        logger::Logger::instance()->debug(
            QString("CommandHandler: Unhandled structured field type: %1")
                .arg(static_cast<int>(type)));
        break;
    }
}

void TN5250CommandHandler::handleRawScreenData(const QByteArray &data) {
    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        return;
    }

    bool cursorOverride = false;
    if (!data.isEmpty()) {
        if (m_writeToDisplayStarted)
            m_explicitDisplayCommand = true;
        m_displayWidget->hideOperatorErrorLine();
        // The application log is available over MCP. Display bytes can
        // contain values marked as non-display by the host.
        logger::Logger::instance()->debug(
            QString("CommandHandler: Handling raw screen data - %1 bytes")
                .arg(data.size()));

        QByteArray graphicsData = data;
        if (!m_gddmDecoder.recognizes(data)) {
            const int beginGraphics = findGddmStart(data);
            if (beginGraphics > 0) {
                if (m_renderer)
                    cursorOverride = m_renderer->render(data.left(beginGraphics));
                graphicsData = data.mid(beginGraphics);
            }
        }

        const Gddm5292Decoder::Result graphics = m_gddmDecoder.process(graphicsData);
        if (graphics.handled) {
            m_displayWidget->setGddmGraphicsMode(m_gddmDecoder.graphicsMode());
            m_displayWidget->setGddmGraphicsPlane(m_gddmDecoder.graphicsPlane(),
                                                  m_gddmDecoder.displayEnabled());
            bool includeModifiedFields = false;
            auto *screen = m_displayWidget->screenBuffer();
            const int cells = screen->rows() * screen->cols();
            for (const auto &statusWrite : graphics.statusWrites) {
                for (int index = 0; index < statusWrite.data.size(); ++index) {
                    const int address = (statusWrite.offset + index) % cells;
                    screen->writeChar(address / screen->cols(), address % screen->cols(),
                                      static_cast<uint8_t>(statusWrite.data[index]));
                    screen->markFieldModified(address / screen->cols(),
                                              address % screen->cols());
                }
                includeModifiedFields = true;
            }
            if (graphics.error) {
                logger::Logger::instance()->error(
                    QString("CommandHandler: 5292 graphics error: %1")
                        .arg(graphics.errorMessage));
            }
            const uint8_t aid = completionAid(graphics.completion);
            if (aid != 0 && m_sendToHost)
                sendToHost(buildFieldResponse(aid, includeModifiedFields));
            if (graphics.screenCopyRequested) {
                // Order C1. The device would print the composite of both
                // planes; 5250ng reports it instead. Deliberately no file is
                // written here, because that would hand a remote host a
                // file-write primitive on the user's machine.
                // Q5250ScreenWidget::exportCompositeScreen() is the
                // user-invoked equivalent.
                logger::Logger::instance()->info(
                    QString("CommandHandler: 5292 Screen Copy requested by host "
                            "(block %1); no file written, emitting request")
                        .arg(m_gddmDecoder.blockCount()));
                emit screenCopyRequested();
            }
            if (!graphics.warning.isEmpty()) {
                logger::Logger::instance()->warning(
                    QString("CommandHandler: 5292 graphics block %1: %2")
                        .arg(m_gddmDecoder.blockCount()).arg(graphics.warning));
            }
            // Report the decoder's result without recording the graphics content.
            logger::Logger::instance()->debug(
                QString("CommandHandler: 5292 block=%1 bytes=%2 mode=%3 display=%4 "
                        "lastOrder=0x%5 aid=0x%6%7")
                    .arg(m_gddmDecoder.blockCount())
                    .arg(data.size())
                    .arg(m_gddmDecoder.graphicsMode())
                    .arg(m_gddmDecoder.displayEnabled())
                    .arg(m_gddmDecoder.lastOrder(), 2, 16, QChar('0'))
                    .arg(aid, 2, 16, QChar('0'))
                    .arg(graphics.pacingSuppressed ? " suppressed=1" : ""));
        } else if (m_renderer) {
            cursorOverride = m_renderer->render(data);
        }
    }

    // Process deferred CC2 now that display data has been rendered
    // (or immediately if WTD had no display orders — the CC2 unlock
    //  must still fire to avoid leaving the keyboard permanently locked)
    if (m_pendingCC2) {
        processDeferredCC2(m_pendingCC2, cursorOverride);
        m_pendingCC2 = 0;
    }
    m_errorCodeAfterCC2 = false;
    m_errorCodeSetCursor = false;

    m_displayWidget->showOperatorErrorLine();
}

void TN5250CommandHandler::onClearScreenRequested() {
    m_explicitDisplayCommand = true;
    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        return;
    }
    if (m_renderer)
        m_renderer->resetRecordWriteAddress();
    cancelPendingRead();
    // Clear Unit starts a new presentation space.  An Insert Cursor address
    // from the previous screen must not be reused when the new screen omits
    // an IC order (QSH does this); cursor selection then falls back to the
    // first eligible input field.
    m_displayWidget->clearICAddress();
    // The format table, and with it the SOH command key mask, is cleared
    m_displayWidget->setCmdKeyMask(0, 0, 0);
    // Clear Unit (0x40) also selects the 24x80 format (tn5250j
    // CMD_CLEAR_UNIT semantics): the host uses it to leave 132-column
    // mode, so the buffer geometry must follow or the session stays
    // stuck at 27x132 (issue #213).  setScreenSize() clears the buffer.
    const QSize size = m_replayGeometryOverride.isValid() ? m_replayGeometryOverride : QSize(80, 24);
    m_displayWidget->setScreenSize(size.height(), size.width());
    m_displayWidget->screenBuffer()->notifyCursor();
    m_displayWidget->setCursorBlinkRate(0);
}

void TN5250CommandHandler::onKeyboardUnlockRequested() {
    logger::Logger::instance()->debug("CommandHandler: Keyboard unlock requested by host");
    if (!m_replayMode && m_displayWidget && m_displayWidget->isVisible()) {
        m_displayWidget->setFocus();
    }
}

void TN5250CommandHandler::onControlCharactersReceived(uint8_t cc1, uint8_t cc2) {
    m_writeToDisplayStarted = true;
    applyCC1(cc1);
    m_pendingCC2 = cc2;
}

void TN5250CommandHandler::applyCC1(uint8_t cc1) {
    if (!m_displayWidget || !m_displayWidget->screenBuffer())
        return;

    auto *screen = m_displayWidget->screenBuffer();
    const uint8_t cc1Hi = cc1 & 0xE0;
    LOG_DEBUG(QString("CommandHandler: CC1=0x%1").arg(cc1, 2, 16, QChar('0')));

    // CC1 top 3 bits determine lock + MDT/field operations
    // All values except 0x00 lock the keyboard
    bool lockKbd = (cc1Hi != 0x00);
    bool resetNonBypassMdt = false;
    bool resetAllMdt = false;
    bool nullNonBypass = false;
    const bool nullModifiedOnly = cc1Hi == 0x80 || cc1Hi == 0xC0;

    switch (cc1Hi) {
    case 0x00: // No lock, no MDT operations
        break;
    case 0x20: // Lock only
        break;
    case 0x40: // Lock + reset non-bypass MDT
        resetNonBypassMdt = true;
        break;
    case 0x60: // Lock + reset all MDT
        resetAllMdt = true;
        break;
    case 0x80: // Lock + null non-bypass MDT fields
        nullNonBypass = true;
        break;
    case 0xA0: // Lock + reset non-bypass MDT + null non-bypass fields
        resetNonBypassMdt = true;
        nullNonBypass = true;
        break;
    case 0xC0: // Lock + reset non-bypass MDT + null non-bypass MDT fields
        resetNonBypassMdt = true;
        nullNonBypass = true;
        break;
    case 0xE0: // Lock + reset all MDT + null non-bypass fields
        resetAllMdt = true;
        nullNonBypass = true;
        break;
    default:
        break;
    }

    if (nullNonBypass) {
        m_displayWidget->hideOperatorErrorLine();
        for (const auto &field : screen->fields()) {
            if (!field.protected_field && !field.bypass && (!nullModifiedOnly || field.modified)) {
                int addr = field.startRow * screen->cols() + field.startCol;
                for (int j = 0; j < field.length; ++j) {
                    int r = (addr + j) / screen->cols();
                    int c = (addr + j) % screen->cols();
                    screen->writeChar(r, c, 0x00);
                }
            }
        }
    }

    if (resetAllMdt || resetNonBypassMdt)
        screen->resetAllMDTFlags(resetAllMdt);

    if (lockKbd) {
        m_displayWidget->setKeyboardState(ui::widgets::KeyboardState::Locked);
    }
}

void TN5250CommandHandler::processDeferredCC2(uint8_t cc2, bool cursorOverride) {
    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        return;
    }
    // CC2 bit masks per SA21-9247 / lib5250 reference:
    //   0x01=msgOn  0x02=msgOff  0x04=alarm  0x08=unlockKbd
    //   0x10=blinkOn  0x20=blinkOff  0x40=IC_unlock
    LOG_DEBUG(QString("CommandHandler: processDeferredCC2: 0x%1"
        " [msgOn=%2 msgOff=%3 alarm=%4 unlockKbd=%5 blinkOn=%6 blinkOff=%7 icUlock=%8]")
        .arg(cc2, 2, 16, QChar('0'))
        .arg((cc2 & 0x01) ? "Y" : "N")
        .arg((cc2 & 0x02) ? "Y" : "N")
        .arg((cc2 & 0x04) ? "Y" : "N")
        .arg((cc2 & 0x08) ? "Y" : "N")
        .arg((cc2 & 0x10) ? "Y" : "N")
        .arg((cc2 & 0x20) ? "Y" : "N")
        .arg((cc2 & 0x40) ? "Y" : "N"));
    auto *screen = m_displayWidget->screenBuffer();

    // 0x01: Message waiting indicator ON
    if (cc2 & 0x01) {
        m_displayWidget->setMessageWaiting(true);
    }
    // 0x02: Message waiting indicator OFF (only if msgOn not also set)
    if ((cc2 & 0x02) && !(cc2 & 0x01)) {
        m_displayWidget->setMessageWaiting(false);
    }
    // 0x04: Sound alarm (beep)
    if (cc2 & 0x04) {
        QApplication::beep();
    }
    // 0x08: Unlock keyboard
    if (cc2 & 0x08) {
        // The unlock takes effect at the end of its WTD (lib5250 applies
        // CC2 there), so a Write Error Code later in the same record leaves
        // the keyboard error-locked. Only the cursor placement still
        // applies, unless the error data placed the cursor itself.
        const bool errorLocksAfter = m_errorCodeAfterCC2;
        if (!errorLocksAfter) {
            // Restore cursor visibility after host processing
            screen->setCursorVisible(true);
            m_displayWidget->setKeyboardState(ui::widgets::KeyboardState::Unlocked);
        }
        int icRow = m_displayWidget->icRow();
        int icCol = m_displayWidget->icCol();
        // An MC takes precedence over CC2 cursor placement for this write.
        if (!cursorOverride && !(cc2 & 0x40) && !(errorLocksAfter && m_errorCodeSetCursor)) {
            bool cursorPlaced = false;
            if (m_displayWidget->hasICAddress()) {
                screen->setCursorPosition(icRow, icCol);
                auto field = screen->getField(icRow, icCol);
                cursorPlaced = field.length > 0 && !field.protected_field && !field.bypass;
            }
            if (!cursorPlaced) {
                const auto &fields = screen->fields();
                for (const auto &f : fields) {
                    if (f.length > 0 && !f.protected_field && !f.bypass) {
                        screen->setCursorPosition(f.startRow, f.startCol);
                        break;
                    }
                }
            }
        }
        if (!m_replayMode && m_displayWidget->isVisible())
            m_displayWidget->setFocus();
    }
    // 0x10: Turn on cursor blink (cursor visible and blinking)
    if (cc2 & 0x10) {
        m_displayWidget->setCursorBlinkRate(250);
    }
    // 0x20: Turn off cursor blink (cursor visible but fixed/non-blinking)
    if (cc2 & 0x20) {
        m_displayWidget->setCursorBlinkRate(0);
    }
}

void TN5250CommandHandler::onSohReceived(uint8_t errorRow, uint8_t ckm1,
                                          uint8_t ckm2, uint8_t ckm3) {
    if (!m_displayWidget) {
        return;
    }
    // SOH starts a new format table and drops the pending IC address, as in
    // lib5250 (tn5250_session_start_of_header) and tn5250j (clearTable). A
    // host window's WTD starts with SOH and often has no IC order, so the
    // fields and IC of the screen under the window must not survive it. The
    // decoder reports SOH before the WTD's display data is rendered, so the
    // fields that follow it are defined after this clear.
    if (m_displayWidget->screenBuffer()) {
        m_displayWidget->screenBuffer()->clearFields();
    }
    m_displayWidget->clearICAddress();
    if (errorRow > 0) {
        // The SOH error row is a raw host byte; everything that later indexes
        // the screen with errorLineRow() (Write Error Code save/clear, error
        // reset restore) goes through ScreenBuffer::cell(), which has no
        // release-mode bounds check. Clamp to the last screen row.
        int row = errorRow - 1;
        if (m_displayWidget->screenBuffer()
            && row >= m_displayWidget->screenBuffer()->rows()) {
            row = m_displayWidget->screenBuffer()->rows() - 1;
        }
        m_displayWidget->setErrorLineRow(row);
    }
    m_displayWidget->setCmdKeyMask(ckm1, ckm2, ckm3);
    logger::Logger::instance()->debug(
        QString("CommandHandler: SOH received - errorRow=%1 cmdKeyMask=%2,%3,%4")
            .arg(errorRow).arg(ckm1, 2, 16, QChar('0'))
            .arg(ckm2, 2, 16, QChar('0')).arg(ckm3, 2, 16, QChar('0')));
}

void TN5250CommandHandler::onRollRequested(uint8_t topRow, uint8_t botRow,
                                            uint8_t lines, bool up) {
    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        return;
    }
    m_displayWidget->hideOperatorErrorLine();
    auto *screen = m_displayWidget->screenBuffer();
    const auto &cells = screen->cells();
    const bool hasExtendedAttributes = std::any_of(cells.cbegin(), cells.cend(), [](const auto &cell) {
        return cell.extended.primary || cell.extended.foreground;
    });
    screen->scrollRegion(topRow, botRow, lines, up);
    if (m_renderer && hasExtendedAttributes)
        m_renderer->resolveDisplayAttributes();
    m_displayWidget->showOperatorErrorLine();
    logger::Logger::instance()->debug(
        QString("CommandHandler: Roll %1 rows=%2-%3 lines=%4")
            .arg(up ? "up" : "down").arg(topRow).arg(botRow).arg(lines));
}

void TN5250CommandHandler::onWriteErrorCode(const QByteArray &errorData) {
    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        return;
    }
    auto *screen = m_displayWidget->screenBuffer();
    int errRow = m_displayWidget->errorLineRow();
    if (errRow < 0 || errRow >= screen->rows()) errRow = screen->rows() - 1;

    m_displayWidget->saveErrorLine();

    for (int c = 0; c < screen->cols(); ++c) {
        screen->writeChar(errRow, c, 0x40);
    }

    int col = 0;
    bool cursorSet = false;
    ui::widgets::CellAttributes errAttr;
    errAttr.color = 12;
    for (int i = 0; i < errorData.size();) {
        uint8_t byte = static_cast<uint8_t>(errorData[i]);
        if (byte == 0x13 && i + 2 < errorData.size()) {
            int icRow = static_cast<uint8_t>(errorData[i + 1]) - 1;
            int icCol = static_cast<uint8_t>(errorData[i + 2]) - 1;
            if (icRow >= 0 && icRow < screen->rows() && icCol >= 0 && icCol < screen->cols()) {
                screen->setCursorPosition(icRow, icCol);
                cursorSet = true;
            }
            i += 3;
            continue;
        }
        if (byte >= 0x40 && col < screen->cols()) {
            screen->writeChar(errRow, col, byte, errAttr);
            col++;
        } else if (byte >= 0x20 && byte <= 0x3F) {
            screen->writeChar(errRow, col, 0x40, errAttr);
            col++;
        }
        i++;
    }

    m_displayWidget->setKeyboardState(ui::widgets::KeyboardState::ErrorLocked);
    // The error state shows a blinking cursor where the operator resumes
    // (lib5250 and tn5250j keep it visible); entering ErrorLocked hides it
    screen->setCursorVisible(true);
    m_displayWidget->setCursorBlinkRate(250);
    // An earlier WTD's CC2 is applied only at the end of the record
    if (m_pendingCC2) {
        m_errorCodeAfterCC2 = true;
        m_errorCodeSetCursor = m_errorCodeSetCursor || cursorSet;
    }
    logger::Logger::instance()->debug("CommandHandler: Write Error Code received");
}

void TN5250CommandHandler::onSaveScreenRequested() {
    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        return;
    }
    if (!m_sendGDS) {
        logger::Logger::instance()->warning(
            "CommandHandler: Save Screen requested but no sendGDS callback set - keyboard will stay locked");
        return;
    }
    // Per RFC 2877 / IBM 5250: the host's Save Screen operation requires the
    // client to send back a data stream that, when replayed by the host as a
    // Restore Screen payload, reproduces the current screen. Without this
    // response the host never unlocks the keyboard.
    QByteArray payload = buildSaveScreenResponse();
    sendGds(0x00, tn5250::protocol::GDS_OPCODE_SAVE_SCREEN, payload);
    LOG_DEBUG(QString("CommandHandler: Save Screen response sent (%1 bytes)").arg(payload.size()));
}

QByteArray TN5250CommandHandler::buildSaveScreenResponse() {
    QByteArray out;
    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        return out;
    }
    using namespace tn5250::protocol;
    auto *screen = m_displayWidget->screenBuffer();
    const int rows = screen->rows();
    const int cols = screen->cols();

    // 1) Clear Unit (or Clear Unit Alternate for 27x132 mode).
    out.append(static_cast<char>(ESC));
    out.append(static_cast<char>((rows == 27 && cols == 132) ? CC_CLEAR_UNIT_ALTERNATE
                                                             : CC_CLEAR_UNIT));

    // 2) Clear format table — SF orders below will rebuild it.
    out.append(static_cast<char>(ESC));
    out.append(static_cast<char>(CC_CLEAR_FORMAT_TABLE));

    // 3) Write To Display. CC1=0, CC2=0x08 unlocks the keyboard when the
    //    host later replays this stream via Restore Screen.
    out.append(static_cast<char>(ESC));
    out.append(static_cast<char>(CC_WRITE_TO_DISPLAY));
    out.append(static_cast<char>(0x00));  // CC1
    out.append(static_cast<char>(0x08));  // CC2: unlock keyboard

    // 3a) SOH with the current error row and command key mask, as lib5250
    //     saves its header data, so Restore Screen brings back the keys the
    //     host marked as command attention keys (Clear Unit above resets it)
    const uint8_t *mask = m_displayWidget->cmdKeyMask();
    const int errorRow = m_displayWidget->errorLineRow();
    if (mask[0] || mask[1] || mask[2] || errorRow >= 0) {
        out.append(static_cast<char>(SOH));
        out.append(static_cast<char>(0x07));  // length of the header data
        out.append(static_cast<char>(0x00));  // flags
        out.append(static_cast<char>(0x00));  // reserved
        out.append(static_cast<char>(0x00));  // resequence
        out.append(static_cast<char>(errorRow >= 0 ? errorRow + 1 : 0));
        out.append(static_cast<char>(mask[0]));
        out.append(static_cast<char>(mask[1]));
        out.append(static_cast<char>(mask[2]));
    }

    // 4) Index fields by their attribute position.
    QVector<const ui::widgets::ScreenBuffer::Field *> fieldAt(rows * cols, nullptr);
    QVector<bool> redact(rows * cols, false);
    const ui::widgets::ScreenBuffer::Field *originField = nullptr;
    for (const auto &field : screen->logicalFields()) {
        const int start = field.startRow * cols + field.startCol;
        if (!screen->fieldIsActive(field)) {
            // Save Screen flattens GUI layers. An occluded field will no
            // longer have its original concealment attribute on Restore.
            for (int address = start; address < start + field.length && address < rows * cols; ++address) {
                const int row = address / cols;
                const int col = address % cols;
                if (screen->guiConstructAt(row, col) == field.guiConstructId)
                    redact[address] = screen->attributes(row, col).nonDisplay;
            }
            continue;
        }
        if (start == 0)
            originField = &field;
        else
            fieldAt[start - 1] = &field;
    }

    const auto appendField = [&](const ui::widgets::ScreenBuffer::Field &field, uint8_t marker) {
        out.append(static_cast<char>(ORDER_SF));
        if (field.hasFormatWord) {
            const uint8_t ffw1 = (field.ffw1 & ~0x08) | (field.modified ? 0x08 : 0);
            out.append(static_cast<char>(ffw1));
            out.append(static_cast<char>(field.ffw2));
            out.append(field.controlWords);
        }
        out.append(static_cast<char>(marker ? marker : 0x20));
        out.append(static_cast<char>((field.length >> 8) & 0xFF));
        out.append(static_cast<char>(field.length & 0xFF));
    };
    if (originField) {
        out.append(static_cast<char>(ORDER_SBA));
        out.append(static_cast<char>(1));
        out.append(static_cast<char>(0));
        appendField(*originField, 0x20);
    }

    // 5) Emit fields, positional attributes, and data in screen order so
    // Restore Screen applies each attribute before writing the cells after it.
    for (int r = 0; r < rows; ++r) {
        out.append(static_cast<char>(ORDER_SBA));
        out.append(static_cast<char>(r + 1));
        out.append(static_cast<char>(1));
        for (int c = 0; c < cols; ++c) {
            const auto &cell = screen->cell(r, c);
            appendExtendedAttributes(out, ORDER_WEA, cell.extended);
            const uint8_t marker = cell.attributes.markerByte;
            if (const auto *field = fieldAt[r * cols + c]) {
                appendField(*field, marker);
            } else if (marker) {
                out.append(static_cast<char>(marker));
            } else {
                // Null is valid display data; other control-range bytes would be orders.
                const bool blank = redact[r * cols + c] || (cell.character && cell.character < 0x40);
                out.append(static_cast<char>(blank ? 0x40 : cell.character));
            }
        }
    }

    // 6) Insert Cursor at the current cursor position.
    QPoint cur = screen->cursorPosition();
    int curRow = qBound(0, cur.y(), rows - 1);
    int curCol = qBound(0, cur.x(), cols - 1);
    out.append(static_cast<char>(ORDER_IC));
    out.append(static_cast<char>(curRow + 1));
    out.append(static_cast<char>(curCol + 1));

    // Restore starts with Clear Unit. Reinstall the read and its controls
    // after the saved Write to Display has restored the presentation space.
    if (m_pendingReadControls) {
        out.append(static_cast<char>(ESC));
        out.append(static_cast<char>(m_displayWidget->readType()));
        out.append(static_cast<char>(m_pendingReadControls->cc1));
        out.append(static_cast<char>(m_pendingReadControls->cc2));
    }

    return out;
}

void TN5250CommandHandler::onClearScreenAlternateRequested() {
    m_explicitDisplayCommand = true;
    if (!m_displayWidget) {
        return;
    }
    if (m_renderer)
        m_renderer->resetRecordWriteAddress();
    cancelPendingRead();
    m_displayWidget->clearICAddress();
    m_displayWidget->setCmdKeyMask(0, 0, 0);
    const QSize size = m_replayGeometryOverride.isValid() ? m_replayGeometryOverride : QSize(132, 27);
    m_displayWidget->setScreenSize(size.height(), size.width());
    if (m_displayWidget->screenBuffer()) {
        m_displayWidget->screenBuffer()->clear();
    }
    m_displayWidget->setCursorBlinkRate(0);
    logger::Logger::instance()->debug("CommandHandler: Clear Unit Alternate (27x132)");
}

void TN5250CommandHandler::onClearFormatTableRequested() {
    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        return;
    }
    m_displayWidget->screenBuffer()->clearFields();
    m_displayWidget->setCmdKeyMask(0, 0, 0);
    m_displayWidget->setCursorBlinkRate(0);
    logger::Logger::instance()->debug("CommandHandler: Format table cleared");
}

QByteArray TN5250CommandHandler::buildFieldResponse(uint8_t aidByte,
                                                    bool includeModifiedFields,
                                                    ui::widgets::ScreenBuffer::InboundFieldFormat format) {
    QByteArray response;

    if (!m_displayWidget || !m_displayWidget->screenBuffer()) {
        response.append(static_cast<char>(0));
        response.append(static_cast<char>(0));
        response.append(static_cast<char>(aidByte));
        return response;
    }

    auto *screen = m_displayWidget->screenBuffer();
    QPoint cursor = screen->cursorPosition();
    // 5250 response format: row (1-based), col (1-based), AID byte
    response.append(static_cast<char>(cursor.y() + 1));
    response.append(static_cast<char>(cursor.x() + 1));
    response.append(static_cast<char>(aidByte));

    // SBA address points to the field data start position
    QVector<ui::widgets::ScreenBuffer::Field> modFields;
    if (includeModifiedFields)
        modFields = screen->getModifiedFields();
    LOG_DEBUG(QString("CommandHandler: buildFieldResponse: aid=0x%1 cursor=(%2,%3) modifiedFields=%4")
        .arg(aidByte, 2, 16, QChar('0')).arg(cursor.y() + 1).arg(cursor.x() + 1)
        .arg(modFields.size()));
    for (const auto &field : modFields) {
        response.append(static_cast<char>(0x11));
        response.append(static_cast<char>(field.startRow + 1));
        response.append(static_cast<char>(field.startCol + 1));
        response.append(screen->getInboundFieldData(field, format));
    }

    return response;
}

void TN5250CommandHandler::onInviteReceived() {
    if (!m_displayWidget) return;
    // Invite unlocks the keyboard for user input
    m_displayWidget->setKeyboardState(ui::widgets::KeyboardState::Unlocked);
    m_displayWidget->setCursorBlinkRate(250);
    if (!m_replayMode && m_displayWidget->isVisible())
        m_displayWidget->setFocus();
    LOG_DEBUG("CommandHandler: Invite received - keyboard unlocked");
}

void TN5250CommandHandler::setReplayMode(const QSize &geometryOverride) {
    m_replayMode = true;
    m_replayGeometryOverride = geometryOverride;
    m_pcCommandPolicy = session::PcCommandPolicy::Deny;
}

void TN5250CommandHandler::resetStreamState() {
    m_explicitDisplayCommand = false;
    m_writeToDisplayStarted = false;
    cancelPcCommand();
    m_gddmDecoder = Gddm5292Decoder();
    if (m_displayWidget)
        m_displayWidget->setGddmGraphicsMode(false);
    m_pendingCC2 = 0;
    m_errorCodeAfterCC2 = false;
    m_errorCodeSetCursor = false;
    cancelPendingRead();
}

void TN5250CommandHandler::cancelPendingRead() {
    m_pendingReadControls.reset();
    if (m_displayWidget)
        m_displayWidget->setReadType(tn5250::protocol::CC_READ_MDT_FIELDS);
}

void TN5250CommandHandler::onAidResponseSent() {
    const auto controls = m_pendingReadControls;
    if (!controls)
        return;

    cancelPendingRead();
    applyCC1(controls->cc1);
    if (controls->cc2)
        processDeferredCC2(controls->cc2);
}

void TN5250CommandHandler::onCancelInviteReceived() {
    if (!m_displayWidget) return;
    // Lock keyboard and echo Cancel Invite back to host
    m_displayWidget->setKeyboardState(ui::widgets::KeyboardState::Locked);
    if (m_sendGDS) {
        sendGds(0x00, tn5250::protocol::GDS_OPCODE_CANCEL_INVITE, QByteArray());
    }
    LOG_DEBUG("CommandHandler: Cancel Invite received - keyboard locked, echoed back");
}

void TN5250CommandHandler::onMessageLightOn() {
    if (!m_displayWidget) return;
    m_displayWidget->setMessageWaiting(true);
    LOG_DEBUG("CommandHandler: Message light ON");
}

void TN5250CommandHandler::onMessageLightOff() {
    if (!m_displayWidget) return;
    m_displayWidget->setMessageWaiting(false);
    LOG_DEBUG("CommandHandler: Message light OFF");
}

void TN5250CommandHandler::sendNegResponse(uint8_t category, uint8_t modifier,
                                            uint8_t uByte1, uint8_t uByte2) {
    if (!m_sendGDS) return;
    QByteArray payload;
    payload.append(static_cast<char>(category));
    payload.append(static_cast<char>(modifier));
    payload.append(static_cast<char>(uByte1));
    payload.append(static_cast<char>(uByte2));
    sendGds(tn5250::protocol::GDS_FLAG_ERR, 0x00, payload);
    LOG_DEBUG(QString("CommandHandler: Sent negative response: cat=0x%1 mod=0x%2")
        .arg(category, 2, 16, QChar('0')).arg(modifier, 2, 16, QChar('0')));
}

void TN5250CommandHandler::onReadScreenRequested(bool includeExtendedAttributes) {
    if (!m_sendToHost) return;
    const QByteArray response = includeExtendedAttributes ? buildReadScreenWithExtendedAttributesResponse()
                                                          : buildReadScreenResponse(false);
    sendToHost(response);
    LOG_DEBUG(QString("CommandHandler: Read Screen response sent (%1 bytes, extended attrs=%2)")
        .arg(response.size()).arg(includeExtendedAttributes));
}

QByteArray TN5250CommandHandler::buildReadScreenResponse(bool includeAttributes) {
    QByteArray response;
    if (!m_displayWidget || !m_displayWidget->screenBuffer()) return response;

    auto *screen = m_displayWidget->screenBuffer();
    int rows = screen->rows();
    int cols = screen->cols();

    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            const auto &cell = screen->cell(r, c);
            if (cell.attributes.markerByte) {
                response.append(static_cast<char>(includeAttributes ? cell.attributes.markerByte : 0x40));
            } else {
                uint8_t ch = cell.character;
                if (ch == 0x00) ch = 0x40; // Null → space
                response.append(static_cast<char>(ch));
            }
        }
    }
    return response;
}

QByteArray TN5250CommandHandler::buildReadScreenWithExtendedAttributesResponse() {
    if (!m_displayWidget || !m_displayWidget->screenBuffer())
        return {};

    const auto *screen = m_displayWidget->screenBuffer();
    QByteArray response;
    for (int row = 0; row < screen->rows(); ++row) {
        QByteArray line;
        qsizetype sizeWithoutTrailingNulls = 0;
        for (int col = 0; col < screen->cols(); ++col) {
            const auto &cell = screen->cell(row, col);
            const uint8_t byte = cell.attributes.markerByte ? cell.attributes.markerByte : cell.character;
            const auto before = line.size();
            appendExtendedAttributes(line, 0x10, cell.extended);
            const bool hasAttributes = line.size() != before;
            line.append(static_cast<char>(byte));
            if (byte || hasAttributes)
                sizeWithoutTrailingNulls = line.size();
        }
        line.truncate(sizeWithoutTrailingNulls);
        response.append(line);
        response.append(static_cast<char>(0xFF)); // End of row
    }
    return response;
}

void TN5250CommandHandler::onWriteStructuredFieldReceived(const QByteArray &data) {
    // Check for Query (5250) - class 0xD9, type 0x70
    if (data.size() >= 4) {
        uint8_t clazz = static_cast<uint8_t>(data[2]);
        uint8_t type = static_cast<uint8_t>(data[3]);
        if (clazz == 0xD9 && type == 0x70) {
            LOG_DEBUG("CommandHandler: Query (0xD9/0x70) received, sending query response");
            if (m_sendGDS) {
                // Query response uses GDS opcode 0x00 (NOP), not PUT_GET.
                // Payload = cursor(0,0) + WSF AID (0x88) + structured field data.
                sendGds(0x00, 0x00, buildQueryResponse());
            }
            return;
        }
    }
    LOG_DEBUG(QString("CommandHandler: Unhandled Write Structured Field (%1 bytes)")
        .arg(data.size()));
}

void TN5250CommandHandler::onStrpccmdRequested(bool noWait, const QByteArray &commandBytes) {
    if (m_pcCommandPending) {
        deferHostAction([this, noWait, commandBytes] {
            runPcCommand(noWait, commandBytes);
        });
        return;
    }
    m_pcCommandPending = true;
    runPcCommand(noWait, commandBytes);
}

void TN5250CommandHandler::cancelPcCommand() {
    ++m_pcCommandGeneration;
    m_pcCommandPending = false;
    m_deferredHostActions.clear();
    m_deferredReplyBytes = 0;
    m_deferredReplyOverflowed = false;
    if (m_commandRunner)
        m_commandRunner->cancelWait();
    if (m_decoder)
        m_decoder->discardPausedInput();
    if (m_displayWidget)
        m_displayWidget->setHostInputPaused(false);
}

void TN5250CommandHandler::advancePcCommands() {
    if (m_deferredHostActions.isEmpty()) {
        m_pcCommandPending = false;
        if (m_displayWidget)
            m_displayWidget->setHostInputPaused(false);
        if (m_decoder)
            m_decoder->resumeInput();
        return;
    }
    QMetaObject::invokeMethod(this, [this, generation = m_pcCommandGeneration] {
        if (generation == m_pcCommandGeneration && !m_deferredHostActions.isEmpty() &&
            (!m_decoder || !m_decoder->inputOverflowed())) {
            const auto next = m_deferredHostActions.dequeue();
            m_deferredReplyBytes -= next.replyBytes;
            next.dispatch();
        }
    }, Qt::QueuedConnection);
}

void TN5250CommandHandler::runPcCommand(bool noWait, const QByteArray &commandBytes) {
    // ENTER lets the host CL program continue even if the command is refused.
    const auto sendEnterAndReturn = [self = QPointer<TN5250CommandHandler>(this),
                                     generation = m_pcCommandGeneration](const QByteArray &reply = {}) {
        if (!self || generation != self->m_pcCommandGeneration || self->m_deferredReplyOverflowed ||
            (self->m_decoder && self->m_decoder->inputOverflowed()))
            return;
        if (self->m_sendToHost)
            self->m_sendToHost(reply.isEmpty() ? self->buildFieldResponse(0xF1) : reply);
        if (self && generation == self->m_pcCommandGeneration)
            self->advancePcCommands();
    };

    // Apply the session's configured codepage to the raw EBCDIC bytes the
    // decoder pulled off the wire. Map control characters and undefined
    // codepage entries to a space so they do not break tokenisation
    // downstream.
    const core::CodePage cp(m_codePageId);
    QString command;
    command.reserve(commandBytes.size());
    for (auto rawByte : commandBytes) {
        QChar c = cp.toUnicode(static_cast<uint8_t>(rawByte));
        if (c.isNull() || c == QChar(0xFFFD) || c.category() == QChar::Other_Control) {
            c = QChar(' ');
        }
        command.append(c);
    }
    command = command.trimmed();

    LOG_DEBUG(QString("CommandHandler: STRPCCMD wait=%1 command=%2")
                  .arg(noWait ? "no" : "yes")
                  .arg(command));

    if (command.isEmpty()) {
        LOG_DEBUG("CommandHandler: STRPCCMD with empty command after trim; sending ENTER and dropping");
        sendEnterAndReturn();
        return;
    }

    // An unattended session (MCP-controlled, replay) has nobody to answer a
    // dialog: a modal alert or prompt there would hold the host response,
    // and the MCP request that ran the host program, indefinitely. Refuse
    // without UI instead; AllowAlways needs no answer and still runs.
    if (m_unattended && (m_pcCommandPolicy == session::PcCommandPolicy::DenyAndAlert ||
                         m_pcCommandPolicy == session::PcCommandPolicy::AllowWithPrompt)) {
        LOG_WARNING(QString("CommandHandler: STRPCCMD refused on an unattended session "
                            "(no one to confirm): %1").arg(command));
        sendEnterAndReturn();
        return;
    }

    // Dispatch on the four STRPCCMD policies. The host always gets ENTER (via
    // sendEnterAndReturn at function exit) regardless of which branch runs.
    switch (m_pcCommandPolicy) {
    case session::PcCommandPolicy::Deny:
        LOG_DEBUG("CommandHandler: STRPCCMD denied silently by policy");
        break;
    case session::PcCommandPolicy::DenyAndAlert:
        LOG_DEBUG("CommandHandler: STRPCCMD denied by policy; alerting user");
        ui::dialogs::PcCommandConfirmDialog::notifyDenied(
            m_hostname, command, m_dialogParent);
        break;
    case session::PcCommandPolicy::AllowWithPrompt:
    case session::PcCommandPolicy::AllowAlways: {
        if (!m_commandRunner) {
            LOG_DEBUG("CommandHandler: STRPCCMD policy allows but runner not configured; refusing");
            break;
        }
        m_commandRunner->setEnabled(true);
        m_commandRunner->setHostname(m_hostname);
        if (m_pcCommandPolicy == session::PcCommandPolicy::AllowWithPrompt) {
            m_commandRunner->setConfirmCallback(
                [this](const QString &host, const QString &cmd) {
                    return ui::dialogs::PcCommandConfirmDialog::ask(host, cmd, m_dialogParent);
                });
        } else {
            // AllowAlways: clear any previously-installed dialog callback so
            // the runner falls through directly to execute.
            m_commandRunner->setConfirmCallback(nullptr);
        }
        // A WAIT request holds subsequent input for this terminal until
        // its acknowledgement is sent. Keep the reply from this record,
        // whose remaining display orders may still be applied.
        const QByteArray reply = noWait ? QByteArray() : buildFieldResponse(0xF1);
        if (!noWait) {
            if (m_decoder)
                m_decoder->pauseInput();
            if (m_displayWidget)
                m_displayWidget->setHostInputPaused(true);
        }
        m_commandRunner->run(command, noWait ? core::CommandRunner::Mode::NoWait
                                             : core::CommandRunner::Mode::Wait,
                             [sendEnterAndReturn, reply](core::CommandRunner::Result) {
                                 sendEnterAndReturn(reply);
                             });
        return;
    }
    }

    sendEnterAndReturn();
}

QByteArray TN5250CommandHandler::buildQueryResponse() {
    // 5250 Query reply (5494 Functions Reference, 5250 QUERY command):
    //   cursor row, cursor column, inbound WSF AID, then a 58-byte
    //   structured field whose length field counts itself.
    // The layout and length follow lib5250's non-enhanced reply
    // (tn5250_session_query_reply); the device type 5251-011, serial
    // number, field count and capability bytes 49-50 are tn5250j's
    // (sendQueryResponse). Keep the enhanced UI level bits off: IBM's
    // levels also require partial screen save/restore, programmable mouse
    // buttons, and FCWs beyond the supported WDSF display operations.
    QByteArray resp(kQueryReplySize, '\0');

    resp[0] = 0x00;                           // Cursor row
    resp[1] = 0x00;                           // Cursor column
    resp[2] = static_cast<char>(0x88);        // Inbound Write Structured Field AID

    // Structured field: length 0x003A covers offsets 3..60
    resp[3] = static_cast<char>((kQueryReplySize - 3) >> 8);
    resp[4] = static_cast<char>((kQueryReplySize - 3) & 0xFF);
    resp[5] = static_cast<char>(0xD9);        // Class: 5250
    resp[6] = 0x70;                           // Type: Query
    resp[7] = static_cast<char>(0x80);        // Flag: query reply

    resp[8] = 0x06;                           // Controller hardware class 0x0600:
    resp[9] = 0x00;                           //   another 5250 emulator
    resp[10] = 0x01;                          // Controller code level
    resp[11] = 0x01;
    resp[12] = 0x00;
    // 13..28 reserved

    resp[29] = 0x01;                          // Display emulation
    // Device type and model, 7 EBCDIC characters: 5251-011
    const char deviceType[] = {'\xF5', '\xF2', '\xF5', '\xF1', '\xF0', '\xF1', '\xF1'};
    for (int i = 0; i < 7; ++i)
        resp[30 + i] = deviceType[i];
    resp[37] = 0x02;                          // Keyboard ID: standard keyboard
    // 38 extended keyboard ID, 39 reserved
    resp[41] = 0x24;                          // Display serial number (40..43)
    resp[42] = 0x24;
    resp[44] = 0x01;                          // Maximum number of input fields:
    resp[45] = 0x00;                          //   256
    // 46..48 reserved
    resp[49] = 0x05;                          // Cursor Select and Read Modified Immediate Alternate
    resp[50] = 0x11;
    resp[51] = 0x05;                          // Extended primary and seven foreground colors in DP mode
    // 52 no ideographic/bidi capability; 53..54 enhanced user interface levels: none;
    // 55..60 reserved

    return resp;
}

} // namespace ui::rendering
