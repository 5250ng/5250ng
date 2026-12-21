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
#include "ui/themes/terminal_presentation.h"
#include <QScopedValueRollback>

#include <algorithm>
#include <type_traits>
#include <utility>
#include "logger/logger.h"
#include <QApplication>
#include <QClipboard>
#include <QDebug>
#include <QFocusEvent>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QtMath>

namespace ui::widgets {

bool Q5250ScreenWidget::acquireScript(QObject *owner) {
    if (!owner || m_scriptOwner)
        return false;
    m_scriptOwner = owner;
    return true;
}

void Q5250ScreenWidget::releaseScript(const QObject *owner) {
    if (!owner || m_scriptOwner.data() != owner)
        return;
    m_scriptOwner.clear();
    emit scriptAvailable();
}

/**
 * @brief Constructs the 5250 screen widget with default 24×80 screen and theme.
 * @param parent Optional parent widget.
 *
 * Initializes the screen buffer, 16-color scheme, blink timer, keyboard encoder,
 * cursor overlay, and terminal state (keyboard unlocked, insert mode off).
 */
Q5250ScreenWidget::Q5250ScreenWidget(QWidget *parent)
    : QWidget(parent), m_screenBuffer(new ScreenBuffer(24, 80, this)),
      m_font("Courier"), m_cellSize(8, 16), m_cursorBlinkRate(250),
      m_cursorBlinkState(true), m_extendedMode(false), m_selecting(false),
      m_selectionStart(-1, -1), m_selectionEnd(-1, -1) {
    m_appearance.baseFont.setPixelSize(12);
    m_font.setPixelSize(12);

    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMouseTracking(true);

    // Initialize color scheme (standard 5250 colors)
    m_appearance.colors.resize(16);
    m_appearance.colors[0] = QColor(0, 0, 0);        // Black
    m_appearance.colors[1] = QColor(0, 0, 128);      // Blue
    m_appearance.colors[2] = QColor(0, 255, 0);      // Green (bright green #00ff00)
    m_appearance.colors[3] = QColor(0, 128, 128);    // Cyan
    m_appearance.colors[4] = QColor(128, 0, 0);      // Red
    m_appearance.colors[5] = QColor(128, 0, 128);    // Magenta
    m_appearance.colors[6] = QColor(128, 64, 0);     // Brown
    m_appearance.colors[7] = QColor(192, 192, 192);  // Light gray
    m_appearance.colors[8] = QColor(128, 128, 128);  // Dark gray
    m_appearance.colors[9] = QColor(0, 0, 255);      // Light blue
    m_appearance.colors[10] = QColor(0, 255, 0);     // Light green
    m_appearance.colors[11] = QColor(0, 255, 255);   // Light cyan
    m_appearance.colors[12] = QColor(255, 0, 0);     // Light red
    m_appearance.colors[13] = QColor(255, 0, 255);   // Light magenta
    m_appearance.colors[14] = QColor(255, 255, 0);   // Yellow
    m_appearance.colors[15] = QColor(255, 255, 255); // White

    // Setup blink timer
    m_blinkTimer = new QTimer(this);
    connect(m_blinkTimer, &QTimer::timeout, this, &Q5250ScreenWidget::onBlinkTimer);
    m_blinkTimer->start(m_cursorBlinkRate);

    // Connect screen buffer signals
    connect(m_screenBuffer, &ScreenBuffer::screenChanged, this, [this] {
        onScreenChanged();
        if (m_hostScreenUpdateInProgress)
            m_hostScreenChangePending = true;
        else
            emit screenContentsChanged();
    });
    connect(m_screenBuffer, &ScreenBuffer::cursorMoved, this, &Q5250ScreenWidget::onCursorMoved);

    // Setup integrated input handling
    m_encoder = new core::KeyboardEncoder(this);
    if (m_screenBuffer) {
        m_cursorPos = m_screenBuffer->cursorPosition();
    }

    calculateCellSize();
    m_showCursorRules = false;
    m_showFieldProtection = false;
    m_showInputFields = false;

    // Initialize terminal state
    m_keyboardState = KeyboardState::Unlocked;
    m_insertMode = false;
    m_messageWaiting = false;
    m_icRow = 0;
    m_icCol = 0;
    m_hasICAddress = false;
    m_errorLineRow = -1; // Default: last row
    m_cmdKeyMask[0] = m_cmdKeyMask[1] = m_cmdKeyMask[2] = 0;

    // Cursor widget overlay
    m_cursorWidget = new Q5250Cursor(this);
    m_cursorWidget->setVisible(false);
    m_cursorWidget->raise();
    m_cursorWidget->setColor(m_appearance.foreground);
}

Q5250ScreenWidget::~Q5250ScreenWidget() {}

/**
 * @brief Sets the 5250 keyboard state (Unlocked, Locked, ErrorLocked, SystemRequest).
 * @param state New keyboard state.
 * @param awaitingHost Whether the lock follows terminal input sent to the host.
 *
 * Exits insert mode when locking and schedules a repaint. Host records publish state on completion.
 */
void Q5250ScreenWidget::setHostInputPaused(bool paused) {
    if (m_hostInputPaused == paused)
        return;
    m_hostInputPaused = paused;
    notifyTerminalStateChanged();
}

void Q5250ScreenWidget::setKeyboardState(KeyboardState state, bool awaitingHost) {
    const bool waiting = state == KeyboardState::Locked && awaitingHost;
    const bool waitChanged = m_awaitingHost != waiting;
    m_awaitingHost = waiting;
    if (m_keyboardState != state) {
        const char *names[] = {"Unlocked", "Locked", "ErrorLocked", "SystemRequest"};
        int oldIdx = static_cast<int>(m_keyboardState);
        int newIdx = static_cast<int>(state);
        LOG_DEBUG(QString("[Q5250Widget] setKeyboardState: %1 -> %2")
            .arg(oldIdx < 4 ? names[oldIdx] : "?")
            .arg(newIdx < 4 ? names[newIdx] : "?"));
        if (state != KeyboardState::ErrorLocked)
            clearLocalOperatorError();
        if (state == KeyboardState::Locked)
            m_pendingFieldExit = QPoint(-1, -1);
        m_keyboardState = state;
        // Exiting insert mode when keyboard locks (per spec)
        if (state == KeyboardState::Locked || state == KeyboardState::ErrorLocked) {
            m_insertMode = false;
            m_hexDigitsRemaining = 0;
            // Hide cursor during host processing (per 5250 spec)
            if (m_screenBuffer)
                m_screenBuffer->setCursorVisible(false);
            updateCursorWidget();
        }
        notifyTerminalStateChanged();
        update();
    } else if (waitChanged) {
        notifyTerminalStateChanged();
    }
}

/**
 * @brief Resizes the screen buffer and updates layout.
 * @param rows Number of rows.
 * @param cols Number of columns.
 *
 * Recalculates cell size, updates geometry and cursor widget, then emits screenSizeChanged().
 */
void Q5250ScreenWidget::setScreenSize(int rows, int cols) {
    LOG_DEBUG(QString("[Q5250Widget] setScreenSize: %1x%2").arg(rows).arg(cols));
    restoreErrorLine();
    m_pendingFieldExit = QPoint(-1, -1);
    m_screenBuffer->resize(rows, cols);
    calculateCellSize();
    updateGeometry();
    updateCursorWidget();
    update();
    emit screenSizeChanged(rows, cols);
}

QString Q5250ScreenWidget::cursorPositionText() const {
    const QPoint cursor = m_screenBuffer->cursorPosition();
    const int digits = screenCols() > 99 ? 3 : 2;
    return QStringLiteral("%1/%2").arg(cursor.y() + 1, digits, 10, QLatin1Char('0'))
                                 .arg(cursor.x() + 1, digits, 10, QLatin1Char('0'));
}

void Q5250ScreenWidget::resetReplayScreen(int rows, int cols) {
    m_screenHistory.clear();
    m_latestSnapshotIsLive = false;
    m_hostScreenUpdateInProgress = false;
    m_hostComparisonGrid = {};
    m_hostComparisonCells.clear();
    m_hostComparisonGraphics = {};
    exitHistoryView();
    clearSelection();

    m_errorLineRow = -1;
    m_savedErrorLine.clear();
    clearICAddress();
    setCmdKeyMask(0, 0, 0);
    m_readType = 0x52;
    m_wheelAccumulator = 0;
    setInsertMode(false);
    setMessageWaiting(false);
    setKeyboardState(KeyboardState::Unlocked);
    m_cursorBlinkState = true;
    m_blinkTextState = true;
    setCursorBlinkRate(250);

    setGddmGraphicsMode(false);
    setGddmGraphicsPlane({}, false);
    setScreenSize(rows, cols);
    m_screenBuffer->setCursorVisible(true);
    m_screenBuffer->notifyCursor();
}

/**
 * @brief Sets the grid layout mode (e.g. Packed vs Wide).
 * @param mode New grid mode.
 *
 * Recalculates cell size and updates geometry and cursor when the mode changes.
 */
void Q5250ScreenWidget::setGridMode(ui::themes::TerminalTheme::GridMode mode) {
    if (m_appearance.gridMode != mode) {
        m_appearance.gridMode = mode;
        calculateCellSize();
        updateGeometry();
        updateCursorWidget();
        update();
    }
}

/**
 * @brief Sets the base and rendering font for the terminal.
 * @param font New font.
 *
 * Recalculates cell size, updates geometry and cursor, and repaints.
 */
void Q5250ScreenWidget::setFont(const QFont &font) {
    m_appearance.baseFont = font;
    m_font = font;
    calculateCellSize();
    updateGeometry();
    updateCursorWidget();
    update();
}

void Q5250ScreenWidget::setCodePage(core::CodePage::ID id) {
    if (m_encoder) m_encoder->setCodePage(id);
    if (m_codePage.id() == id)
        return;
    m_codePage = core::CodePage(id);
    calculateCellSize();
    updateGeometry();
    update();
}

TerminalCaptureStyle::TerminalCaptureStyle(const Theme &theme)
    : TerminalCaptureStyle(theme, ui::themes::loadTerminalBackgroundImage(theme)) {}

TerminalCaptureStyle::TerminalCaptureStyle(const Theme &theme, const QImage &background)
    : m_theme(theme), m_background(theme.backgroundMode == Theme::Image ? background : QImage()),
      m_cursorColor(theme.adjustColor(theme.cursorColor)), m_cursorShape(theme.cursorShape) {
    m_appearance.colors = theme.buildColorScheme();
    m_appearance.background = theme.adjustColor(theme.backgroundColor);
    m_appearance.foreground = theme.adjustColor(theme.colorGreen);
    m_appearance.baseFont.setFamilies({theme.fontFamily, QStringLiteral("IBM Plex Mono")});
    m_appearance.baseFont.setStyleHint(QFont::Monospace);
    m_appearance.baseFont.setPixelSize(theme.fontSize);
    m_appearance.selectionBackground = theme.adjustColor(theme.selectionBackground);
    m_appearance.selectionForeground = theme.adjustColor(theme.selectionForeground);
    m_appearance.selectionBorder = theme.adjustColor(theme.selectionBorder);
    m_appearance.fieldIndicator = theme.adjustColor(theme.fieldIndicatorColor);
    m_appearance.columnSeparatorEnabled = theme.columnSeparatorEnabled;
    m_appearance.columnSeparatorColor = theme.adjustColor(theme.columnSeparatorColor);
    m_appearance.columnSeparatorStyle = theme.columnSeparatorStyle;
    m_appearance.cellGridColor = theme.adjustColor(theme.cellGridColor);
    m_appearance.gridMode = theme.gridMode;
}

/**
 * @brief Applies a terminal theme (colors, font, cursor, grid, overlays).
 * @param theme Theme to apply.
 *
 * Updates color scheme, background/foreground, font, cursor widget, blink rate,
 * selection/indicator colors, column separator and cell grid, then recalculates layout.
 */
void Q5250ScreenWidget::applyTerminalTheme(const ui::themes::TerminalTheme &theme) {
    m_captureStyle = TerminalCaptureStyle(theme);
    m_appearance = m_captureStyle.m_appearance;

    // The tab container paints the image behind the screen's translucent background.
    m_bgOpacity = theme.backgroundMode == ui::themes::TerminalTheme::Image
        ? theme.screenBackgroundOpacity : 1.0;
    const bool transparent = m_bgOpacity < 1.0;
    setAttribute(Qt::WA_TranslucentBackground, transparent);
    setAttribute(Qt::WA_OpaquePaintEvent, !transparent);
    setAutoFillBackground(false);

    if (m_cursorWidget) {
        m_cursorWidget->setColor(m_captureStyle.m_cursorColor);
        m_cursorWidget->setCursorShape(m_captureStyle.m_cursorShape);
    }
    m_cursorBlinkRate = theme.cursorBlinkRateMs;
    if (m_blinkTimer) {
        if (m_cursorBlinkRate > 0) {
            m_blinkTimer->setInterval(m_cursorBlinkRate);
            if (!m_blinkTimer->isActive())
                m_blinkTimer->start(m_cursorBlinkRate);
        } else {
            m_blinkTimer->stop();
            m_cursorBlinkState = true;
        }
    }

    calculateCellSize();
    updateGeometry();
    updateCursorWidget();
    update();
}

/**
 * @brief Sets the 16-color scheme used for cell attributes.
 * @param colors Vector of at least 16 colors. No change if size &lt; 16.
 */
void Q5250ScreenWidget::setColorScheme(const QVector<QColor> &colors) {
    if (colors.size() >= 16) {
        m_appearance.colors = colors;
        update();
    }
}

/**
 * @brief Sets the default background color for the screen.
 * @param color New background color.
 */
void Q5250ScreenWidget::setBackgroundColor(const QColor &color) {
    m_appearance.background = color;
    update();
}

/**
 * @brief Sets the default foreground color and updates the cursor widget color.
 * @param color New foreground color.
 */
void Q5250ScreenWidget::setForegroundColor(const QColor &color) {
    m_appearance.foreground = color;
    if (m_cursorWidget) {
        m_cursorWidget->setColor(m_appearance.foreground);
    }
    update();
}

/**
 * @brief Schedules a repaint of the widget.
 */
void Q5250ScreenWidget::updateScreen() { update(); }

QImage Q5250ScreenWidget::compositeScreenImage() {
    QImage image(size(), QImage::Format_ARGB32);
    if (image.isNull())
        return image;
    image.fill(m_appearance.background);
    const QScopedValueRollback capture(m_paintingCapture, true);
    render(&image);
    return image;
}

QPixmap Q5250ScreenWidget::grabSessionImage(QWidget &container) {
    const QScopedValueRollback capture(m_paintingCapture, true);
    return container.grab();
}

TerminalCaptureStyle Q5250ScreenWidget::currentCaptureStyle() const {
    auto style = m_captureStyle;
    // Direct widget configuration, such as a font or foreground override,
    // remains visible in captures with no explicitly chosen theme.
    style.m_appearance = m_appearance;
    style.m_theme.cursorBlinkRateMs = m_cursorBlinkRate;
    if (m_cursorWidget) {
        style.m_cursorColor = m_cursorWidget->color();
        style.m_cursorShape = m_cursorWidget->cursorShape();
    }
    return style;
}

QImage Q5250ScreenWidget::compositeScreenImage(QSize pixelSize) {
    return compositeScreenImage(pixelSize, currentCaptureStyle());
}

QImage Q5250ScreenWidget::compositeScreenImage(QSize pixelSize, const TerminalCaptureStyle &style,
                                              const TerminalCaptureFooter *footer) {
    QImage image(pixelSize, QImage::Format_ARGB32);
    if (image.isNull())
        return image;

    if (m_matchReplaceDirty && m_matchReplace && m_matchReplace->isEnabled())
        refreshMatchReplaceOverlay();

    // Share screen drawing with the live widget. Only the synchronous paint
    // inputs are replaced. Layout, cursor widget and blink timer are untouched.
    const QScopedValueRollback appearance(m_appearance, style.m_appearance);
    const QScopedValueRollback font(m_font);
    const QScopedValueRollback cellSize(m_cellSize);
    const QScopedValueRollback cellWidth(m_cellWidthF);
    const QScopedValueRollback cellHeight(m_cellHeightF);

    QFont footerFont = style.m_appearance.baseFont;
    footerFont.setPixelSize(qBound(10, pixelSize.height() / 36, 64));
    const QFontMetrics footerMetrics(footerFont, &image);
    const int footerHeight = footer ? footerMetrics.height() + 6 : 0;
    const QSize screenSize(pixelSize.width(), pixelSize.height() - footerHeight);
    if (screenSize.isEmpty())
        return {};
    calculateCellSize(screenSize);
    image.fill(m_appearance.background);
    QPainter painter(&image);
    const auto &theme = style.m_theme;
    if (!style.m_background.isNull()) {
        ui::themes::paintTerminalBackgroundImage(painter, image.rect(), style.m_background,
                                                theme.backgroundImageLayout, theme.backgroundImageOpacity);
        painter.setOpacity(theme.screenBackgroundOpacity);
        painter.fillRect(image.rect(), m_appearance.background);
        painter.setOpacity(1.0);
    }
    renderScreen(painter, screenSize);

    const QPoint cursor = m_screenBuffer->cursorPosition();
    if (m_cursorEnabled && (style.m_theme.cursorBlinkRateMs == 0 || m_cursorBlinkState) && !isViewingHistory()
        && m_screenBuffer->isCursorVisible()
        && cursor.x() >= 0 && cursor.x() < m_screenBuffer->cols()
        && cursor.y() >= 0 && cursor.y() < m_screenBuffer->rows()) {
        Q5250Cursor::paintCursor(painter,
            cellRect(cursor.y(), cursor.x()).translated(screenOffset(screenSize)),
            2, style.m_cursorColor, style.m_cursorShape);
    }
    if (footer) {
        using Theme = ui::themes::TerminalTheme;
        const auto color = [&style](const QColor &configured, const QColor &fallback) {
            return style.m_theme.adjustColor(Theme::resolveFooterColor(configured, fallback));
        };
        painter.setFont(footerFont);
        const int right = qMax(5, pixelSize.width() - 5);
        // Round up so fractional glyph advances fit before applying elision.
        const QFontMetricsF preciseMetrics(footerFont, &image);
        const int positionWidth = qMin(right - 5, qCeil(preciseMetrics.horizontalAdvance(footer->coordinates)));
        const int lineRight = qMax(5, right - positionWidth - 8);
        int x = 5;
        const int footerTop = screenSize.height();
        const auto indicator = [&](const QString &text, const QColor &fg) {
            if (text.isEmpty() || x >= lineRight)
                return;
            const QString visible = footerMetrics.elidedText(text, Qt::ElideRight, lineRight - x);
            const int width = footerMetrics.horizontalAdvance(visible);
            painter.setPen(fg);
            painter.drawText(QRect(x, footerTop, width, footerHeight), Qt::AlignVCenter, visible);
            x += width + 10;
        };
        const QColor systemColor = color(theme.footerSystemNameColor, theme.colorCyan);
        indicator(footer->systemName, systemColor);
        indicator(footer->deviceName, systemColor);
        indicator(footer->codePage, systemColor);
        indicator(footer->keyboardState, color(theme.footerKbdStateColor, theme.colorYellow));
        painter.setPen(color(theme.footerCoordinatesColor, theme.colorWhite));
        painter.drawText(QRect(right - positionWidth, footerTop, positionWidth, footerHeight),
                         Qt::AlignVCenter | Qt::AlignRight,
                         footerMetrics.elidedText(footer->coordinates, Qt::ElideRight, positionWidth));
    }
    if (theme.crtEffectEnabled) {
        painter.end();
        const QImage bloom = theme.crtPhosphorBloom > 0.01 ? ui::themes::terminalBloomImage(image) : QImage();
        const ui::themes::TerminalCrtSettings settings{
            theme.crtScanlineIntensity, theme.crtGlowRadius, theme.crtCurvature,
            theme.crtPhosphorBloom, m_appearance.foreground
        };
        // The live overlay is painted onto the shared window backing store.
        // Paint directly over the composed capture so additive glow and
        // bloom blend against these pixels in the same way.
        if (!painter.begin(&image))
            return {};
        ui::themes::paintTerminalCrt(painter, image.rect(), settings, bloom);
    }
    return image;
}

bool Q5250ScreenWidget::exportCompositeScreen(const QString &path) {
    const QImage image = compositeScreenImage();
    if (image.isNull())
        return false;
    return image.save(path);
}

void Q5250ScreenWidget::setGddmGraphicsPlane(const QImage &plane, bool visible) {
    m_gddmGraphicsPlane = plane;
    m_gddmGraphicsVisible = visible;
    update();
}

void Q5250ScreenWidget::setGddmGraphicsMode(bool active) {
    if (m_gddmGraphicsMode == active)
        return;

    m_gddmGraphicsMode = active;
    notifyTerminalStateChanged();
    update();
}

void Q5250ScreenWidget::setGddmGraphicsOpacity(qreal opacity) {
    const qreal boundedOpacity = qBound<qreal>(0.0, opacity, 1.0);
    if (qFuzzyCompare(m_gddmGraphicsOpacity, boundedOpacity)) return;
    m_gddmGraphicsOpacity = boundedOpacity;
    update();
}

/**
 * @brief Renders the full 5250 screen: cells, underlines, grid, selection, cursor rules, hotspots.
 * @param painter Painter already set up for this widget; clipping and translation applied here.
 *
 * Draws cells (with theme/attributes), contiguous underlines, optional cell grid,
 * selection border, hotspot underlines, and cursor rules overlay when enabled.
 */
void Q5250ScreenWidget::renderScreen(QPainter &painter, QSize pixelSize, bool includeLinks) {
    if (m_matchReplaceDirty && m_matchReplace && m_matchReplace->isEnabled())
        refreshMatchReplaceOverlay();
    painter.setFont(m_font);

    // Calculate offset to center the screen
    const QPoint offset = screenOffset(pixelSize);

    // Clip to widget bounds so grid content doesn't overflow when
    // the widget is smaller than the calculated grid (e.g., during resize)
    painter.save();
    painter.setClipRect(pixelSize.isValid() ? QRect(QPoint(), pixelSize) : rect());
    painter.translate(offset);

    // History view paints the snapshot being viewed instead of the live screen
    const ScreenBuffer *buffer = displayedBuffer();
    int rows = buffer->rows();
    int cols = buffer->cols();
    const auto links = includeLinks ? detectLinks(*buffer) : QVector<ScreenLink>{};
    const QImage graphicsPlane = buffer == m_historyBuffer
        ? m_screenHistory.at(m_historyIndex).graphicsPlane
        : (m_gddmGraphicsVisible ? m_gddmGraphicsPlane : QImage());
    const bool graphicsVisible = !graphicsPlane.isNull();

    // The GDDM picture is a background to the alphanumeric data, as the GDDM
    // Programming Guide describes for a display file using ALWGPH, so it is
    // painted before the cells and remains visible through their default backgrounds.
    if (graphicsVisible) {
        painter.save();
        const QSizeF presentationSize(cols * m_cellWidthF, rows * m_cellHeightF);
        QSizeF graphicsSize = graphicsPlane.size();
        graphicsSize.scale(presentationSize, Qt::KeepAspectRatio);
        const QRectF target((presentationSize.width() - graphicsSize.width()) / 2.0,
                            (presentationSize.height() - graphicsSize.height()) / 2.0,
                            graphicsSize.width(), graphicsSize.height());
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        painter.setOpacity(m_gddmGraphicsOpacity);
        painter.drawImage(target, graphicsPlane);
        painter.restore();
    }

    auto link = links.cbegin();
    for (int row = 0; row < rows; ++row) {
        for (int col = 0; col < cols; ++col) {
            const ScreenCell &cell = buffer->cell(row, col);
            const qsizetype index = row * cols + col;
            while (link != links.cend() && index >= link->end)
                ++link;
            renderCell(painter, row, col, cell, link != links.cend() && index >= link->start);
        }
    }

    // Draw contiguous underlines: scan each row for runs of underlined cells
    // and draw a single line spanning the full run (no gaps between cells).
    for (int row = 0; row < rows; ++row) {
        int col = 0;
        while (col < cols) {
            const ScreenCell &cell = buffer->cell(row, col);
            if (cell.attributes.underline && !cell.attributes.nonDisplay) {
                int runStart = col;
                const uint8_t colorCode = cell.attributes.color;
                QColor ulColor = getColorForCode(colorCode);
                while (col < cols) {
                    const ScreenCell &c = buffer->cell(row, col);
                    if (!c.attributes.underline || c.attributes.nonDisplay || c.attributes.color != colorCode)
                        break;
                    ++col;
                }
                QRect startRect = cellRect(row, runStart);
                QRect endRect = cellRect(row, col - 1);
                int y = endRect.bottom();
                painter.setPen(ulColor);
                painter.drawLine(startRect.left(), y, endRect.right(), y);
            } else {
                ++col;
            }
        }
    }

    const QColor linkColor = getColorForCode(9);
    const bool useSelectionColor = hasSelection() && m_appearance.selectionForeground.alpha() > 0;
    for (const auto &span : links) {
        auto index = span.start;
        while (index < span.end) {
            const int row = index / cols;
            const int col = index % cols;
            const auto selected = [this, useSelectionColor, row](int column) {
                return useSelectionColor && isCellSelected(row, column);
            };
            const bool useSelection = selected(col);
            const auto rowEnd = qMin(span.end, qsizetype(row + 1) * cols);
            do {
                ++index;
            } while (index < rowEnd && selected(index % cols) == useSelection);
            const QRect first = cellRect(row, col);
            const QRect last = cellRect(row, (index - 1) % cols);
            painter.setPen(useSelection ? m_appearance.selectionForeground : linkColor);
            painter.drawLine(first.left(), first.bottom(), last.right(), last.bottom());
        }
    }

    // Cell grid overlay (drawn on top of cell backgrounds, under selection/cursor)
    if (m_showCellGrid) {
        renderCellGrid(painter);
    }

    // Cursor rendering handled by overlay widget when enabled

    // Render selection border (outer rectangle only)
    if (hasSelection()) {
        renderSelectionBorder(painter);
    }

    // Hotspot underlines
    if (m_hotspotDetector.isEnabled() && !isViewingHistory()) {
        renderHotspots(painter);
    }

    // Cursor rules overlay (dashed crosshair aligned with cursor cell)
    if (m_showCursorRules && !isViewingHistory()) {
        renderCursorRules(painter);
    }

    // Graphics display mode indicator: the 5292 Model 2 shows a blue uppercase G
    // at the bottom of the screen while it is in graphics display mode.
    if (graphicsVisible) {
        painter.setFont(m_font);
        painter.setPen(QColor(0, 0, 255));
        painter.drawText(cellRect(rows - 1, 0), Qt::AlignCenter, QStringLiteral("G"));
    }

    // Do not emit cursor notifications from paint path to avoid repaint loops.
    painter.restore();
}

/**
 * @brief Renders a single screen cell (background, overlays, text, column separator).
 * @param painter Painter in widget coordinates (after screen offset).
 * @param row Cell row.
 * @param col Cell column.
 * @param cell Cell data (character, attributes).
 *
 * Handles color scheme, reverse video, field protection/input overlays, selection,
 * non-display (password) fields, match-replace overlay, blink, and column separator.
 */
void Q5250ScreenWidget::renderCell(QPainter &painter, int row, int col, const ScreenCell &cell, bool isLink) {
    QRect cellRect = this->cellRect(row, col);

    // Get colors based on attributes
    QColor bgColor = m_appearance.background;
    QColor fgColor = m_appearance.foreground;

    // Apply color from cell attributes
    uint8_t colorCode = cell.attributes.color;
    if (colorCode < m_appearance.colors.size() && m_appearance.colors.size() > 0) {
        fgColor = m_appearance.colors[colorCode];
    } else {
        fgColor = m_appearance.foreground;
    }

    // The full screen background and any GDDM graphics have already been
    // drawn. Reverse-video cells paint their own background above those layers.
    if (cell.attributes.reverse && !cell.attributes.nonDisplay) {
        qSwap(bgColor, fgColor);
        painter.fillRect(cellRect, bgColor);
    }
    if (isLink)
        fgColor = getColorForCode(9);

    // Field protection overlay
    if (m_showFieldProtection) {
        if (cell.attributes.protected_field) {
            painter.fillRect(cellRect, QColor(255, 0, 0, 64));   // Light red 25%
        } else {
            painter.fillRect(cellRect, QColor(0, 255, 0, 64));   // Light green 25%
        }
    }

    // Input fields overlay
    if (!isViewingHistory() && m_showInputFields && m_screenBuffer->isInField(row, col)) {
        painter.fillRect(cellRect, m_appearance.fieldIndicator);
    }

    // Selection overlay: fill with selection background and override text color
    const bool cellSelected = hasSelection() && isCellSelected(row, col);
    if (cellSelected) {
        painter.fillRect(cellRect, m_appearance.selectionBackground);
        // Only override the text color when the selection FG is fully opaque;
        // a transparent selection FG (alpha 0) means "keep the original color".
        if (m_appearance.selectionForeground.alpha() > 0) {
            fgColor = m_appearance.selectionForeground;
        }
    }

    // Non-display fields: draw background only, no text (e.g. password fields)
    if (cell.attributes.nonDisplay) {
        return;
    }

    // Null bytes (0x00) render as a space so underline/colSep still draw
    QChar ch;
    if (!isViewingHistory() && m_matchReplace && m_matchReplace->isEnabled() &&
        m_matchReplace->hasOverlay(row, col)) {
        ch = m_matchReplace->overlayChar(row, col);
    } else {
        // The session's own page: an MCP screenshot paints a background
        // tab too (#481)
        ch = cell.character == 0x1C ? QChar('*')
            : cell.character == 0x00 || cell.character == 0x1E ? QChar(' ')
            : displayedCodePage().toUnicode(cell.character);
    }

    painter.setPen(fgColor);

    // Underline is drawn as a contiguous line in renderScreen(), not per-cell

    // Skip text when blinking is active and the blink state is "off"
    if (cell.attributes.blink && !m_blinkTextState) {
        return;
    }

    // Draw text
    painter.drawText(cellRect, Qt::AlignCenter, ch);

    // Column separator: vertical line on left edge of cell
    if (m_appearance.columnSeparatorEnabled && cell.attributes.colSep) {
        // DPI-aware pen width so separators remain visible on high-DPI
        qreal penW = qMax(1.0, devicePixelRatioF());
        QPen colSepPen;
        switch (m_appearance.columnSeparatorStyle) {
        case ui::themes::TerminalTheme::Dotted:
            colSepPen = QPen(m_appearance.columnSeparatorColor, penW, Qt::DotLine);
            break;
        case ui::themes::TerminalTheme::Dimmed: {
            QColor dimmed = m_appearance.columnSeparatorColor;
            dimmed.setAlpha(dimmed.alpha() / 2);
            colSepPen = QPen(dimmed, penW, Qt::SolidLine);
            break;
        }
        case ui::themes::TerminalTheme::Solid:
        default:
            colSepPen = QPen(m_appearance.columnSeparatorColor, penW, Qt::SolidLine);
            break;
        }
        painter.setPen(colSepPen);
        painter.drawLine(cellRect.left(), cellRect.top(), cellRect.left(), cellRect.bottom());
    }
}

/**
 * Resolve a QColor for the given 5250 color code using the current scheme.
 * Falls back to the default foreground color when out of range.
 */
QColor Q5250ScreenWidget::getColorForCode(uint8_t colorCode) const {
    if (colorCode < m_appearance.colors.size()) {
        return m_appearance.colors[colorCode];
    }
    return m_appearance.foreground;
}

/**
 * Calculate the translation offset to center the screen within the widget.
 * Offsets are clamped to non-negative values.
 */
QPoint Q5250ScreenWidget::screenOffset(QSize pixelSize) const {
    if (!m_screenBuffer) {
        return QPoint(0, 0);
    }

    // In Wide mode the grid fills the widget - no offset needed
    if (m_appearance.gridMode == ui::themes::TerminalTheme::Wide) {
        return QPoint(0, 0);
    }

    // Use floating-point cell dimensions for precise centering
    int screenWidth = qRound(m_cellWidthF * displayedGridSize().width());

    const QSize widgetSize = pixelSize.isValid() ? pixelSize : size();
    int offsetX = (widgetSize.width() - screenWidth) / 2;

    // Clamp to non-negative; if widget is smaller than grid, anchor left
    if (offsetX < 0) offsetX = 0;

    // Anchor grid to top so there is no gap between the last row and the hrule
    return QPoint(offsetX, 0);
}

/**
 * Convert a widget-space position to a screen cell coordinate.
 * Returns (-1,-1) if the position falls outside the screen area.
 */
QPoint Q5250ScreenWidget::screenToCell(const QPoint &screenPos) const {
    if (!m_screenBuffer) {
        return QPoint(-1, -1);
    }

    const QPoint pixel = screenPos - screenOffset();

    // Find the last rounded boundary at or before the pixel. Match cellRect()
    // exactly, including cells whose next boundary rounds down.
    const auto cellAtPixel = [](int coordinate, qreal size, int count) {
        if (coordinate < 0 || size <= 0 || coordinate >= qRound(count * size))
            return -1;

        int low = 0;
        int high = count;
        while (high - low > 1) {
            const int mid = low + (high - low) / 2;
            if (coordinate < qRound(mid * size))
                high = mid;
            else
                low = mid;
        }
        return low;
    };

    const QSize grid = displayedGridSize();
    const int col = cellAtPixel(pixel.x(), m_cellWidthF, grid.width());
    const int row = cellAtPixel(pixel.y(), m_cellHeightF, grid.height());
    return col < 0 || row < 0 ? QPoint(-1, -1) : QPoint(col, row);
}

/**
 * @brief Draws dashed crosshair lines aligned with the cursor cell (vertical and horizontal).
 * @param painter Painter in translated screen coordinates.
 *
 * No-op if there is no screen buffer or cursor is out of range.
 */
void Q5250ScreenWidget::renderCursorRules(QPainter &painter) {
    if (!m_screenBuffer) {
        return;
    }
    const QPoint cursorPos = m_screenBuffer->cursorPosition(); // (row, col) but our functions expect (row,col)
    const int row = cursorPos.y();
    const int col = cursorPos.x();
    if (row < 0 || col < 0 || row >= m_screenBuffer->rows() || col >= m_screenBuffer->cols()) {
        return;
    }

    // Screen dimensions in painter's translated space
    const int screenWidth = m_cellSize.width() * m_screenBuffer->cols();
    const int screenHeight = m_cellSize.height() * m_screenBuffer->rows();

    const QRect cell = cellRect(row, col);
    // Vertical line on the left edge of the cursor cell, spanning full screen height
    const int vx = cell.left();
    // Horizontal line on the bottom edge of the cursor cell, spanning full screen width
    const int hy = cell.bottom();

    QPen pen(m_appearance.colors[10]);
    pen.setStyle(Qt::DashLine);
    pen.setWidth(1);
    painter.save();
    painter.setPen(pen);
    // Top to bottom
    painter.drawLine(vx, 0, vx, screenHeight);
    // Right to left (draw full width; direction doesn't matter visually)
    painter.drawLine(screenWidth, hy, 0, hy);
    painter.restore();
}

/**
 * @brief Draws a grid overlay over all cell boundaries (row and column lines).
 * @param painter Painter in translated screen coordinates.
 *
 * No-op if there is no screen buffer.
 */
void Q5250ScreenWidget::renderCellGrid(QPainter &painter) {
    if (!m_screenBuffer) {
        return;
    }

    const QSize grid = displayedGridSize();
    const int rows = grid.height();
    const int cols = grid.width();

    int screenWidth = qRound(m_cellWidthF * cols);
    int screenHeight = qRound(m_cellHeightF * rows);

    QPen pen(m_appearance.cellGridColor);
    pen.setWidth(1);
    painter.save();
    painter.setPen(pen);

    // Horizontal lines (row boundaries)
    for (int row = 0; row <= rows; ++row) {
        int y = qRound(row * m_cellHeightF);
        painter.drawLine(0, y, screenWidth, y);
    }

    // Vertical lines (column boundaries)
    for (int col = 0; col <= cols; ++col) {
        int x = qRound(col * m_cellWidthF);
        painter.drawLine(x, 0, x, screenHeight);
    }

    painter.restore();
}

// Background image rendering moved to QBackgroundImageWidget (applied at tab level)
// CRT effect rendering moved to QCRTOverlayWidget (applied at tab level)

/**
 * @brief Enables or disables the cursor rules (crosshair) overlay.
 * @param enabled true to show, false to hide.
 */
void Q5250ScreenWidget::setShowCursorRules(bool enabled) {
    if (m_showCursorRules == enabled) {
        return;
    }
    m_showCursorRules = enabled;
    update();
}

/**
 * @brief Toggles the cursor rules overlay on or off.
 */
void Q5250ScreenWidget::toggleCursorRules() {
    m_showCursorRules = !m_showCursorRules;
    update();
}

/**
 * @brief Enables or disables the field protection overlay (red/green tint per cell).
 * @param enabled true to show, false to hide.
 */
void Q5250ScreenWidget::setShowFieldProtection(bool enabled) {
    if (m_showFieldProtection == enabled) {
        return;
    }
    m_showFieldProtection = enabled;
    update();
}

/**
 * @brief Toggles the field protection overlay on or off.
 */
void Q5250ScreenWidget::toggleFieldProtection() {
    m_showFieldProtection = !m_showFieldProtection;
    update();
}

/**
 * @brief Enables or disables the input-fields overlay (highlights editable fields).
 * @param enabled true to show, false to hide.
 */
void Q5250ScreenWidget::setShowInputFields(bool enabled) {
    if (m_showInputFields == enabled) {
        return;
    }
    m_showInputFields = enabled;
    update();
}

/**
 * @brief Toggles the input fields overlay on or off.
 */
void Q5250ScreenWidget::toggleInputFields() {
    m_showInputFields = !m_showInputFields;
    update();
}

/**
 * @brief Enables or disables the cell grid overlay (lines between cells).
 * @param enabled true to show, false to hide.
 */
void Q5250ScreenWidget::setShowCellGrid(bool enabled) {
    if (m_showCellGrid == enabled) {
        return;
    }
    m_showCellGrid = enabled;
    update();
}

/**
 * @brief Toggles the cell grid overlay on or off.
 */
void Q5250ScreenWidget::toggleCellGrid() {
    m_showCellGrid = !m_showCellGrid;
    update();
}

// --- Hotspots ---

/**
 * @brief Enables or disables hotspot detection and underlines.
 * @param enabled true to detect and draw hotspots; false clears the list and hides underlines.
 */
void Q5250ScreenWidget::setHotspotsEnabled(bool enabled) {
    m_hotspotDetector.setEnabled(enabled);
    if (enabled) refreshHotspots();
    else {
        m_hotspots.clear();
        updateHoverCursor();
    }
    update();
}

/**
 * @brief Toggles hotspot detection and display on or off.
 */
void Q5250ScreenWidget::toggleHotspots() {
    setHotspotsEnabled(!m_hotspotDetector.isEnabled());
}

/**
 * @brief Re-scans the screen buffer and updates the list of detected hotspots.
 *
 * No-op if hotspots are disabled or there is no screen buffer.
 */
void Q5250ScreenWidget::refreshHotspots() {
    if (!m_hotspotDetector.isEnabled() || !m_screenBuffer) {
        m_hotspots.clear();
        return;
    }
    int rows = m_screenBuffer->rows();
    int cols = m_screenBuffer->cols();
    QVector<QChar> text(rows * cols);
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < cols; ++c)
            text[r * cols + c] = m_codePage.toUnicode(m_screenBuffer->displayedCharacter(r, c));
    m_hotspots = m_hotspotDetector.detect(text, rows, cols);
    updateHoverCursor();
}

