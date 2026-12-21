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

#include "core/ebcdic.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include "ui/widgets/Q5250ScreenWidget/screen_buffer.h"
#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QMessageBox>
#include <QMouseEvent>
#include <QScopeGuard>
#include <QtTest/QtTest>

using ui::widgets::KeyboardState;
using ui::widgets::Q5250ScreenWidget;

// Regression tests for issue #359: View > History Back/Forward changed the
// history index and the footer only; the widget kept painting the live
// screen.
class TestHistoryView : public QObject {
    Q_OBJECT

  private slots:
    void init();
    void cleanup();

    void testHistoryViewPaintsSnapshot();
    void testHistoryNavigationSkipsTheLiveScreen();
    void testClearedLiveScreenKeepsNewestHistoryBrowsable();
    void testExitPaintsLiveScreenAgain();
    void testKeyReturnsToLiveScreen();
    void testNewSnapshotKeepsViewedScreen();
    void testModifierKeyStaysInHistory();
    void testCopyTakesViewedScreen();
    void testHistoryKeepsItsOwnGraphicsPlane();
    void testInputRefusedWhileViewing();
    void testClickDoesNotMoveLiveCursor();
    void testClickUsesRenderedCellBounds();
    void testWideSnapshotFitsAndCanBeSelected();
    void testDroppedSnapshotReturnsToLiveScreen();
    void testWrappedLinksUseViewedScreenAndStayOutOfCaptures();
    void recordOpenedUrl(const QUrl &url) { m_openedUrls.append(url); }

  private:
    void drawScreen(const QString &text);
    QImage paint();

    Q5250ScreenWidget *m_widget = nullptr;
    QList<QUrl> m_openedUrls;
};

void TestHistoryView::init() {
    m_widget = new Q5250ScreenWidget();
    m_widget->setScreenSize(24, 80);
    m_widget->resize(640, 384);
    m_widget->setKeyboardState(KeyboardState::Unlocked);
    m_widget->screenHistory()->clear();
}

void TestHistoryView::cleanup() {
    delete m_widget;
    m_widget = nullptr;
}

// Render one host presentation without a network connection.
void TestHistoryView::drawScreen(const QString &text) {
    auto *buf = m_widget->screenBuffer();
    const int before = m_widget->screenHistory()->count();
    m_widget->beginHostScreenUpdate();
    buf->clear();
    buf->setCursorVisible(false);
    for (int i = 0; i < text.size(); ++i)
        buf->writeChar(0, i, core::EBCDIC::charToEBCDIC(text[i]));
    m_widget->endHostScreenUpdate();
    QCOMPARE(m_widget->screenHistory()->count(), before + 1);
}

QImage TestHistoryView::paint() {
    return m_widget->grab().toImage();
}

void TestHistoryView::testHistoryViewPaintsSnapshot() {
    drawScreen(QStringLiteral("FIRST SCREEN"));
    const QImage first = paint();
    drawScreen(QStringLiteral("SECOND SCREEN"));
    const QImage second = paint();
    QVERIFY(first != second);

    m_widget->viewHistoryScreen(1); // index 0 is the newest snapshot
    QCOMPARE(paint(), first);
}

void TestHistoryView::testHistoryNavigationSkipsTheLiveScreen() {
    drawScreen("FIRST SCREEN");
    const auto first = paint();
    m_widget->historyBack();
    QVERIFY(!m_widget->isViewingHistory());

    drawScreen("SECOND SCREEN");
    const auto second = paint();
    drawScreen("THIRD SCREEN");
    const auto live = paint();
    QSignalSpy footer(m_widget, &Q5250ScreenWidget::historyViewChanged);

    m_widget->historyBack();
    QCOMPARE(paint(), second);
    QCOMPARE(footer.last().at(0).toInt(), 0);
    QCOMPARE(footer.last().at(1).toInt(), 2);

    m_widget->historyBack();
    QCOMPARE(paint(), first);
    m_widget->historyBack();
    QCOMPARE(paint(), first);
    m_widget->historyForward();
    QCOMPARE(paint(), second);
    m_widget->historyForward();
    QVERIFY(!m_widget->isViewingHistory());
    QCOMPARE(paint(), live);
}

void TestHistoryView::testClearedLiveScreenKeepsNewestHistoryBrowsable() {
    drawScreen("LAST HOST SCREEN");
    const auto lastHostScreen = paint();
    m_widget->screenBuffer()->clear();
    m_widget->invalidateLiveHistorySnapshot();
    const auto cleared = paint();

    m_widget->historyBack();
    QCOMPARE(paint(), lastHostScreen);
    m_widget->historyForward();
    QVERIFY(!m_widget->isViewingHistory());
    QCOMPARE(paint(), cleared);
}

