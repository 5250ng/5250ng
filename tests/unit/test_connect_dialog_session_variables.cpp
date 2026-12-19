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
#include "ui/dialogs/connect_dialog.h"
#include "ui/themes/terminal_theme_manager.h"
#include <QApplication>
#include <QLineEdit>
#include <QStandardPaths>
#include <QTextBlock>
#include <QTextLayout>
#include <QtTest/QtTest>


// A session-variable field left blank in the Connect dialog must not be
// saved as a defined (empty) variable, or "IF ISSET $SESSION_..." in the
// startup script is true and its fallback never runs.
class TestConnectDialogSessionVariables : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }

    void missingThemeUsesTheDefaultAfterASavedSelection() {
        auto &themes = ui::themes::TerminalThemeManager::instance();
        ui::themes::TerminalTheme defaultTheme;
        defaultTheme.id = themes.defaultThemeId();
        defaultTheme.displayName = QStringLiteral("Default terminal theme");
        themes.registerTheme(defaultTheme);
        ui::themes::TerminalTheme otherTheme;
        otherTheme.id = QStringLiteral("theme-selection-fixture");
        otherTheme.displayName = QStringLiteral("Other terminal theme");
        themes.registerTheme(otherTheme);

        ConnectDialog dialog;
        session::SessionConfig profile;
        profile.setTerminalThemeId(otherTheme.id);
        dialog.setSessionConfig(profile);
        QCOMPARE(dialog.getSessionConfig().terminalThemeId(), profile.terminalThemeId());

        profile.setTerminalThemeId(QStringLiteral("unavailable-theme-for-test"));
        dialog.setSessionConfig(profile);
        QCOMPARE(dialog.getSessionConfig().terminalThemeId(), themes.defaultThemeId());
    }

    void newSessionClearsLoadedCredentials() {
        ConnectDialog dialog;
        session::SessionConfig profile;
        profile.setHostname(QStringLiteral("profile-host.test"));
        profile.setUsername(QStringLiteral("profile-user"));
        profile.setPassword(QStringLiteral("profile-password"));
        dialog.setSessionConfig(profile);
        QCOMPARE(dialog.getSessionConfig().username(), profile.username());
        QCOMPARE(dialog.getSessionConfig().password(), profile.password());

        QVERIFY(QMetaObject::invokeMethod(&dialog, "onSessionComboChanged",
                                         Q_ARG(QString, QStringLiteral("(New Session)"))));
        const auto config = dialog.getSessionConfig();
        QCOMPARE(config.hostname(), profile.hostname());
        QVERIFY(config.username().isEmpty());
        QVERIFY(config.password().isEmpty());
    }

    void blankFieldsAreNotSaved() {
        session::SessionConfig config;
        config.setName(QStringLiteral("vars"));
        config.setHostname(QStringLiteral("ibmi.example"));
        config.setStartupScriptSource(QStringLiteral(
            "IF ISSET $SESSION_USERNAME\n"
            "    TYPE \"$SESSION_USERNAME\"\n"
            "ENDIF\n"
            "IF ISSET $SESSION_PASSWORD\n"
            "    TYPE \"$SESSION_PASSWORD\"\n"
            "ENDIF\n"));
        config.setSessionVariables({{QStringLiteral("$SESSION_USERNAME"), QString()},
                                    {QStringLiteral("$SESSION_PASSWORD"), QStringLiteral("pw")}});

        ConnectDialog dialog;
        dialog.setSessionConfig(config);
        const QHash<QString, QString> vars = dialog.getSessionConfig().sessionVariables();
        QVERIFY2(!vars.contains(QStringLiteral("$SESSION_USERNAME")),
                 "blank field saved as a defined variable");
        QCOMPARE(vars.value(QStringLiteral("$SESSION_PASSWORD")), QStringLiteral("pw"));
    }
    void startupPreviewFollowsItsPalette() {
        ConnectDialog dialog;
        session::SessionConfig config;
        config.setStartupScriptSource("PRESS ENTER");
        dialog.setSessionConfig(config);
        auto *preview = dialog.findChild<QPlainTextEdit *>("startupScriptPreview");
        QVERIFY(preview);
        const auto commandColor = [preview] {
            for (const auto &range : preview->document()->firstBlock().layout()->formats()) {
                if (range.start == 0)
                    return range.format.foreground().color();
            }
            return QColor();
        };

        QPalette colors = preview->palette();
        colors.setColor(QPalette::Base, Qt::black);
        preview->setPalette(colors);
        QTRY_COMPARE(commandColor(), QColor("#4caf50"));
        colors.setColor(QPalette::Base, Qt::white);
        preview->setPalette(colors);
        QTRY_COMPARE(commandColor(), QColor("#2e7d32"));
    }

};

QTEST_MAIN(TestConnectDialogSessionVariables)
#include "test_connect_dialog_session_variables.moc"
