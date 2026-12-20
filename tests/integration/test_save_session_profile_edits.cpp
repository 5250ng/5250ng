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

#include "session/config.h"
#include "session/manager.h"
#include "ui/dialogs/session_settings_dialog.h"
#include "ui/dialogs/settings_dialog.h"
#include "ui/main_window.h"
#include "ui/themes/terminal_theme_manager.h"
#include "ui/widgets/QConnectionStatusWidget/QConnectionStatusWidget.h"

#include <QtUiStyle/StyledInputDialog.h>
#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QFile>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QUuid>
#include <QWheelEvent>
#include <QtTest/QtTest>
#include <algorithm>

// Regression tests for issue #348: Session > Save wrote the tab's copy of the
// profile over edits made to the saved profile (Connect dialog, another tab)
// after the tab opened, without telling the user.
class TestSaveSessionProfileEdits : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        // As main() does: Quick Theme applies one of these
        ui::themes::TerminalThemeManager::instance().loadBuiltinThemes();
    }
    void init();
    void cleanup();

    void saveAsksBeforeReplacingEditedProfile();
    void saveAsSameNameAsksOnlyWhenProfileChanged();
    void saveAsChecksForProfileCreatedDuringNamePrompt();
    void saveAsCompletesAfterClosingOriginatingTab();
    void overwriteCompletesAfterClosingOriginatingTab();
    void editBeforeQuickThemeStillAsks();
    void settingsApplyToAllSavesTheme();
    void replayThemeDoesNotChangeSameNamedProfile();
    void terminalZoomFollowsTabAndPersistsOnlyItsPreference();
    // Last: a reopened tab's teardown is still pending when its window goes
    void editBeforeReconnectStillAsks();

  private:
    void save();
    void editProfile();
    QString savedUser() const;

    const QString m_name = QStringLiteral("profile-edits-test");
    QTcpServer *m_server = nullptr;
    int m_connections = 0;
    MainWindow *m_window = nullptr;
    QTimer *m_responder = nullptr;
    QString m_answer;          // button clicked on a Yes/No question
    QStringList m_questions;   // text of each question asked
    QStringList m_promptedNames;
};

void TestSaveSessionProfileEdits::init() {
    m_server = new QTcpServer(this);
    QVERIFY(m_server->listen(QHostAddress::LocalHost, 0));
    m_connections = 0;
    connect(m_server, &QTcpServer::newConnection, this, [this]() {
        while (QTcpSocket *socket = m_server->nextPendingConnection()) {
            ++m_connections;
            socket->write(QByteArray::fromHex("fffb00fffd00fffa1801fff0"));
        }
    });

    session::SessionConfig config;
    config.setName(m_name);
    config.setHostname(QStringLiteral("127.0.0.1"));
    config.setPort(m_server->serverPort());
    config.setUsername(QStringLiteral("ORIGINAL"));
    session::SessionManager mgr;
    QVERIFY(mgr.saveSession(config));

    m_window = new MainWindow();
    m_window->autoConnect(config);
    QTRY_COMPARE_WITH_TIMEOUT(m_connections, 1, 15000);

    // Answer every message box: questions with m_answer, the rest with OK
    m_answer = QStringLiteral("No");
    m_questions.clear();
    m_promptedNames.clear();
    m_responder = new QTimer(this);
    connect(m_responder, &QTimer::timeout, this, [this]() {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal) return;
        const auto buttons = modal->findChildren<QPushButton *>();
        bool isQuestion = false;
        for (QPushButton *b : buttons)
            if (b->text().remove('&') == QStringLiteral("No")) isQuestion = true;
        if (isQuestion) {
            QString text;
            for (QLabel *l : modal->findChildren<QLabel *>()) text += l->text();
            m_questions << text;
        }
        for (QPushButton *b : buttons) {
            const QString t = b->text().remove('&');
            if ((isQuestion && t == m_answer) || (!isQuestion && t == QStringLiteral("OK"))) {
                if (qobject_cast<qt_ui_style::StyledInputDialog *>(modal)) {
                    const auto *name = modal->findChild<QLineEdit *>();
                    m_promptedNames.append(name ? name->text() : QString());
                }
                b->click();
                return;
            }
        }
    });
    m_responder->start(20);
}