void TestHistoryView::testExitPaintsLiveScreenAgain() {
    drawScreen(QStringLiteral("FIRST SCREEN"));
    drawScreen(QStringLiteral("SECOND SCREEN"));
    const QImage live = paint();
    m_widget->viewHistoryScreen(1);
    QVERIFY(paint() != live);
    m_widget->exitHistoryView();
    QCOMPARE(paint(), live);
}

void TestHistoryView::testKeyReturnsToLiveScreen() {
    m_widget->screenBuffer()->setField(5, 10, 5, false);
    drawScreen(QStringLiteral("FIRST SCREEN"));
    m_widget->screenBuffer()->setField(5, 10, 5, false);
    m_widget->moveCursor(5, 10);
    m_widget->viewHistoryScreen(0);
    QTest::keyClick(m_widget, Qt::Key_A);
    QVERIFY(!m_widget->isViewingHistory());
    // The key only left history view; it typed nothing
    QCOMPARE(int(m_widget->screenBuffer()->character(5, 10)), 0x40);
}

void TestHistoryView::testNewSnapshotKeepsViewedScreen() {
    drawScreen(QStringLiteral("FIRST SCREEN"));
    const QImage first = paint();
    drawScreen(QStringLiteral("SECOND SCREEN"));
    m_widget->viewHistoryScreen(1);
    // The host draws another screen while the user looks at history
    drawScreen(QStringLiteral("THIRD SCREEN"));
    QCOMPARE(m_widget->historyIndex(), 2);
    QCOMPARE(paint(), first);
}

void TestHistoryView::testModifierKeyStaysInHistory() {
    drawScreen(QStringLiteral("FIRST SCREEN"));
    m_widget->viewHistoryScreen(0);
    QTest::keyPress(m_widget, Qt::Key_Control);
    QTest::keyRelease(m_widget, Qt::Key_Control);
    QTest::keyPress(m_widget, Qt::Key_Alt);
    QTest::keyRelease(m_widget, Qt::Key_Alt);
    QVERIFY(m_widget->isViewingHistory());
}

void TestHistoryView::testCopyTakesViewedScreen() {
    drawScreen(QStringLiteral("FIRST SCREEN"));
    drawScreen(QStringLiteral("SECOND SCREEN"));
    m_widget->viewHistoryScreen(1);
    m_widget->selectAll();
    QTest::keyClick(m_widget, Qt::Key_C, Qt::ControlModifier);
    QVERIFY(m_widget->isViewingHistory());
    const QString copied = QApplication::clipboard()->text();
    QVERIFY2(copied.startsWith(QStringLiteral("FIRST SCREEN")), qPrintable(copied.left(20)));
}

void TestHistoryView::testHistoryKeepsItsOwnGraphicsPlane() {
    drawScreen("SAME TEXT");
    const auto textOnly = paint();
    auto *history = m_widget->screenHistory();

    QImage plane(64, 32, QImage::Format_RGB32);
    plane.fill(Qt::red);
    m_widget->beginHostScreenUpdate();
    m_widget->setGddmGraphicsPlane(plane, true);
    m_widget->endHostScreenUpdate();
    QCOMPARE(history->count(), 2);
    const auto red = paint();
    QVERIFY(red != textOnly);

    plane.fill(Qt::blue);
    m_widget->beginHostScreenUpdate();
    m_widget->setGddmGraphicsPlane(plane, true);
    m_widget->endHostScreenUpdate();
    QCOMPARE(history->count(), 3);
    const auto blue = paint();
    QVERIFY(blue != red);

    m_widget->viewHistoryScreen(1);
    QCOMPARE(paint(), red);
    m_widget->viewHistoryScreen(2);
    QCOMPARE(paint(), textOnly);
    m_widget->exitHistoryView();
    QCOMPARE(paint(), blue);
}

void TestHistoryView::testInputRefusedWhileViewing() {
    // Hotspots, the virtual keyboard and paste ask acceptsInput() first
    drawScreen(QStringLiteral("FIRST SCREEN"));
    QVERIFY(m_widget->acceptsInput(core::MappedAction::Enter));
    m_widget->viewHistoryScreen(0);
    QVERIFY(!m_widget->acceptsInput(core::MappedAction::Enter));
    QVERIFY(!m_widget->acceptsInput(core::MappedAction::None));
}

