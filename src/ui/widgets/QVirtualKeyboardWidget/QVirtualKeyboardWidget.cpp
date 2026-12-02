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

#include "QVirtualKeyboardWidget.h"

#include <QAction>
#include <QContextMenuEvent>
#include <QGridLayout>
#include <QMenu>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>

namespace ui::widgets {

using core::KeyboardMapping;
using core::KeyChord;
using core::MappedAction;

QVirtualKeyboardWidget::QVirtualKeyboardWidget(QWidget *parent) : QWidget(parent) {
    buildLayout();
    refreshChordLabels();
}

QPushButton *QVirtualKeyboardWidget::addActionKey(QGridLayout *grid, int row, int col,
                                                  int rowSpan, int colSpan,
                                                  const QString &label, MappedAction action, bool keypad) {
    QPushButton *btn = new QPushButton(label, this);
    btn->setFocusPolicy(Qt::NoFocus);
    btn->setMinimumSize(36, 28);
    btn->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(btn, &QPushButton::clicked, this, [this, action]() {
        emit actionTriggered(action);
        // A latched modifier applies to one key; it must not outlive this one
        releaseModifiers();
    });
    connect(btn, &QPushButton::customContextMenuRequested, this, [this, btn, action](const QPoint &) {
        QMenu menu(btn);
        QAction *remap = menu.addAction(tr("Remap…"));
        if (menu.exec(QCursor::pos()) == remap) {
            emit remapRequested(action);
        }
    });
    grid->addWidget(btn, row, col, rowSpan, colSpan);
    if (keypad) {
        btn->setAccessibleName(tr("Keypad %1").arg(label));
    }
    m_actionButtons.append({btn, action, label, keypad});
    return btn;
}

QPushButton *QVirtualKeyboardWidget::addCharKey(QGridLayout *grid, int row, int col,
                                                int rowSpan, int colSpan,
                                                QChar unshifted, QChar shifted) {
    QPushButton *btn = new QPushButton(QString(unshifted), this);
    btn->setFocusPolicy(Qt::NoFocus);
    btn->setMinimumSize(32, 28);
    connect(btn, &QPushButton::clicked, this, [this, btn, unshifted, shifted]() {
        if (m_ctrlHeld || m_altHeld) {
            // A latched Ctrl or Alt makes this key a chord, resolved like the
            // physical keyboard's (Alt+- is Field-, ...); an unbound chord
            // types nothing
            Qt::KeyboardModifiers mods;
            if (m_ctrlHeld) mods |= Qt::ControlModifier;
            if (m_altHeld) mods |= Qt::AltModifier;
            if (m_shiftHeld) mods |= Qt::ShiftModifier;
            // Qt::Key codes of printable Latin-1 keys are their upper-case
            // code points (Key_A is 'A', Key_Minus is '-')
            const QChar ch = (m_shiftHeld && shifted != QChar(0)) ? shifted : unshifted;
            const int key = ch.toUpper().unicode();
            const core::MappedAction action =
                core::KeyboardMapping::instance().lookup(key, mods);
            if (action != core::MappedAction::None)
                emit actionTriggered(action);
            releaseModifiers();
            btn->clearFocus();
            return;
        }
        QChar ch = applyModifiers(unshifted, shifted);
        emit characterTriggered(ch);
        if (m_shiftHeld) {
            m_shiftHeld = false;
            if (m_shiftBtn) m_shiftBtn->setChecked(false);
        }
        btn->clearFocus();
    });
    grid->addWidget(btn, row, col, rowSpan, colSpan);
    return btn;
}

QPushButton *QVirtualKeyboardWidget::addModifierKey(QGridLayout *grid, int row, int col,
                                                    int rowSpan, int colSpan,
                                                    const QString &label,
                                                    Qt::KeyboardModifier mod) {
    QPushButton *btn = new QPushButton(label, this);
    btn->setFocusPolicy(Qt::NoFocus);
    btn->setCheckable(true);
    btn->setMinimumSize(48, 28);
    connect(btn, &QPushButton::toggled, this, [this, mod](bool on) {
        if (mod == Qt::ShiftModifier) m_shiftHeld = on;
        else if (mod == Qt::ControlModifier) m_ctrlHeld = on;
        else if (mod == Qt::AltModifier) m_altHeld = on;
    });
    grid->addWidget(btn, row, col, rowSpan, colSpan);
    return btn;
}

void QVirtualKeyboardWidget::releaseModifiers() {
    for (QPushButton *btn : {m_shiftBtn, m_ctrlBtn, m_altBtn}) {
        if (btn) btn->setChecked(false); // toggled() clears the held flag
    }
    m_shiftHeld = m_ctrlHeld = m_altHeld = false;
}

QChar QVirtualKeyboardWidget::applyModifiers(QChar unshifted, QChar shifted) const {
    if (m_shiftHeld && shifted != QChar(0)) return shifted;
    if (m_shiftHeld && unshifted.isLetter()) return unshifted.toUpper();
    return unshifted;
}

void QVirtualKeyboardWidget::buildLayout() {
    auto *root = new QGridLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setHorizontalSpacing(8);
    root->setVerticalSpacing(8);
    root->setColumnStretch(1, 1);

    // --- Row of PF / command keys (Model M "F-row" extended) ----------------
    QGridLayout *fnGrid = new QGridLayout();
    fnGrid->setHorizontalSpacing(3);
    fnGrid->setVerticalSpacing(3);
    // PF1..PF24 on two short rows
    for (int i = 0; i < 12; ++i) {
        addActionKey(fnGrid, 0, i, 1, 1, QString("PF%1").arg(i + 1),
                     static_cast<MappedAction>(static_cast<int>(MappedAction::PF1) + i));
        addActionKey(fnGrid, 1, i, 1, 1, QString("PF%1").arg(i + 13),
                     static_cast<MappedAction>(static_cast<int>(MappedAction::PF13) + i));
    }
    root->addLayout(fnGrid, 0, 1);

    // --- Main typing area ---------------------------------------------------
    QGridLayout *main = new QGridLayout();
    main->setHorizontalSpacing(3);
    main->setVerticalSpacing(3);

    // Digit row
    struct CK { const char *u; const char *s; };
    const CK digitRow[] = {
        {"`","~"},{"1","!"},{"2","@"},{"3","#"},{"4","$"},{"5","%"},
        {"6","^"},{"7","&"},{"8","*"},{"9","("},{"0",")"},{"-","_"},{"=","+"},
    };
    for (int i = 0; i < 13; ++i) {
        addCharKey(main, 0, i, 1, 1, QChar(digitRow[i].u[0]), QChar(digitRow[i].s[0]));
    }
    addActionKey(main, 0, 13, 1, 2, tr("Backspace"), MappedAction::Backspace);

    // Q row
    addActionKey(main, 1, 0, 1, 1, tr("Tab"), MappedAction::Tab);
    const char qRow[] = "qwertyuiop";
    for (int i = 0; i < 10; ++i) {
        addCharKey(main, 1, 1 + i, 1, 1, QChar(qRow[i]), QChar(qRow[i]).toUpper());
    }
    addCharKey(main, 1, 11, 1, 1, '[', '{');
    addCharKey(main, 1, 12, 1, 1, ']', '}');
    addCharKey(main, 1, 13, 1, 2, '\\', '|');

    // A row
    addActionKey(main, 2, 0, 1, 1, tr("Reset"), MappedAction::Reset);
    const char aRow[] = "asdfghjkl";
    for (int i = 0; i < 9; ++i) {
        addCharKey(main, 2, 1 + i, 1, 1, QChar(aRow[i]), QChar(aRow[i]).toUpper());
    }
    addCharKey(main, 2, 10, 1, 1, ';', ':');
    addCharKey(main, 2, 11, 1, 1, '\'', '"');
    addActionKey(main, 2, 12, 1, 3, tr("Enter"), MappedAction::Enter);

    // Z row
    m_shiftBtn = addModifierKey(main, 3, 0, 1, 1, tr("Shift"), Qt::ShiftModifier);
    const char zRow[] = "zxcvbnm";
    for (int i = 0; i < 7; ++i) {
        addCharKey(main, 3, 1 + i, 1, 1, QChar(zRow[i]), QChar(zRow[i]).toUpper());
    }
    addCharKey(main, 3, 8, 1, 1, ',', '<');
    addCharKey(main, 3, 9, 1, 1, '.', '>');
    addCharKey(main, 3, 10, 1, 1, '/', '?');
    addActionKey(main, 3, 11, 1, 1, tr("Field+"), MappedAction::FieldPlus);
    addActionKey(main, 3, 12, 1, 1, tr("Field-"), MappedAction::FieldMinus);
    addActionKey(main, 3, 13, 1, 2, tr("Field Exit"), MappedAction::FieldExit);

    // Control row
    m_ctrlBtn = addModifierKey(main, 4, 0, 1, 1, tr("Ctrl"), Qt::ControlModifier);
    m_altBtn = addModifierKey(main, 4, 1, 1, 1, tr("Alt"), Qt::AltModifier);
    addCharKey(main, 4, 2, 1, 11, QChar(' '), QChar(0));
    addActionKey(main, 4, 13, 1, 1, tr("Dup"), MappedAction::Dup);
    addActionKey(main, 4, 14, 1, 1, tr("BckTab"), MappedAction::BackTab);
    root->addLayout(main, 1, 1, Qt::AlignTop);

    auto *commands = new QGridLayout();
    commands->setSpacing(3);
    addActionKey(commands, 0, 0, 1, 1, tr("Attn"), MappedAction::Attn);
    addActionKey(commands, 0, 1, 1, 1, tr("SysReq"), MappedAction::SysReq);
    addActionKey(commands, 1, 0, 1, 1, tr("Clear"), MappedAction::Clear);
    addActionKey(commands, 1, 1, 1, 1, tr("Help"), MappedAction::Help);
    addActionKey(commands, 2, 0, 1, 1, tr("Print"), MappedAction::Print);
    addActionKey(commands, 2, 1, 1, 1, tr("ErFld"), MappedAction::EraseField);
    addActionKey(commands, 3, 0, 1, 1, tr("ErEOF"), MappedAction::EraseEOF);
    addActionKey(commands, 3, 1, 1, 1, tr("ErInp"), MappedAction::EraseInput);
    root->addLayout(commands, 1, 0, Qt::AlignTop);

    auto *navigation = new QGridLayout();
    navigation->setSpacing(3);
    addActionKey(navigation, 0, 0, 1, 1, tr("Ins"), MappedAction::Insert);
    addActionKey(navigation, 0, 1, 1, 1, tr("Home"), MappedAction::Home);
    addActionKey(navigation, 0, 2, 1, 1, tr("Roll↑"), MappedAction::RollUp);
    addActionKey(navigation, 1, 0, 1, 1, tr("Del"), MappedAction::Delete);
    addActionKey(navigation, 1, 1, 1, 1, tr("End"), MappedAction::End);
    addActionKey(navigation, 1, 2, 1, 1, tr("Roll↓"), MappedAction::RollDown);
    navigation->setRowMinimumHeight(2, 28);
    addActionKey(navigation, 3, 1, 1, 1, tr("↑"), MappedAction::ArrowUp);
    addActionKey(navigation, 4, 0, 1, 1, tr("←"), MappedAction::ArrowLeft);
    addActionKey(navigation, 4, 1, 1, 1, tr("↓"), MappedAction::ArrowDown);
    addActionKey(navigation, 4, 2, 1, 1, tr("→"), MappedAction::ArrowRight);
    root->addLayout(navigation, 1, 2, Qt::AlignTop);

    auto *keypad = new QGridLayout();
    keypad->setSpacing(3);
    const auto addKeypadChar = [&](int row, int column, int span, QChar character) {
        auto *button = addCharKey(keypad, row, column, 1, span, character, {});
        button->setAccessibleName(tr("Keypad %1").arg(character));
        button->setObjectName(QStringLiteral("keypadCharacter%1").arg(character));
    };
    for (int row = 1; row <= 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            addKeypadChar(row, column, 1, QChar(u'7' - (row - 1) * 3 + column));
        }
    }
    addKeypadChar(4, 0, 2, '0');
    addKeypadChar(4, 2, 1, '.');
    addActionKey(keypad, 0, 3, 1, 1, tr("Field-"), MappedAction::FieldMinus, true)
        ->setObjectName(QStringLiteral("keypadFieldMinus"));
    addActionKey(keypad, 1, 3, 2, 1, tr("Field+"), MappedAction::FieldPlus, true)
        ->setObjectName(QStringLiteral("keypadFieldPlus"));
    addActionKey(keypad, 3, 3, 2, 1, tr("Enter"), MappedAction::Enter, true)
        ->setObjectName(QStringLiteral("keypadEnter"));
    root->addLayout(keypad, 1, 3, Qt::AlignTop);
}

