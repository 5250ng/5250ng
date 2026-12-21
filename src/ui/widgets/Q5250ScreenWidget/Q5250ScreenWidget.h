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

#include "core/ebcdic.h"
#include "core/hotspot_detector.h"
#include "core/match_replace_engine.h"
#include "core/keyboard_encoder.h"
#include "core/keyboard_mapping.h"
#include "core/screen_history.h"
#include "screen_buffer.h"
#include "ui/themes/terminal_theme.h"
#include <QClipboard>
#include <QImage>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointer>
#include <QTimer>
#include <QUrl>
#include <QWidget>
#include <functional>
#include <memory>
#include <optional>
#include "Q5250Cursor.h"

namespace ui::widgets {

// 5250 keyboard state machine (per IBM SA21-9247-6 "States and Modes")
enum class KeyboardState : uint8_t {
    Unlocked,       // Normal data entry (data mode, insert mode, command mode)
    Locked,         // After AID key press or host command; waiting for host unlock
    ErrorLocked,    // Operator error or Write Error Code; only Error Reset/Help/Attn work
    SystemRequest   // System request state; keyboard unlocked for SysReq message entry
};

struct TerminalCaptureFooter {
    QString systemName;
    QString deviceName;
    QString codePage;
    QString keyboardState;
    QString coordinates;
};

// Immutable snapshot of the appearance used for one image or video.
class TerminalCaptureStyle {
  public:
    explicit TerminalCaptureStyle(const ui::themes::TerminalTheme &theme);
    TerminalCaptureStyle(const ui::themes::TerminalTheme &theme, const QImage &background);
    const QString &themeId() const { return m_theme.id; }
    const QImage &backgroundImage() const { return m_background; }

  private:
    friend class Q5250ScreenWidget;
    using Theme = ui::themes::TerminalTheme;

    struct ScreenAppearance {
        QFont baseFont{"Courier"};
        QColor background{Qt::black};
        QColor foreground{Qt::green};
        QVector<QColor> colors;
        QColor selectionBackground{255, 255, 0, 64};
        QColor selectionForeground{255, 255, 255};
        QColor selectionBorder{255, 255, 0};
        QColor fieldIndicator{0, 128, 255, 64};
        bool columnSeparatorEnabled = true;
        QColor columnSeparatorColor{128, 128, 128};
        Theme::ColSepStyle columnSeparatorStyle = Theme::Solid;
        QColor cellGridColor{255, 255, 255, 40};
        Theme::GridMode gridMode = Theme::Packed;
    };

    Theme m_theme;
    QImage m_background;
    ScreenAppearance m_appearance;
    QColor m_cursorColor;
    Theme::CursorShape m_cursorShape = Theme::Block;
};

// Custom QWidget for TN5250 display rendering
class Q5250ScreenWidget : public QWidget {
    Q_OBJECT

  public:
    explicit Q5250ScreenWidget(QWidget *parent = nullptr);
    ~Q5250ScreenWidget();

    // Cursor rules overlay (crosshair lines)
    void setShowCursorRules(bool enabled);
    void toggleCursorRules();
    bool showCursorRules() const { return m_showCursorRules; }

    // Field protection overlay
    void setShowFieldProtection(bool enabled);
    void toggleFieldProtection();
    bool showFieldProtection() const { return m_showFieldProtection; }

    // Input fields overlay
    void setShowInputFields(bool enabled);
    void toggleInputFields();
    bool showInputFields() const { return m_showInputFields; }

    // Cell grid overlay
    void setShowCellGrid(bool enabled);
    void toggleCellGrid();
    bool showCellGrid() const { return m_showCellGrid; }

    // Hotspots
    void setHotspotsEnabled(bool enabled);
    void toggleHotspots();
    bool hotspotsEnabled() const { return m_hotspotDetector.isEnabled(); }
    const QVector<core::Hotspot> &hotspots() const { return m_hotspots; }
    bool linksEnabled() const { return m_linksEnabled; }
    void setLinksEnabled(bool enabled);
    void setLinkOpenConfirm(bool confirm) { m_linkOpenConfirm = confirm; }