void Q5250ScreenWidget::setLinksEnabled(bool enabled) {
    if (m_linksEnabled == enabled)
        return;
    m_linksEnabled = enabled;
    if (enabled) {
        qApp->installEventFilter(this);
        m_hoverControl = QApplication::keyboardModifiers().testFlag(Qt::ControlModifier);
    } else {
        qApp->removeEventFilter(this);
        m_linkPressCell = QPoint(-1, -1);
        m_pressedLink.clear();
    }
    updateHoverCursor();
    update();
}

QVector<Q5250ScreenWidget::ScreenLink> Q5250ScreenWidget::detectLinks(const ScreenBuffer &buffer) const {
    // Consecutive screen cells remain consecutive at the right margin. A
    // non-display cell breaks a candidate without exposing the underlying byte.
    const int cols = buffer.cols();
    QString text(buffer.rows() * cols, QLatin1Char(' '));
    for (int row = 0; row < buffer.rows(); ++row) {
        for (int col = 0; col < cols; ++col) {
            if (!buffer.cell(row, col).attributes.nonDisplay)
                text[row * cols + col] = displayedCodePage().toUnicode(buffer.displayedCharacter(row, col));
        }
    }

    static const QRegularExpression urlPattern(
        QStringLiteral(R"((?:https?|ftp)://[a-z0-9._~:/?#\[\]@!$&'()*+,;=%-]+)"),
        QRegularExpression::CaseInsensitiveOption);
    QVector<ScreenLink> links;
    auto matches = urlPattern.globalMatch(text);
    while (matches.hasNext()) {
        const auto match = matches.next();
        const QUrl url(match.captured(), QUrl::StrictMode);
        if (url.isValid() && !url.host().isEmpty())
            links.append(ScreenLink{match.capturedStart(), match.capturedEnd(), url});
    }
    return links;
}

