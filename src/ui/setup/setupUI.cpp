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

#include "ui/main_window.h"
#include "ui/themes/manager.h"
#include "ui/themes/app_theme_setting.h"
#include "ui/widgets/popup_choice_filter.h"
#include "ui/widgets/session_tab_widget.h"
#include <QComboBox>
#include <QFrame>
#include <QLabel>
#include <QMenuBar>
#include <QMouseEvent>
#include <QPushButton>
#include <QShortcut>
#include <QSizePolicy>
#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QWidget>
#include <Qt>

/**
 * Initialize the main window central UI layout.
 *
 * Responsibilities:
 * - Apply the default UI theme using ThemeManager (startup look-and-feel).
 * - Create the central widget and a top-level vertical layout with zero
 *   margins to maximize usable space.
 * - Build the tabbed session area:
 *   - A movable, closable QTabWidget that hosts one container per session.
 *   - Wire tab events: currentChanged (active session swap), tabMoved
 *     (reorder sessions), tabCloseRequested (close a session), and install
 *     an event filter on the tab bar for context-menu operations (rename/close).
 * - Maintain “active session” convenience pointers (display/client/parser) and
 *   initialize them to nullptr until a session is created.
 * - Create the empty-state placeholder visible when no tabs are open:
 *   - A centered box constrained to at most one third of the window width.
 *   - Contains:
 *     1) A heading label (“No sessions currently open.”)
 *     2) A “Create New Session” button (full width of the box)
 *     3) A horizontal rule (full width of the box)
 *     4) A label (“Open saved session”)
 *     5) A saved-sessions dropdown; changing selection triggers quick open
 *        via onQuickOpenChanged
 * - Add the placeholder to the central layout and keep it ready to toggle with
 *   updateEmptyState().
 * - Connect screen size changes from the display widget to adjust the
 *   coordinates label font, and initialize both the font and coordinates.
 * - Finalize by assigning the layout to the central widget and invoking
 *   updateEmptyState() to set the proper initial visibility (tabs vs. empty).
 */
