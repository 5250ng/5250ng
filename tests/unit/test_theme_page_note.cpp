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

#include "ui/dialogs/connect_dialog.h"
#include "ui/dialogs/session_settings_dialog.h"
#include "ui/themes/terminal_theme_manager.h"
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QLabel>
#include <QPushButton>
#include <QScopeGuard>
#include <QTimer>
#include <QtTest/QtTest>

// The Settings 5250 Theme page describes how Save updates open
// sessions and their saved profiles (issues #355 and #472).
class TestThemePageNote : public QObject {
    Q_OBJECT

  private slots:
    void embeddedPageSaysWhatSaveDoes() {
        SessionSettingsDialog page;
        page.setEmbeddedMode(true);
        page.show();
        QLabel *note = nullptr;
        for (QLabel *l : page.findChildren<QLabel *>())
            if (l->text().contains(QStringLiteral("updates their saved profiles")))
                note = l;
        QVERIFY(note);
        QVERIFY(note->isVisible());
        for (QPushButton *b : page.findChildren<QPushButton *>())
            if (b->text() == QStringLiteral("Apply"))
                QVERIFY(!b->isVisible());
    }

    void themeEditsKeepAutomaticColorsUnset() {
        using ui::themes::TerminalTheme;
        TerminalTheme theme;
        theme.id = QStringLiteral("derived-color-test");
        theme.colorGreen = QColor("#225533");
        theme.colorYellow = QColor("#cc8800");
        theme.footerMacroColor = QColor("#2040c0");
        SessionSettingsDialog editor;
        editor.setTheme(theme);

        auto *rule = editor.findChild<QPushButton *>(QStringLiteral("hruleColor"));
        auto *keyboard = editor.findChild<QPushButton *>(QStringLiteral("footerKbd"));
        auto *ruleOverride = editor.findChild<QCheckBox *>(QStringLiteral("hruleColorOverride"));
        QVERIFY(rule && keyboard && ruleOverride);
        QCOMPARE(rule->property("swatchColor").value<QColor>(), theme.colorGreen);
        QCOMPARE(keyboard->property("swatchColor").value<QColor>(), theme.colorYellow);
        QCOMPARE(editor.currentTheme().footerMacroColor, theme.footerMacroColor);
        QVERIFY(!editor.currentTheme().hruleColor.isValid());
        QVERIFY(!editor.currentTheme().footerKbdStateColor.isValid());
        QVERIFY(!editor.currentTheme().toJson().contains("hrule"));

        ruleOverride->setChecked(true);
        QCOMPARE(editor.currentTheme().hruleColor, theme.colorGreen);
        ruleOverride->setChecked(false);
        QVERIFY(!editor.currentTheme().hruleColor.isValid());

        theme.colorGreen = QColor("#448855");
        editor.setTheme(theme);
        QCOMPARE(rule->property("swatchColor").value<QColor>(), theme.colorGreen);
        QVERIFY(!editor.currentTheme().hruleColor.isValid());
    }

    void editingChildPreservesInheritedColorAndParent() {
        using namespace ui::themes;
        auto &manager = TerminalThemeManager::instance();
        TerminalTheme parent;
        parent.id = QStringLiteral("derived-color-test-parent");
        parent.footerSystemNameColor = QColor("#116688");
        TerminalTheme child;
        child.id = QStringLiteral("derived-color-test-child");
        child.parentThemeId = parent.id;
        manager.registerTheme(parent);
        manager.registerTheme(child);

        SessionSettingsDialog editor;
        editor.setTheme(manager.resolvedTheme(child.id));
        const auto collected = editor.currentTheme();
        QCOMPARE(collected.parentThemeId, parent.id);
        QVERIFY(!collected.footerSystemNameColor.isValid());
        auto *swatch = editor.findChild<QPushButton *>(QStringLiteral("footerSys"));
        QVERIFY(swatch);
        QCOMPARE(swatch->property("swatchColor").value<QColor>(), parent.footerSystemNameColor);
    }