QUrl Q5250ScreenWidget::linkAt(const QPoint &cell) {
    if (!m_linksEnabled || cell.x() < 0 || cell.y() < 0)
        return {};
    const auto *buffer = displayedBuffer();
    const qsizetype index = cell.y() * buffer->cols() + cell.x();
    for (const auto &link : detectLinks(*buffer)) {
        if (index >= link.start && index < link.end)
            return link.url;
    }
    return {};
}

/**
 * @brief Draws dashed underlines for each detected hotspot.
 * @param painter Painter in translated screen coordinates.
 *
 * No-op if the hotspot list is empty.
 */
void Q5250ScreenWidget::renderHotspots(QPainter &painter) {
    if (m_hotspots.isEmpty()) return;

    QPen pen(QColor(0, 180, 255, 180));
    pen.setWidth(1);
    pen.setStyle(Qt::DashLine);
    painter.setPen(pen);

    for (const auto &h : m_hotspots) {
        QRect start = cellRect(h.row, h.startCol);
        QRect end = cellRect(h.row, h.endCol);
        int y = end.bottom();
        painter.drawLine(start.left(), y, end.right(), y);
    }
}

// --- Screen History ---

static bool samePresentationCell(const ScreenCell &left, const ScreenCell &right) {
    const auto &a = left.attributes;
    const auto &b = right.attributes;
    return a.nonDisplay == b.nonDisplay && (a.nonDisplay || left.character == right.character) &&
        a.color == b.color && a.reverse == b.reverse && a.blink == b.blink &&
        a.underline == b.underline && a.protected_field == b.protected_field && a.colSep == b.colSep;
}