    // Match and Replace
    void setMatchReplaceEngine(core::MatchReplaceEngine *engine);
    core::MatchReplaceEngine *matchReplaceEngine() const { return m_matchReplace; }

    // This session's code page. core::EBCDIC holds the active tab's, so a
    // reader serving a background session decodes with this one (#481)
    void setCodePage(core::CodePage::ID id);
    const core::CodePage &codePage() const { return m_codePage; }
    void refreshMatchReplaceOverlay();

    // Screen history
    core::ScreenHistory *screenHistory() { return &m_screenHistory; }
    bool importHistoryJson(const QString &path, QString &error);
    bool isViewingHistory() const { return m_historyIndex >= 0; }
    int historyIndex() const { return m_historyIndex; }
    bool canBrowseHistoryBack() const;
    void historyBack();
    void historyForward();
    void viewHistoryScreen(int index);
    void exitHistoryView();
    void invalidateLiveHistorySnapshot();
    void beginHostScreenUpdate();
    void finishHostScreenRecord();
    void endHostScreenUpdate(bool captureFinalScreen = true);

    // Screen buffer access
    ScreenBuffer *screenBuffer() { return m_screenBuffer; }
    const ScreenBuffer *screenBuffer() const { return m_screenBuffer; }

    // IBM 5292 Model 2 graphics are retained independently from the
    // alphanumeric presentation space and composited during painting.
    void setGddmGraphicsPlane(const QImage &plane, bool visible);
    void setGddmGraphicsMode(bool active);
    void setGddmGraphicsOpacity(qreal opacity);

    // Renders the composite presentation - the alphanumeric plane with the GDDM
    // graphics plane behind it - into an image. The two planes only ever exist
    // composited here, so this is the emulator's answer to the 5292's local
    // Screen Copy: nothing host-side can serialise the graphics plane.
    QImage compositeScreenImage();
    QPixmap grabSessionImage(QWidget &container);
    QImage compositeScreenImage(QSize pixelSize);
    QImage compositeScreenImage(QSize pixelSize, const TerminalCaptureStyle &style,
                                const TerminalCaptureFooter *footer = nullptr);
    TerminalCaptureStyle currentCaptureStyle() const;
    // Saves compositeScreenImage() to `path`, format taken from the suffix.
    bool exportCompositeScreen(const QString &path);
    const QImage &gddmGraphicsPlane() const { return m_gddmGraphicsPlane; }
    bool gddmGraphicsVisible() const { return m_gddmGraphicsVisible; }
    qreal gddmGraphicsOpacity() const { return m_gddmGraphicsOpacity; }

    // Display configuration
    void setScreenSize(int rows, int cols);
    void resetReplayScreen(int rows, int cols);
    int screenRows() const { return m_screenBuffer->rows(); }
    int screenCols() const { return m_screenBuffer->cols(); }

    // Font configuration
    void setFont(const QFont &font);
    QFont font() const { return m_font; }

    // Terminal theme
    void applyTerminalTheme(const ui::themes::TerminalTheme &theme);

    // Grid layout mode
    void setGridMode(ui::themes::TerminalTheme::GridMode mode);
    ui::themes::TerminalTheme::GridMode gridMode() const { return m_appearance.gridMode; }

    // Color scheme
    void setColorScheme(const QVector<QColor> &colors);
    QColor backgroundColor() const { return m_appearance.background; }
    QColor foregroundColor() const { return m_appearance.foreground; }
    void setBackgroundColor(const QColor &color);
    void setForegroundColor(const QColor &color);

    // Cursor
    void setCursorBlinkRate(int msec);
    int cursorBlinkRate() const { return m_cursorBlinkRate; }
    void setCursorEnabled(bool enabled);
    bool isCursorEnabled() const { return m_cursorEnabled; }
    void setSelectionEnabled(bool enabled) { m_selectionEnabled = enabled; updateHoverCursor(); update(); }
    bool isSelectionEnabled() const { return m_selectionEnabled; }

    QRect cursorCellRect() const;
    QString cursorPositionText() const;