void TestSaveSessionProfileEdits::cleanup() {
    m_responder->stop();
    // Let closed tabs finish their deferred teardown before the window goes
    QTest::qWait(200);
    delete m_window;
    m_window = nullptr;
    delete m_responder;
    delete m_server;
    session::SessionManager().deleteSession(m_name);
}

void TestSaveSessionProfileEdits::save() {
    QVERIFY(QMetaObject::invokeMethod(m_window, "onSaveSession"));
    QTRY_VERIFY_WITH_TIMEOUT(!QApplication::activeModalWidget(), 5000);
}

// Edits the saved profile behind the tab's back, as the Connect dialog does
void TestSaveSessionProfileEdits::editProfile() {
    session::SessionManager mgr;
    session::SessionConfig edited;
    QVERIFY(mgr.loadSession(m_name, edited));
    edited.setUsername(QStringLiteral("EDITED"));
    QVERIFY(mgr.saveSession(edited));
}

QString TestSaveSessionProfileEdits::savedUser() const {
    session::SessionManager reader;
    session::SessionConfig saved;
    return reader.loadSession(m_name, saved) ? saved.username() : QString();
}

void TestSaveSessionProfileEdits::saveAsksBeforeReplacingEditedProfile() {
    // Unchanged profile: Save writes without asking
    save();
    QCOMPARE(m_questions.size(), 0);

    // Declining keeps the edit
    editProfile();
    save();
    QCOMPARE(m_questions.size(), 1);
    QVERIFY2(m_questions.at(0).contains(m_name), qPrintable(m_questions.at(0)));
    QCOMPARE(savedUser(), QStringLiteral("EDITED"));

    // Confirming replaces it, and a later Save does not ask again
    m_answer = QStringLiteral("Yes");
    save();
    QCOMPARE(m_questions.size(), 2);
    QCOMPARE(savedUser(), QStringLiteral("ORIGINAL"));
    save();
    QCOMPARE(m_questions.size(), 2);
}

void TestSaveSessionProfileEdits::saveAsSameNameAsksOnlyWhenProfileChanged() {
    const auto saveAs = [&] {
        m_promptedNames.clear();
        QVERIFY(QMetaObject::invokeMethod(m_window, "onSaveSessionAs"));
        QCOMPARE(m_promptedNames, QStringList{m_name});
    };

    saveAs();
    QCOMPARE(m_questions.size(), 0);
    editProfile();
    saveAs();
    QCOMPARE(m_questions.size(), 1);
    QVERIFY(m_questions.first().contains("changed since this tab opened"));
    QCOMPARE(savedUser(), QStringLiteral("EDITED"));

    m_answer = QStringLiteral("Yes");
    saveAs();
    QCOMPARE(m_questions.size(), 2);
    QCOMPARE(savedUser(), QStringLiteral("ORIGINAL"));
    saveAs();
    QCOMPARE(m_questions.size(), 2);
}

void TestSaveSessionProfileEdits::saveAsChecksForProfileCreatedDuringNamePrompt() {
    const QString name = QUuid::createUuid().toString(QUuid::WithoutBraces);
    session::SessionManager manager;
    const auto remove = qScopeGuard([&] { manager.deleteSession(name); });
    QTimer::singleShot(0, m_window, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        auto *edit = dialog ? dialog->findChild<QLineEdit *>() : nullptr;
        QVERIFY(edit);
        session::SessionConfig stored;
        stored.setName(name);
        stored.setHostname(QStringLiteral("another-profile.example"));
        QVERIFY(manager.saveSession(stored));
        edit->setText(name);
    });

    QVERIFY(QMetaObject::invokeMethod(m_window, "onSaveSessionAs"));
    QCOMPARE(m_questions.size(), 1);
    QVERIFY(m_questions.first().contains(name));
    session::SessionConfig saved;
    QVERIFY(manager.loadSession(name, saved));
    QCOMPARE(saved.hostname(), QStringLiteral("another-profile.example"));
}