void Q5250ScreenWidget::beginHostScreenUpdate() {
    hideOperatorErrorLine();
    m_hostScreenUpdateInProgress = true;
    rememberHostScreen();
}

void Q5250ScreenWidget::rememberHostScreen() {
    m_hostComparisonGrid = QSize(m_screenBuffer->cols(), m_screenBuffer->rows());
    m_hostComparisonCells = m_screenBuffer->cells();
    m_hostComparisonGraphics = m_gddmGraphicsVisible ? m_gddmGraphicsPlane : QImage();
}

void Q5250ScreenWidget::notifyTerminalStateChanged() {
    if (m_hostScreenUpdateInProgress) {
        m_hostTerminalStateChangePending = true;
        return;
    }
    emit terminalStateChanged();
}

void Q5250ScreenWidget::finishHostScreenRecord() {
    if (!m_hostScreenUpdateInProgress)
        return;
    captureHostScreen();
    publishPendingHostChanges();
    // Synchronous observers can change the screen. The next record should
    // compare against what is on screen after those observers return.
    rememberHostScreen();
}

void Q5250ScreenWidget::publishPendingHostChanges() {
    const bool terminalChanged = std::exchange(m_hostTerminalStateChangePending, false);
    const bool screenChanged = std::exchange(m_hostScreenChangePending, false);
    if (terminalChanged)
        emit terminalStateChanged();
    if (screenChanged)
        emit screenContentsChanged();
}