void MainWindow::setupUI() {
    // Load built-in themes before applying one (must come first)
    ui::themes::ThemeManager::instance().loadBuiltinThemes();
    // Apply the stored theme selection or follow the system appearance.
    // A stored theme that no longer exists falls back to the default
    if (!ui::themes::ThemeManager::instance().setCurrentTheme(ui::themes::savedAppTheme()))
        ui::themes::ThemeManager::instance().setCurrentTheme(ui::themes::automaticAppTheme());

    // Use BaseFramelessWindow content area
    QVBoxLayout *content = contentLayout();

    // The tab header spans the window and the tabs share its width
    m_tabWidget = new ui::widgets::SessionTabWidget(this);
    m_tabWidget->setMovable(true);
    m_tabWidget->tabBar()->setUsesScrollButtons(true);
    // We'll provide our own close button in custom tab headers
    m_tabWidget->setTabsClosable(false);
    content->addWidget(m_tabWidget, 1); // Stretch factor 1 to fill space
    m_activeIndex = -1;
    connect(m_tabWidget, &QTabWidget::currentChanged, this, &MainWindow::onCurrentTabChanged);
    connect(m_tabWidget->tabBar(), &QTabBar::tabMoved, this, &MainWindow::onTabMoved);
    connect(m_tabWidget, &QTabWidget::tabCloseRequested, this, &MainWindow::onCloseTabRequested);
    m_tabWidget->tabBar()->installEventFilter(this);

    // Double-click empty tab bar area → new session
    connect(m_tabWidget->tabBar(), &QTabBar::tabBarDoubleClicked, this, [this](int index) {
        if (index == -1) onConnect();
    });

    // Use Qt's platform bindings so macOS gets physical Control+Tab rather
    // than Command+Tab, which belongs to the system application switcher.
    for (const QKeySequence &sequence :
         QKeySequence::keyBindings(QKeySequence::NextChild)) {
        auto *shortcut = new QShortcut(sequence, this);
        shortcut->setWhatsThis(tr("Next Tab"));
        connect(shortcut, &QShortcut::activated, this, [this]() {
            if (m_tabWidget->count() > 1)
                m_tabWidget->setCurrentIndex(
                    (m_tabWidget->currentIndex() + 1) % m_tabWidget->count());
        });
    }
    for (const QKeySequence &sequence :
         QKeySequence::keyBindings(QKeySequence::PreviousChild)) {
        auto *shortcut = new QShortcut(sequence, this);
        shortcut->setWhatsThis(tr("Previous Tab"));
        connect(shortcut, &QShortcut::activated, this, [this]() {
            if (m_tabWidget->count() > 1)
                m_tabWidget->setCurrentIndex(
                    (m_tabWidget->currentIndex() - 1 + m_tabWidget->count())
                    % m_tabWidget->count());
        });
    }

    // Active session pointers are null until a tab is created
    m_displayWidget = nullptr;
    m_parser = nullptr;

    // Empty placeholder (visible when no tabs)
    // Uses the application palette (UI theme) for consistent look
    m_emptyPlaceholder = new QWidget(this);
    // Outer layout to center the box
    QHBoxLayout *outerLayout = new QHBoxLayout(m_emptyPlaceholder);
    outerLayout->setContentsMargins(0, 0, 0, 0);
    outerLayout->addStretch();
    QWidget *emptyBox = new QWidget(m_emptyPlaceholder);
    emptyBox->setMaximumWidth(width() * 2 / 5); // limit to 2/5 of the tab width
    QVBoxLayout *emptyLayout = new QVBoxLayout(emptyBox);
    emptyLayout->setContentsMargins(0, 0, 0, 0);
    emptyLayout->addStretch();
    QLabel *title = new QLabel("5250ng", this);
    {
        QFont f("Courier");
        f.setBold(true);
        f.setPointSize(22);
        title->setFont(f);
    }
    title->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(title);
    emptyLayout->addSpacing(6);
    QLabel *emptyText = new QLabel("No sessions currently open.", this);
    emptyText->setAlignment(Qt::AlignCenter);
    emptyText->setStyleSheet("font-size: 16px; color: palette(mid);");
    emptyLayout->addWidget(emptyText);
    emptyLayout->addSpacing(8);
    QPushButton *newSessionBtn = new QPushButton("Create New Session", this);
    newSessionBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(newSessionBtn, &QPushButton::clicked, this, &MainWindow::onConnect);
    emptyLayout->addWidget(newSessionBtn);
    // hrule
    emptyLayout->addSpacing(12);
    QFrame *hr = new QFrame(this);
    hr->setFrameShape(QFrame::HLine);
    hr->setFrameShadow(QFrame::Sunken);
    hr->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    emptyLayout->addWidget(hr);
    emptyLayout->addSpacing(8);
    // Open saved session label and dropdown
    QLabel *openLabel = new QLabel("Open saved session", this);
    openLabel->setAlignment(Qt::AlignCenter);
    openLabel->setStyleSheet("font-size: 16px; color: palette(mid);");
    emptyLayout->addWidget(openLabel);
    m_emptyOpenCombo = new QComboBox(this);
    m_emptyOpenCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_emptyOpenCombo->addItem("(Open saved session)");
    // Open only on an explicit pick from the popup: currentTextChanged also
    // fires while the wheel or the arrow keys move through the entries, and
    // activated() fires again when the same entry is picked a second time.
    new ui::widgets::PopupChoiceFilter(m_emptyOpenCombo);
    connect(m_emptyOpenCombo, &QComboBox::activated, this, [this](int index) {
        onQuickOpenChanged(m_emptyOpenCombo->itemText(index));
    });
    emptyLayout->addWidget(m_emptyOpenCombo);
    emptyLayout->addStretch();
    outerLayout->addWidget(emptyBox, 0, Qt::AlignCenter);
    outerLayout->addStretch();
    content->addWidget(m_emptyPlaceholder, 1);

    // Global bottom bar: connection status (left) + spacer (right, resize grip area)
    QWidget *bottomBar = new QWidget(this);
    QHBoxLayout *bottomLayout = new QHBoxLayout(bottomBar);
    bottomLayout->setContentsMargins(5, 2, 5, 2);
    bottomLayout->setSpacing(0);
    m_globalConnectionStatus = new ui::widgets::QConnectionStatusWidget(bottomBar);
    m_globalConnectionStatus->setState(tn5250::client::TN5250Client::ConnectionState::Disconnected);
    {
        QFont f = m_globalConnectionStatus->font();
        f.setPixelSize(12);
        m_globalConnectionStatus->setFont(f);
    }
    bottomLayout->addWidget(m_globalConnectionStatus, 0, Qt::AlignLeft | Qt::AlignVCenter);
    bottomLayout->addStretch();
    bottomBar->setAutoFillBackground(false);
    bottomBar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    content->addWidget(bottomBar, 0);

    // Screen size changes are connected when a session display widget is created

    // Initialize coordinates and font
    updateCursorCoordinatesFont();
    updateCursorCoordinates();

    updateEmptyState();
}

void MainWindow::addTabCloseButton(int index, QWidget *page) {
    auto *button = new QPushButton(QStringLiteral("✕"), m_tabWidget->tabBar());
    button->setFlat(true);
    const int size = qMax(16, qRound(16 * devicePixelRatioF()));
    button->setFixedSize(size, size);
    button->setToolTip(tr("Close"));
    m_tabWidget->tabBar()->setTabButton(index, QTabBar::RightSide, button);
    connect(button, &QPushButton::clicked, this, [this, page] {
        onCloseTabRequested(m_tabWidget->indexOf(page));
    });
}