    // Read-only mode (blocks user keyboard/mouse input except copy)
    // MCP-injected input bypasses read-only when m_mcpInjecting is set.
    void setReadOnly(bool readOnly) {
        if (m_readOnly == readOnly) return;
        m_readOnly = readOnly;
        updateHoverCursor();
        notifyTerminalStateChanged();
    }
    bool isReadOnly() const { return m_readOnly; }

    // MCP injection guard — set by AgentScriptRunner around sendEvent() calls
    void setMcpInjecting(bool injecting) { m_mcpInjecting = injecting; }
    bool isMcpInjecting() const { return m_mcpInjecting; }

    // 5250 terminal state (keyboard lock, insert mode, etc.)
    void setHostInputPaused(bool paused);
    KeyboardState keyboardState() const {
        if (m_hostInputPaused)
            return KeyboardState::Locked;
        if (m_gddmGraphicsMode && m_keyboardState != KeyboardState::ErrorLocked)
            return KeyboardState::Locked;
        return m_keyboardState;
    }
    void setKeyboardState(KeyboardState state, bool awaitingHost = false);
    bool awaitingHost() const { return m_awaitingHost; }
    bool insertMode() const { return m_insertMode; }
    void setInsertMode(bool enabled) {
        if (m_insertMode == enabled) return;
        m_insertMode = enabled;
        notifyTerminalStateChanged();
        update();
    }
    bool messageWaiting() const { return m_messageWaiting; }
    void setMessageWaiting(bool on) { m_messageWaiting = on; notifyTerminalStateChanged(); }
    int icRow() const { return m_icRow; }
    int icCol() const { return m_icCol; }
    bool hasICAddress() const { return m_hasICAddress; }
    void setICAddress(int row, int col) {
        m_icRow = row;
        m_icCol = col;
        m_hasICAddress = true;
    }
    void clearICAddress() { m_hasICAddress = false; }
    int errorLineRow() const { return m_errorLineRow; }
    void setErrorLineRow(int row);
    const uint8_t *cmdKeyMask() const { return m_cmdKeyMask; }
    void setCmdKeyMask(uint8_t m1, uint8_t m2, uint8_t m3) { m_cmdKeyMask[0]=m1; m_cmdKeyMask[1]=m2; m_cmdKeyMask[2]=m3; }
    // Clear, Help and Print return only the cursor and AID. The SOH mask
    // also marks PF keys as command-attention keys: three bytes cover PF24
    // through PF1, low bit first within each group of eight.
    static bool aidSendsNoFieldData(const uint8_t mask[3], uint8_t aidByte);
    void saveErrorLine();
    void hideOperatorErrorLine();
    void showOperatorErrorLine();
    int operatorErrorCode() const { return m_operatorErrorCode; }
    QString operatorErrorDescription() const;

    // Returns whether the tab handles Print locally. The handler opens the
    // dialog only when activate is true.
    using RecordingToolHandler = std::function<QJsonObject(const QString &, const QJsonObject &)>;
    void setRecordingToolHandler(RecordingToolHandler handler) { m_recordingTool = std::move(handler); }
    QJsonObject recordingTool(const QString &name, const QJsonObject &args) {
        return m_recordingTool ? m_recordingTool(name, args)
                               : QJsonObject{{"error", "Recording is unavailable in this session."}};
    }
    using CaptureThemeTransform = std::function<ui::themes::TerminalTheme(ui::themes::TerminalTheme)>;
    void setCaptureThemeTransform(CaptureThemeTransform transform) { m_captureThemeTransform = std::move(transform); }
    ui::themes::TerminalTheme addCaptureOverrides(ui::themes::TerminalTheme theme) const {
        return m_captureThemeTransform ? m_captureThemeTransform(std::move(theme)) : theme;
    }
    void setLocalPrintHandler(std::function<bool(bool activate)> handler);
    bool requestLocalPrint(bool activate) const;