void TestSaveSessionProfileEdits::saveAsCompletesAfterClosingOriginatingTab() {
    const QString name = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto remove = qScopeGuard([&] { session::SessionManager().deleteSession(name); });
    auto *tabs = m_window->findChild<QTabWidget *>();
    QVERIFY(tabs);
    QCOMPARE(tabs->count(), 1);
    bool closed = false;
    QTimer::singleShot(0, m_window, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        auto *nameEdit = dialog ? dialog->findChild<QLineEdit *>() : nullptr;
        if (!nameEdit) {
            if (dialog) dialog->reject();
            return;
        }
        closed = QMetaObject::invokeMethod(m_window, "onCloseTabRequested", Q_ARG(int, 0));
        nameEdit->setText(name);
        dialog->accept();
    });

    QVERIFY(QMetaObject::invokeMethod(m_window, "onSaveSessionAs"));
    QVERIFY(closed);
    QCOMPARE(tabs->count(), 0);
    session::SessionConfig saved;
    QVERIFY(session::SessionManager().loadSession(name, saved));
    QCOMPARE(saved.username(), QStringLiteral("ORIGINAL"));
}

void TestSaveSessionProfileEdits::overwriteCompletesAfterClosingOriginatingTab() {
    editProfile();
    m_answer = QStringLiteral("Yes");
    m_responder->stop();
    auto *tabs = m_window->findChild<QTabWidget *>();
    QVERIFY(tabs);
    QCOMPARE(tabs->count(), 1);
    bool closed = false;
    QTimer::singleShot(0, m_window, [&] {
        closed = QMetaObject::invokeMethod(m_window, "onCloseTabRequested", Q_ARG(int, 0));
        m_responder->start(20);
    });

    save();
    QVERIFY(closed);
    QCOMPARE(tabs->count(), 0);
    QCOMPARE(m_questions.size(), 1);
    QCOMPARE(savedUser(), QStringLiteral("ORIGINAL"));
}

void TestSaveSessionProfileEdits::editBeforeReconnectStillAsks() {
    // Reconnect reopens the tab with its old copy; the edit made before it
    // must still be noticed
    editProfile();
    QVERIFY(QMetaObject::invokeMethod(m_window, "onReconnect"));
    QTRY_COMPARE_WITH_TIMEOUT(m_connections, 2, 15000);
    save();
    QCOMPARE(m_questions.size(), 1);
    QCOMPARE(savedUser(), QStringLiteral("EDITED"));
}