void QVirtualKeyboardWidget::pulseForChord(int key, Qt::KeyboardModifiers modifiers) {
    // Only the modifiers the mapping cares about; strip keypad/num-lock noise.
    Qt::KeyboardModifiers mods = modifiers &
        (Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
    core::MappedAction action = core::KeyboardMapping::instance().lookup(key, mods);
    if (action == core::MappedAction::None) return;

    const bool keypad = modifiers.testFlag(Qt::KeypadModifier) || key == Qt::Key_Enter;
    QPushButton *target = nullptr;
    for (const auto &entry : m_actionButtons) {
        if (entry.action != action) continue;
        target = entry.button;
        if (entry.keypad == keypad) break;
    }
    if (!target) return;

    // Use a dynamic property + stylesheet so the pulse restores cleanly without
    // interfering with whatever base styling the host application provides.
    target->setProperty("pulsing", true);
    target->setStyleSheet(QStringLiteral(
        "QPushButton[pulsing=\"true\"] { background-color: #f1c40f; color: #202020; }"));
    QPointer<QPushButton> safe(target);
    QTimer::singleShot(180, this, [safe]() {
        if (!safe) return;
        safe->setProperty("pulsing", false);
        safe->setStyleSheet(QString());
    });
}

void QVirtualKeyboardWidget::refreshChordLabels() {
    const auto &mapping = KeyboardMapping::instance();
    for (const auto &entry : m_actionButtons) {
        const QList<KeyChord> chords = mapping.chordsFor(entry.action);
        QString tip = QObject::tr("Click to send %1").arg(entry.baseLabel);
        if (chords.isEmpty()) {
            tip += QObject::tr("\nHost chord: (unbound)");
        } else {
            QStringList names;
            names.reserve(chords.size());
            for (const auto &c : chords) names.append(c.toString());
            tip += QObject::tr("\nHost chord: %1").arg(names.join(QStringLiteral(", ")));
        }
        entry.button->setToolTip(tip);
    }
}

} // namespace ui::widgets