void Q5250ScreenWidget::captureHostScreen() {
    const QSize grid(m_screenBuffer->cols(), m_screenBuffer->rows());
    const auto &cells = m_screenBuffer->cells();
    const QImage graphics = m_gddmGraphicsVisible ? m_gddmGraphicsPlane : QImage();
    // Compare the presentation immediately before and after the host record.
    // Previously typed text can already differ from the latest snapshot.
    const bool changed = grid != m_hostComparisonGrid || graphics != m_hostComparisonGraphics ||
        (cells.constData() != m_hostComparisonCells.constData() &&
         !std::equal(cells.cbegin(), cells.cend(), m_hostComparisonCells.cbegin(), samePresentationCell));
    if (changed) {
        pushScreenToHistory();
        emit hostPresentationChanged();
    }
}

void Q5250ScreenWidget::endHostScreenUpdate(bool captureFinalScreen) {
    if (captureFinalScreen)
        finishHostScreenRecord();
    m_hostScreenUpdateInProgress = false;
    m_hostComparisonCells.clear();
    m_hostComparisonGraphics = {};
    publishPendingHostChanges();
    showOperatorErrorLine();
}

/**
 * @brief Pushes the current screen contents and cursor position onto the history stack.
 *
 * No-op if there is no screen buffer. Used for scrollback / screen history.
 */