void TestSaveSessionProfileEdits::terminalZoomFollowsTabAndPersistsOnlyItsPreference() {
    m_window->resize(900, 600);
    m_window->show();
    m_window->activateWindow();

    auto *tabs = m_window->findChild<QTabWidget *>();
    auto *view = tabs->currentWidget()->findChild<ui::widgets::Q5250TerminalView *>();
    QVERIFY(view);
    auto *screen = view->screen();
    auto *scroll = view->findChild<QScrollArea *>();
    QVERIFY(scroll);
    screen->setFocus();
    QTRY_VERIFY(screen->hasFocus());
    QTRY_COMPARE(screen->width(), view->width());
    QCOMPARE(view->zoomPercent(), 100);

    screen->moveCursor(screen->screenBuffer()->rows() - 1, screen->screenBuffer()->cols() - 1);
    editProfile();
    // Exercise the terminal shortcut without relying on the platform to
    // translate a synthetic key event.
    const auto shortcuts = view->findChildren<QShortcut *>(QString(), Qt::FindDirectChildrenOnly);
    const auto zoomIn = std::find_if(shortcuts.cbegin(), shortcuts.cend(), [](const QShortcut *shortcut) {
        return shortcut->keys().contains(QKeySequence(Qt::CTRL | Qt::Key_Equal));
    });
    QVERIFY(zoomIn != shortcuts.cend());
    QCOMPARE((*zoomIn)->context(), Qt::WidgetWithChildrenShortcut);
    QVERIFY(QMetaObject::invokeMethod(*zoomIn, "activated"));
    QTRY_COMPARE(view->zoomPercent(), 110);
    QTRY_VERIFY(scroll->horizontalScrollBar()->maximum() > 0);
    QTRY_VERIFY(scroll->verticalScrollBar()->maximum() > 0);
    auto cursorVisible = [&]() {
        const QRect cell = screen->cursorCellRect();
        const QRect mapped(screen->mapTo(scroll->viewport(), cell.topLeft()), cell.size());
        return scroll->viewport()->rect().contains(mapped);
    };
    QTRY_VERIFY(cursorVisible());
    screen->moveCursor(0, 0);
    QTRY_VERIFY(cursorVisible());

    const QPoint local = view->screen()->rect().center();
    auto wheel = [&](int delta) {
        QWheelEvent event(local, screen->mapToGlobal(local), QPoint(), QPoint(0, delta),
                          Qt::NoButton, Qt::ControlModifier, Qt::ScrollUpdate, false);
        QApplication::sendEvent(screen, &event);
        QVERIFY(event.isAccepted());
    };
    wheel(60);
    QCOMPARE(view->zoomPercent(), 110);
    wheel(60);
    QCOMPARE(view->zoomPercent(), 120);

    session::SessionManager manager;
    session::SessionConfig saved;
    QVERIFY(manager.loadSession(m_name, saved));
    QCOMPARE(saved.terminalZoomPercent(), 120);
    QCOMPARE(saved.username(), QStringLiteral("EDITED"));
    save();
    QCOMPARE(m_questions.size(), 1);
    QCOMPARE(savedUser(), QStringLiteral("EDITED"));

    session::SessionConfig other = saved;
    other.setName(QStringLiteral("other-unsaved-tab"));
    other.setTerminalZoomPercent(100);
    m_window->autoConnect(other);
    QTRY_COMPARE_WITH_TIMEOUT(m_connections, 2, 15000);
    auto *otherView = tabs->currentWidget()->findChild<ui::widgets::Q5250TerminalView *>();
    QVERIFY(otherView);
    QVERIFY(otherView != view);
    QCOMPARE(otherView->zoomPercent(), 100);
    auto *zoomOut = m_window->findChild<QAction *>(QStringLiteral("terminalZoomOut"));
    QVERIFY(zoomOut);
    zoomOut->trigger();
    QTRY_COMPARE(otherView->zoomPercent(), 90);
    QVERIFY(otherView->screen()->width() < otherView->width());
    QCOMPARE(view->zoomPercent(), 120);
    QVERIFY(!manager.loadSession(other.name(), other));

    tabs->setCurrentIndex(0);
    QVERIFY(QMetaObject::invokeMethod(m_window, "onReconnect"));
    QTRY_COMPARE_WITH_TIMEOUT(m_connections, 3, 15000);
    auto *reopened = tabs->currentWidget()->findChild<ui::widgets::Q5250TerminalView *>();
    QVERIFY(reopened);
    QCOMPARE(reopened->zoomPercent(), 120);
    auto *reset = m_window->findChild<QAction *>(QStringLiteral("terminalZoomReset"));
    QVERIFY(reset);
    reset->trigger();
    QCOMPARE(reopened->zoomPercent(), 100);
    QVERIFY(manager.loadSession(m_name, saved));
    QCOMPARE(saved.terminalZoomPercent(), 100);
}

void TestSaveSessionProfileEdits::editBeforeQuickThemeStillAsks() {
    // Quick Theme writes only the theme into the edited profile; the tab's
    // copy still lacks the edit, so Save must still ask
    editProfile();
    QAction theme;
    theme.setData(QStringLiteral("ibm_infowindow_ii"));
    QVERIFY(QMetaObject::invokeMethod(m_window, "onQuickThemeChosen", Q_ARG(QAction *, &theme)));
    save();
    QCOMPARE(m_questions.size(), 1);
    QCOMPARE(savedUser(), QStringLiteral("EDITED"));
}