void TestHistoryView::testWrappedLinksUseViewedScreenAndStayOutOfCaptures() {
    m_widget->setGridMode(ui::themes::TerminalTheme::Wide);
    m_widget->setHotspotsEnabled(false);
    m_widget->setCursorEnabled(false);
    m_widget->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_widget));
    auto *buffer = m_widget->screenBuffer();
    const QString text = QString(64, ' ') + "HTTPS://example." + "test/itemSECRET";
    m_widget->beginHostScreenUpdate();
    for (int i = 0; i < text.size(); ++i)
        buffer->writeChar(i / 80, i % 80, core::EBCDIC::charToEBCDIC(text[i]));
    buffer->cell(1, 9).attributes.nonDisplay = true;
    m_widget->endHostScreenUpdate();

    const auto plain = paint();
    const auto plainPrint = m_widget->compositeScreenImage();
    const auto plainSized = m_widget->compositeScreenImage(QSize(840, 492));
    const auto plainScreenshot = m_widget->grabSessionImage(*m_widget).toImage();
    QVERIFY(!m_widget->linksEnabled());
    m_widget->setLinksEnabled(true);
    const auto highlighted = paint();
    QVERIFY(highlighted != plain);
    const qreal rowHeight = m_widget->cellHeightF();
    const qreal imageRowHeight = rowHeight * highlighted.devicePixelRatio();
    const int firstRowEnd = qRound(imageRowHeight);
    const int secondRowEnd = qRound(2 * imageRowHeight);
    const QRect firstRow(0, 0, highlighted.width(), firstRowEnd);
    const QRect secondRow(0, firstRowEnd, highlighted.width(), secondRowEnd - firstRowEnd);
    QVERIFY(highlighted.copy(firstRow) != plain.copy(firstRow));
    QVERIFY(highlighted.copy(secondRow) != plain.copy(secondRow));
    QCOMPARE(m_widget->compositeScreenImage(), plainPrint);
    QCOMPARE(m_widget->compositeScreenImage(QSize(840, 492)), plainSized);
    QCOMPARE(m_widget->grabSessionImage(*m_widget).toImage(), plainScreenshot);

    const QPoint wrappedCell(qRound(m_widget->cellWidthF() * 2.5), qRound(rowHeight * 1.5));
    QMouseEvent move(QEvent::MouseMove, wrappedCell, m_widget->mapToGlobal(wrappedCell),
                     Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(m_widget, &move);
    QCOMPARE(m_widget->cursor().shape(), Qt::ArrowCursor);
    QTest::keyPress(m_widget, Qt::Key_Control);
    QCOMPARE(m_widget->cursor().shape(), Qt::PointingHandCursor);
    QTest::keyRelease(m_widget, Qt::Key_Control);
    QCOMPARE(m_widget->cursor().shape(), Qt::ArrowCursor);

    m_openedUrls.clear();
    QDesktopServices::setUrlHandler("https", this, "recordOpenedUrl");
    const auto urlHandler = qScopeGuard([] { QDesktopServices::unsetUrlHandler("https"); });
    bool sawConfirmation = false;
    QTimer confirmation;
    confirmation.setSingleShot(true);
    connect(&confirmation, &QTimer::timeout, m_widget, [&] {
        auto *prompt = m_widget->findChild<QMessageBox *>();
        if (prompt) {
            sawConfirmation = prompt->text() == "https://example.test/item";
            prompt->done(QMessageBox::Cancel);
        }
    });
    const bool nativeDialogsDisabled = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    const auto restoreDialogs = qScopeGuard([nativeDialogsDisabled] {
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, nativeDialogsDisabled);
    });
    confirmation.start(0);
    QTest::mouseClick(m_widget, Qt::LeftButton, Qt::ControlModifier, wrappedCell);
    QVERIFY(sawConfirmation);
    QVERIFY(m_openedUrls.isEmpty());

    drawScreen("NEW LIVE SCREEN");
    m_widget->viewHistoryScreen(1);
    m_widget->setReadOnly(true);
    m_widget->setLinkOpenConfirm(false);
    const auto history = paint();
    QVERIFY(history != plain);
    const QSignalSpy input(m_widget, &Q5250ScreenWidget::inputReady);
    const auto cursorBefore = buffer->cursorPosition();
    QTest::mouseClick(m_widget, Qt::LeftButton, Qt::NoModifier, wrappedCell);
    QVERIFY(m_openedUrls.isEmpty());
    QTest::mouseClick(m_widget, Qt::LeftButton, Qt::ControlModifier, wrappedCell);
    QCOMPARE(m_openedUrls, QList<QUrl>{QUrl("https://example.test/item")});
    QCOMPARE(input.size(), 0);
    QCOMPARE(buffer->cursorPosition(), cursorBefore);
    QCOMPARE(paint(), history);
    QVERIFY(m_widget->isViewingHistory());
}