void Q5250ScreenWidget::pushScreenToHistory() {
    if (!m_screenBuffer) return;
    core::ScreenSnapshot snap;
    snap.timestamp = QDateTime::currentDateTime();
    snap.rows = m_screenBuffer->rows();
    snap.cols = m_screenBuffer->cols();
    QPoint cur = m_screenBuffer->cursorPosition();
    snap.cursorRow = cur.y();
    snap.cursorCol = cur.x();
    snap.codePage = m_codePage.id();

    // Serialize screen text as UTF-8
    QString text;
    text.reserve(snap.rows * snap.cols);
    for (int r = 0; r < snap.rows; ++r)
        for (int c = 0; c < snap.cols; ++c)
            text.append(m_codePage.toUnicode(m_screenBuffer->displayedCharacter(r, c)));
    snap.cellData = text.toUtf8();
    if (m_gddmGraphicsVisible)
        snap.graphicsPlane = m_gddmGraphicsPlane;
    static_assert(std::is_trivially_copyable_v<ScreenCell> && alignof(ScreenCell) == 1);
    snap.rawCells.resize(qsizetype(snap.rows) * snap.cols * qsizetype(sizeof(ScreenCell)));
    auto *raw = reinterpret_cast<ScreenCell *>(snap.rawCells.data());
    for (int r = 0; r < snap.rows; ++r)
        for (int c = 0; c < snap.cols; ++c)
        {
            // Kept as the screen shows it: a hidden (password) character is
            // not stored, only its blank
            ScreenCell cell = m_screenBuffer->cell(r, c);
            cell.character = m_screenBuffer->displayedCharacter(r, c);
            raw[r * snap.cols + c] = cell;
        }
    const bool previouslyRecorded = m_latestSnapshotIsLive;
    m_latestSnapshotIsLive = true;
    if (!m_screenHistory.isEmpty()) {
        const auto &previous = m_screenHistory.at(0);
        if (previous.rows == snap.rows && previous.cols == snap.cols &&
            previous.cellData == snap.cellData && previous.rawCells.size() == snap.rawCells.size() &&
            previous.graphicsPlane == snap.graphicsPlane) {
            const auto *old = reinterpret_cast<const ScreenCell *>(previous.rawCells.constData());
            // Compare named presentation attributes without reading bitfield padding.
            if (std::equal(raw, raw + snap.rows * snap.cols, old, samePresentationCell)) {
                if (!previouslyRecorded)
                    notifyHistoryViewChanged();
                return;
            }
        }
    }

    // At full depth the push drops the oldest snapshot
    const bool viewedDropped = isViewingHistory() &&
                               m_screenHistory.count() >= m_screenHistory.maxDepth() &&
                               m_historyIndex == m_screenHistory.count() - 1;
    m_screenHistory.push(snap);
    emit displayedScreenRecorded(text, snap.rows, snap.cols);

    // Index 0 is the newest snapshot: keep showing the screen being viewed,
    // or return to the live screen when that screen left the history
    if (viewedDropped) {
        exitHistoryView();
        return;
    }
    if (isViewingHistory())
        ++m_historyIndex;
    notifyHistoryViewChanged();
}