// Issue #472: Settings > 5250 Theme, applied to all sessions, wrote the
// theme only to the tabs, not to their saved profiles; and the write is the
// tab's own, so Save must not ask about it
void TestSaveSessionProfileEdits::settingsApplyToAllSavesTheme() {
    auto savedTheme = [this]() {
        session::SessionManager reader;
        session::SessionConfig saved;
        return reader.loadSession(m_name, saved) ? saved.terminalThemeId() : QStringLiteral("(missing)");
    };
    const QString before = savedTheme();

    m_responder->stop(); // the Settings dialog is driven below instead
    QString applied;
    QTimer driver;
    connect(&driver, &QTimer::timeout, this, [&]() {
        auto *dlg = qobject_cast<SettingsDialog *>(QApplication::activeModalWidget());
        if (!dlg) return;
        driver.stop();
        SessionSettingsDialog *editor = dlg->terminalThemeEditor();
        QSpinBox *spin = editor->findChild<QSpinBox *>();
        spin->setValue(spin->value() + 1); // an edit gives a new derived theme
        editor->onApplyToAll();
        applied = editor->selectedThemeId();
        dlg->reject();
    });
    driver.start(50);
    QVERIFY(QMetaObject::invokeMethod(m_window, "onOpenSettings"));
    m_responder->start(20);

    QVERIFY(!applied.isEmpty());
    QVERIFY(applied != before);
    QCOMPARE(savedTheme(), applied);
    save();
    QCOMPARE(m_questions.size(), 0);
}

void TestSaveSessionProfileEdits::replayThemeDoesNotChangeSameNamedProfile() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString name = QStringLiteral("profile-edits-replay.pcap");
    QFile capture(directory.filePath(name));
    QVERIFY(capture.open(QIODevice::WriteOnly));
    const QByteArray pcap = QByteArray::fromHex(
        "d4c3b2a1020004000000000000000000ffff000001000000" // PCAP header
        "01000000000000004200000042000000"                 // packet header
        "0000000000000000000000000800"                     // Ethernet
        "4500003400000000400600000a0000010a000002"         // IPv4
        "0017c73800000001000000005018200000000000"         // TCP from port 23
        "000a12a0000004000003ffef");                       // 5250 GDS + EOR
    QCOMPARE(capture.write(pcap), pcap.size());
    capture.close();

    session::SessionManager manager;
    session::SessionConfig profile;
    profile.setName(name);
    profile.setHostname(QStringLiteral("localhost"));
    profile.setTerminalThemeId(QStringLiteral("ibm_3179"));
    QVERIFY(manager.saveSession(profile));
    const auto deleteProfile = qScopeGuard([&] { manager.deleteSession(name); });

    auto *tabs = m_window->findChild<QTabWidget *>();
    QVERIFY(tabs);
    const int initialTabCount = tabs->count();
    m_window->startPcapReplay(capture.fileName());
    QTRY_COMPARE(tabs->count(), initialTabCount + 1);
    QCOMPARE(tabs->currentIndex(), tabs->count() - 1);
    auto *status = tabs->currentWidget()->findChild<ui::widgets::QConnectionStatusWidget *>();
    QVERIFY(status);
    QTRY_VERIFY_WITH_TIMEOUT(status->statusText().startsWith(QStringLiteral("Replay finished")), 5000);
    QAction theme;
    theme.setData(QStringLiteral("ibm_infowindow_ii"));
    QVERIFY(QMetaObject::invokeMethod(m_window, "onQuickThemeChosen", Q_ARG(QAction *, &theme)));

    session::SessionConfig saved;
    QVERIFY(manager.loadSession(name, saved));
    QCOMPARE(saved.terminalThemeId(), profile.terminalThemeId());
}

QTEST_MAIN(TestSaveSessionProfileEdits)
#include "test_save_session_profile_edits.moc"