void TestHistoryView::testClickUsesRenderedCellBounds() {
    using ui::themes::TerminalTheme;
    m_widget->setGridMode(TerminalTheme::Wide);
    m_widget->resize(840, 492);
    m_widget->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_widget));

    // Both axes have fractional dimensions (10.5 px and 20.5 px).
    QTest::mouseClick(m_widget, Qt::LeftButton, Qt::NoModifier, QPoint(801, 413));
    QCOMPARE(m_widget->screenBuffer()->cursorPosition(), QPoint(76, 20));

    // A boundary rounded down still belongs to the cell drawn there.
    m_widget->resize(832, 492);
    QTest::mouseClick(m_widget, Qt::LeftButton, Qt::NoModifier, QPoint(10, 0));
    QCOMPARE(m_widget->screenBuffer()->cursorPosition(), QPoint(1, 0));

    m_widget->resize(1100, 492);
    m_widget->setGridMode(TerminalTheme::Packed);
    const int margin = (m_widget->width() - qRound(80 * m_widget->cellWidthF())) / 2;
    QVERIFY(margin > 0);
    QTest::mouseClick(m_widget, Qt::LeftButton, Qt::NoModifier, QPoint(margin - 1, 30));
    QCOMPARE(m_widget->screenBuffer()->cursorPosition(), QPoint(1, 0));
}

void TestHistoryView::testWideSnapshotFitsAndCanBeSelected() {
    m_widget->setCursorEnabled(false);
    m_widget->setGridMode(ui::themes::TerminalTheme::Wide);
    m_widget->resize(840, 480);
    m_widget->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_widget));

    m_widget->setScreenSize(27, 132);
    drawScreen(QString(130, ' ') + "AB");
    const auto original = paint();
    m_widget->setScreenSize(24, 80);
    drawScreen("LIVE");

    m_widget->viewHistoryScreen(1);
    QCOMPARE(m_widget->cellWidthF(), qreal(840) / 132);
    QCOMPARE(paint(), original);

    const QPoint start(830, 5);
    const QPoint end(838, 5);
    QTest::mousePress(m_widget, Qt::LeftButton, Qt::NoModifier, start);
    QMouseEvent move(QEvent::MouseMove, end, m_widget->mapToGlobal(end),
                     Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(m_widget, &move);
    QTest::mouseRelease(m_widget, Qt::LeftButton, Qt::NoModifier, end);
    m_widget->copySelection();
    QCOMPARE(QApplication::clipboard()->text(), QString("AB"));

    m_widget->exitHistoryView();
    QCOMPARE(m_widget->cellWidthF(), qreal(840) / 80);
}

void TestHistoryView::testClickDoesNotMoveLiveCursor() {
    drawScreen(QStringLiteral("FIRST SCREEN"));
    m_widget->moveCursor(0, 0);
    m_widget->viewHistoryScreen(0);
    m_widget->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_widget));
    QTest::mouseClick(m_widget, Qt::LeftButton, Qt::NoModifier, m_widget->rect().center());
    QCOMPARE(m_widget->screenBuffer()->cursorPosition(), QPoint(0, 0));
}

void TestHistoryView::testDroppedSnapshotReturnsToLiveScreen() {
    m_widget->screenHistory()->setMaxDepth(2);
    drawScreen(QStringLiteral("FIRST SCREEN"));
    drawScreen(QStringLiteral("SECOND SCREEN"));
    m_widget->viewHistoryScreen(1); // the oldest, dropped by the next push
    auto *buf = m_widget->screenBuffer();
    m_widget->beginHostScreenUpdate();
    buf->clear();
    const QString third = QStringLiteral("THIRD SCREEN");
    for (int i = 0; i < third.size(); ++i)
        buf->writeChar(0, i, core::EBCDIC::charToEBCDIC(third[i]));
    m_widget->endHostScreenUpdate();
    QVERIFY(!m_widget->isViewingHistory());
}

QTEST_MAIN(TestHistoryView)
#include "test_history_view.moc"