int Q5250ScreenWidget::firstBrowsableHistoryIndex() const {
    return m_latestSnapshotIsLive && !m_screenHistory.isEmpty() ? 1 : 0;
}

bool Q5250ScreenWidget::canBrowseHistoryBack() const {
    const int next = isViewingHistory() ? m_historyIndex + 1 : firstBrowsableHistoryIndex();
    return next < m_screenHistory.count();
}

void Q5250ScreenWidget::historyBack() {
    viewHistoryScreen(isViewingHistory() ? m_historyIndex + 1 : firstBrowsableHistoryIndex());
}

void Q5250ScreenWidget::historyForward() {
    if (!isViewingHistory())
        return;
    if (m_historyIndex <= firstBrowsableHistoryIndex())
        exitHistoryView();
    else
        viewHistoryScreen(m_historyIndex - 1);
}

bool Q5250ScreenWidget::importHistoryJson(const QString &path, QString &error) {
    if (!m_screenHistory.importJson(path, error))
        return false;
    m_latestSnapshotIsLive = false;
    exitHistoryView();
    return true;
}

void Q5250ScreenWidget::invalidateLiveHistorySnapshot() {
    if (!m_latestSnapshotIsLive)
        return;
    m_latestSnapshotIsLive = false;
    notifyHistoryViewChanged();
}