  public slots:
    void updateScreen();
    // Input processing (integrated)
    void processKeyEvent(QKeyEvent *event);
    void processEncodedInput(const QByteArray &data, bool isAID = false, bool recordText = false,
                             bool advanceOnFull = true);
    void moveToNextField();
    void moveToPreviousField();
    void moveToFieldStart();
    void moveToFieldEnd();
    void moveCursor(int row, int col);
    void moveCursorLeft();
    void moveCursorRight();
    void moveCursorUp();
    void moveCursorDown();

    // Execute a logical 5250 action resolved either from a host key chord
    // (via KeyboardMapping) or from a click on the on-screen virtual keyboard.
    void dispatchMappedAction(core::MappedAction action);
    // Whether user input other than the physical keyboard (virtual keyboard,
    // hotspots) may run `action` now, by the rules keyPressEvent() applies:
    // nothing in read-only mode, only Attn/SysReq while the host has the
    // keyboard locked, only Attn/Help/Reset after an operator error.
    // MappedAction::None stands for character input.
    bool acceptsInput(core::MappedAction action) const;

    bool hasActiveScript() const { return !m_scriptOwner.isNull(); }
    bool acquireScript(QObject *owner);
    void releaseScript(const QObject *owner);

    // Inject a single character as if typed into the active field (used by
    // the virtual keyboard widget). Respects read-only/keyboard-lock state.
    void dispatchCharacter(QChar ch, bool recordText = false);
    void dispatchScriptAction(core::MappedAction action);
    // Select a menu option as a clicked menu hotspot does: put `number` in
    // the menu's selection field (the input field where the host placed the
    // cursor, else the one under the cursor), replacing what is there, and
    // press Enter. Does nothing without such a field or when input is refused.
    void activateMenuOption(const QString &number);

    void setReadType(uint8_t readType) { m_readType = readType; }
    uint8_t readType() const { return m_readType; }

  signals:
    void screenSizeChanged(int rows, int cols);
    void inputReady(const QByteArray &data);
    // Emitted after the AID response and the widget's local keyboard changes.
    void aidResponseSent();
    void operatorHelpRequested(const QByteArray &packedErrorCode);
    void testRequestRequested();
    void attentionRequested();
    void systemRequestRequested();
    void terminalStateChanged();
    void scriptAvailable();
    // Host changes are published at completion of their presentation record.
    void screenContentsChanged();
    void hostPresentationChanged();
    void hotspotActivated(const core::Hotspot &hotspot);
    void historyViewChanged(int index, int total);
    void cellSizeChanged();
    void keyRecorded(int key, Qt::KeyboardModifiers mods, const QString &text);
    void logicalKeyRecorded(core::MappedAction action);
    void secretInputRecorded(const QPoint &fieldStart);
    void textInputRecorded(const QString &text);
    void cursorPositionRecorded(const QPoint &position);
    void aidKeyRecorded(uint8_t aidByte);
    void displayedScreenRecorded(const QString &text, int rows, int cols);
    void sessionKeyUsed(const QString &description);