    void builtInOverrideFallsBackToTheOriginalWhenEdited() {
        using namespace ui::themes;
        auto &manager = TerminalThemeManager::instance();
        TerminalTheme builtIn;
        builtIn.id = QStringLiteral("derived-color-test-builtin");
        builtIn.builtin = true;
        builtIn.hruleColor = QColor("#a00000");
        manager.registerTheme(builtIn);
        SessionSettingsDialog editor;
        editor.setTheme(builtIn);
        auto *rule = editor.findChild<QPushButton *>(QStringLiteral("hruleColor"));
        auto *overrideColor = editor.findChild<QCheckBox *>(QStringLiteral("hruleColorOverride"));
        QVERIFY(rule && overrideColor);
        QVERIFY(overrideColor->isChecked());
        overrideColor->setChecked(false);
        QVERIFY(!editor.currentTheme().hruleColor.isValid());
        QCOMPARE(rule->property("swatchColor").value<QColor>(), builtIn.hruleColor);
    }

    void openThemeListsSeeNewRegistrationsWithoutDroppingDrafts() {
        using namespace ui::themes;
        auto &manager = TerminalThemeManager::instance();
        TerminalTheme current;
        current.id = QStringLiteral("theme-list-current-test");
        current.displayName = QStringLiteral("Current Theme");
        current.colorGreen = QColor("#445566");
        manager.registerTheme(current);
        const auto removeCurrent = qScopeGuard([&] { manager.deleteUserTheme(current.id); });

        ConnectDialog connection;
        SessionSettingsDialog editor;
        editor.setTheme(current);
        auto findThemeCombo = [&](const QWidget &dialog) -> QComboBox * {
            for (auto *combo : dialog.findChildren<QComboBox *>())
                if (combo->findData(current.id) >= 0)
                    return combo;
            return nullptr;
        };
        auto *connectionCombo = findThemeCombo(connection);
        auto *editorCombo = findThemeCombo(editor);
        QVERIFY(connectionCombo && editorCombo);
        connectionCombo->setCurrentIndex(connectionCombo->findData(current.id));
        QCOMPARE(editorCombo->currentData().toString(), current.id);

        auto *overrideRule = editor.findChild<QCheckBox *>("hruleColorOverride");
        QVERIFY(overrideRule);
        overrideRule->setChecked(true);
        QVERIFY(editor.currentTheme().hruleColor.isValid());
        const auto draft = editor.currentTheme().toJson();

        TerminalTheme imported;
        imported.id = QStringLiteral("theme-list-imported-test");
        imported.displayName = QStringLiteral("Imported Theme");
        manager.registerTheme(imported);
        const auto removeImported = qScopeGuard([&] { manager.deleteUserTheme(imported.id); });
        QVERIFY(connectionCombo->findData(imported.id) >= 0);
        QVERIFY(editorCombo->findData(imported.id) >= 0);
        QCOMPARE(connectionCombo->currentData().toString(), current.id);
        QCOMPARE(editorCombo->currentData().toString(), current.id);
        QCOMPARE(editor.currentTheme().toJson(), draft);
    }

#ifndef Q_OS_MACOS
    void colorPickerUsesASystemFrameAndPreservesAlpha() {
        SessionSettingsDialog editor;
        auto *swatch = editor.findChild<QPushButton *>(QStringLiteral("selBg"));
        QVERIFY(swatch);
        const QColor accepted(34, 74, 120, 80);
        bool framed = false;
        bool usesQtPicker = false;
        QTimer::singleShot(0, &editor, [&] {
            for (auto *dialog : editor.findChildren<QDialog *>()) {
                if (!dialog->isWindow() || !dialog->isVisible()) continue;
                auto *picker = qobject_cast<QColorDialog *>(dialog);
                if (!picker) {
                    dialog->reject();
                    return;
                }
                framed = !picker->windowFlags().testFlag(Qt::FramelessWindowHint);
                usesQtPicker = picker->testOption(QColorDialog::DontUseNativeDialog);
                picker->setCurrentColor(accepted);
                picker->accept();
                return;
            }
        });
        QTimer::singleShot(2000, &editor, [&] {
            for (auto *dialog : editor.findChildren<QDialog *>()) {
                if (dialog->isWindow()) dialog->reject();
            }
        });
        swatch->click();
        QVERIFY(framed);
        QVERIFY(usesQtPicker);
        QCOMPARE(editor.currentTheme().selectionBackground, accepted);
    }
#endif

    void standaloneDialogHasNoNote() {
        SessionSettingsDialog dialog;
        dialog.show();
        for (QLabel *l : dialog.findChildren<QLabel *>())
            if (l->text().contains(QStringLiteral("updates their saved profiles")))
                QVERIFY(!l->isVisible());
    }
};

QTEST_MAIN(TestThemePageNote)
#include "test_theme_page_note.moc"