void Q5250ScreenWidget::notifyHistoryViewChanged() {
    const int first = firstBrowsableHistoryIndex();
    if (!isViewingHistory()) {
        emit historyViewChanged(-1, m_screenHistory.count() - first);
        return;
    }

    // The footer counts only the screens available from History Back.
    const int offset = qMin(first, m_historyIndex);
    emit historyViewChanged(m_historyIndex - offset, m_screenHistory.count() - offset);
}

/**
 * @brief Switches the display to a historical screen from the history stack.
 * @param index Index into the history (0 = most recent). Ignored if out of range.
 *
 * Updates the history footer and repaints.
 */
void Q5250ScreenWidget::viewHistoryScreen(int index) {
    if (index < 0 || index >= m_screenHistory.count()) return;
    m_historyIndex = index;
    const auto codePage = m_screenHistory.at(index).codePage;
    if (!m_historyCodePage || m_historyCodePage->id() != codePage)
        m_historyCodePage = std::make_unique<core::CodePage>(codePage);
    calculateCellSize();
    updateHoverCursor();
    updateGeometry();
    updateCursorWidget();
    emit cellSizeChanged();
    notifyHistoryViewChanged();
    update();
}

/**
 * @brief The buffer the screen paints: the snapshot being viewed in history
 * view, otherwise the live screen.
 */
const core::ScreenSnapshot *Q5250ScreenWidget::viewedSnapshot() const {
    if (!isViewingHistory() || m_historyIndex >= m_screenHistory.count())
        return nullptr;
    const core::ScreenSnapshot &snapshot = m_screenHistory.at(m_historyIndex);
    const qsizetype cells = qsizetype(snapshot.rows) * snapshot.cols;
    if (cells <= 0 || snapshot.rawCells.size() != cells * qsizetype(sizeof(ScreenCell)))
        return nullptr;
    return &snapshot;
}

QSize Q5250ScreenWidget::displayedGridSize() const {
    if (const auto *snapshot = viewedSnapshot())
        return QSize(snapshot->cols, snapshot->rows);
    if (m_screenBuffer)
        return QSize(m_screenBuffer->cols(), m_screenBuffer->rows());
    return QSize();
}

const ScreenBuffer *Q5250ScreenWidget::displayedBuffer() {
    const auto *snapshot = viewedSnapshot();
    if (!snapshot)
        return m_screenBuffer;
    const auto &snap = *snapshot;
    if (!m_historyBuffer)
        m_historyBuffer = new ScreenBuffer(snap.rows, snap.cols, this);
    else if (m_historyBuffer->rows() != snap.rows || m_historyBuffer->cols() != snap.cols)
        m_historyBuffer->resize(snap.rows, snap.cols);
    const auto *raw = reinterpret_cast<const ScreenCell *>(snap.rawCells.constData());
    for (int r = 0; r < snap.rows; ++r)
        for (int c = 0; c < snap.cols; ++c)
            m_historyBuffer->cell(r, c) = raw[r * snap.cols + c];
    return m_historyBuffer;
}

/**
 * @brief Returns the display to the live screen (exits history view).
 *
 * Sets history index to -1, emits historyViewChanged(-1, total), and repaints.
 */
void Q5250ScreenWidget::exitHistoryView() {
    m_historyIndex = -1;
    m_historyCodePage.reset();
    calculateCellSize();
    updateHoverCursor();
    updateGeometry();
    updateCursorWidget();
    emit cellSizeChanged();
    notifyHistoryViewChanged();
    update();
}

} // namespace ui::widgets