  protected:
    bool event(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

  private slots:
    void onScreenChanged();
    void onCursorMoved(const QPoint &pos);
    void onBlinkTimer();

  private:
    bool handleLocalPrint(const QKeyEvent &event, core::MappedAction action) const;

    // Rendering
    void renderScreen(QPainter &painter, QSize pixelSize = {}, bool includeLinks = false);
    void renderCell(QPainter &painter, int row, int col, const ScreenCell &cell, bool isLink);
    void renderCursorRules(QPainter &painter);
    void renderCellGrid(QPainter &painter);
    void renderSelectionBorder(QPainter &painter);
    // Background image rendering moved to QBackgroundImageWidget at tab level
    QColor getColorForCode(uint8_t colorCode) const;
    void updateCursorWidget();

    // Layout
    void calculateCellSize(QSize pixelSize = {});
  public:
    qreal cellWidthF() const { return m_cellWidthF; }
    qreal cellHeightF() const { return m_cellHeightF; }
    void overrideCellWidth(qreal w);
    void overrideCellHeight(qreal h);
    QFont scaledFont() const { return m_font; }
    QFont baseFont() const { return m_appearance.baseFont; }
  private:
    QPoint cellPosition(int row, int col) const;
    QRect cellRect(int row, int col) const;
    QPoint screenOffset(QSize pixelSize = {}) const;                        // Offset to center the screen
    QPoint screenToCell(const QPoint &screenPos) const; // Convert screen coordinates to cell coordinates
    bool isCellSelected(int row,
                        int col) const; // Check if a cell is in the selection
    bool hasSelection() const;
    void copyDisplayRectangle(const QRect &cells);
  public:
    void copySelection();
    void copyScreen();
    void copyFieldsAsTable();
    void clearSelection();
    void selectAll();
  private:
    // Input helpers
    ScreenBuffer::Field findNextField(int startRow, int startCol) const;
    ScreenBuffer::Field findPreviousField(int startRow, int startCol) const;
    bool isValidEditPosition(int row, int col) const;
    QByteArray buildAIDResponse(uint8_t aidByte);
    bool checkMandatoryEnter(uint8_t aidByte);
    // True for keys the encoder turns into an AID (F-keys, Enter, Roll, ...)
    bool isEncoderAidChord(int key, Qt::KeyboardModifiers mods) const;
    // The chord whose binding an unbound modifier variant of such a key follows
    static core::KeyChord encoderBaseChord(int key, Qt::KeyboardModifiers mods);
    void sendAutoEnter();
    void handleBackspace();
    void handleDelete();
    void handleEraseInput();
    void clearToFieldEnd(const ScreenBuffer::Field &field, int row, int col);
    void writeSign(const ScreenBuffer::Field &field, uint8_t sign);
    enum class OperatorError {
        InputOutputField = 4,
        Protected = 5,
        MandatoryEnter = 7,
        AlphabeticOnly = 8,
        NumericOnly = 9,
        SignedDigitsOnly = 10,
        SignPosition = 11,
        InsertFull = 12,
        MandatoryFillExit = 17,
        FieldExitRequired = 18,
        DupDisallowed = 19,
        MandatoryEnterExit = 21,
        InvalidHex = 23,
        DigitsOnly = 24,
        FieldMinusUnits = 26,
        CursorSelectNeedsExit = 36,
        CursorSelectUnavailable = 37
    };
    std::optional<OperatorError> characterError(const ScreenBuffer::Field &field, const QPoint &cursor,
                                                uint8_t byte, bool enteringHex) const;
    void raiseOperatorError(OperatorError error);
    void captureErrorLine();
    void restoreErrorLine();
    void clearLocalOperatorError();
    void resetOperatorError();
    bool finishFieldInput(const ScreenBuffer::Field &field, const QPoint &cursor);
    void handleFieldExit();
    void handleEraseEOF();
    void handleEraseField();
    void handleDup();
    void handleCursorSelect();
    void moveToNextInputLine();
    void handleFieldPlus();
    void handleFieldMinus();
  public:
    void handlePaste();
    enum class ScanCompletion { Stay, Tab, Enter };
    QString enterBarcode(const QString &text, ScanCompletion completion);
  private:
    void rightAdjustField(int row, int col);

    ScreenBuffer *m_screenBuffer;
    core::KeyboardEncoder *m_encoder;
    TerminalCaptureStyle::ScreenAppearance m_appearance;
    TerminalCaptureStyle m_captureStyle{ui::themes::TerminalTheme{}};
    QFont m_font;     // Scaled font for rendering
    QSize m_cellSize;
    qreal m_cellWidthF = 8.0;  // Precise cell width for sub-pixel positioning
    qreal m_cellHeightF = 16.0; // Precise cell height for sub-pixel positioning
    QPoint m_cursorPos;
    Q5250Cursor *m_cursorWidget = nullptr;

    // Background opacity (< 1 when background image is active at tab level)
    double m_bgOpacity = 1.0;

    // Cursor blinking
    QTimer *m_blinkTimer;
    int m_cursorBlinkRate;
    bool m_cursorBlinkState;
    bool m_blinkTextState = true;
    bool m_cursorEnabled = true;

    // 27×132 mode support
    bool m_extendedMode;

    // Selection state
    bool m_selecting;
    QPoint m_selectionStart; // Cell coordinates (row, col)
    bool m_selectSingleCell = false;
    QPoint m_selectionEnd;   // Cell coordinates (row, col)
    bool m_selectionEnabled = true;
    bool m_readOnly = false;
    bool m_hostInputPaused = false;
    bool m_mcpInjecting = false;
    QPointer<QObject> m_scriptOwner;

    // Overlay
    bool m_showCursorRules;
    bool m_showFieldProtection;
    bool m_showInputFields;
    bool m_showCellGrid = false;
    QImage m_gddmGraphicsPlane;
    bool m_gddmGraphicsVisible = false;
    bool m_gddmGraphicsMode = false;
    qreal m_gddmGraphicsOpacity = 1.0;

    // 5250 terminal state
    KeyboardState m_keyboardState;
    bool m_awaitingHost = false;
    bool m_insertMode;
    int m_wheelAccumulator = 0; // wheel delta not yet turned into a Roll
    bool m_messageWaiting;
    int m_icRow;
    int m_icCol;
    bool m_hasICAddress;
    int m_errorLineRow;                // Error line row from SOH (default: last row)
    uint8_t m_cmdKeyMask[3];           // SOH command key masks
    QVector<ScreenCell> m_savedErrorLine; // Saved error line contents for Error Reset
    int m_savedErrorLineRow = -1;
    int m_operatorErrorCode = 0;
    bool m_operatorHelpPending = false;
    QPoint m_pendingFieldExit{-1, -1};
    core::KeyChord m_modifierTap;
    RecordingToolHandler m_recordingTool;
    CaptureThemeTransform m_captureThemeTransform;
    std::function<bool(bool)> m_localPrintHandler;
    int m_hexDigitsRemaining = 0;
    uint8_t m_hexByte = 0;
    uint8_t m_readType = 0x52; // 0x52=READ_MDT (default), 0x42=READ_INPUT

    // Hotspot detection
    core::HotspotDetector m_hotspotDetector;
    QVector<core::Hotspot> m_hotspots;
    QPoint m_hoverPosition{-1, -1};
    void updateHoverCursor();
    void refreshHotspots();
    void renderHotspots(QPainter &painter);

    struct ScreenLink {
        qsizetype start;
        qsizetype end;
        QUrl url;
    };
    QVector<ScreenLink> detectLinks(const ScreenBuffer &buffer) const;
    QUrl linkAt(const QPoint &cell);
    void openLink(const QUrl &url);
    bool m_linksEnabled = false;
    bool m_linkOpenConfirm = true;
    bool m_paintingCapture = false;
    bool m_hoverControl = false;
    QPoint m_linkPressCell{-1, -1};
    QUrl m_pressedLink;

    // Match and Replace overlay
    core::MatchReplaceEngine *m_matchReplace = nullptr;
    core::CodePage m_codePage;
    bool m_matchReplaceDirty = false; // screen changed since the last overlay rebuild

    // Screen history / scrollback
    core::ScreenHistory m_screenHistory;
    int m_historyIndex = -1; // -1 = live screen
    bool m_latestSnapshotIsLive = false;
    int firstBrowsableHistoryIndex() const;
    void notifyHistoryViewChanged();
    bool m_hostScreenUpdateInProgress = false;
    bool m_hostTerminalStateChangePending = false;
    bool m_hostScreenChangePending = false;
    void rememberHostScreen();
    void publishPendingHostChanges();
    void captureHostScreen();
    void notifyTerminalStateChanged();
    QSize m_hostComparisonGrid;
    QVector<ScreenCell> m_hostComparisonCells;
    QImage m_hostComparisonGraphics;
    void pushScreenToHistory();
    std::unique_ptr<core::CodePage> m_historyCodePage;
    const core::CodePage &displayedCodePage() const {
        return m_historyCodePage ? *m_historyCodePage : m_codePage;
    }
    ScreenBuffer *m_historyBuffer = nullptr; // the viewed snapshot, for painting
    const core::ScreenSnapshot *viewedSnapshot() const;
    QSize displayedGridSize() const;
    const ScreenBuffer *displayedBuffer();
};

} // namespace ui::widgets
