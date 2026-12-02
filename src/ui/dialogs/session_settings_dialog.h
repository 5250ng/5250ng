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

#include "theme_preview_widget.h"
#include "ui/themes/terminal_theme.h"
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSlider>
#include <QSpinBox>
#include <QMap>

class SessionSettingsDialog : public QDialog {
    Q_OBJECT

  public:
    explicit SessionSettingsDialog(QWidget *parent = nullptr);

    void setTheme(const ui::themes::TerminalTheme &theme);
    ui::themes::TerminalTheme currentTheme() const;

    QString selectedThemeId() const;
    // Whether the user changed the shown theme since it was loaded
    bool isThemeEdited() const { return m_themeEdited; }
    // Select and show the stored theme `id` (for example a theme Apply
    // derived from an edited built-in), refreshing the theme list
    void showTheme(const QString &id);

    /// Hide the bottom Apply/Apply to All buttons when embedded in another dialog.
    void setEmbeddedMode(bool embedded);

  signals:
    void applyRequested(const ui::themes::TerminalTheme &theme);
    void applyToAllRequested(const ui::themes::TerminalTheme &theme);

  public slots:
    void onApply();
    void onApplyToAll();

  private slots:
    void onThemeDropdownChanged(int index);
    void onThemeFilterChanged(const QString &filter);
    void onNewTheme();
    void onDuplicateTheme();
    void onSaveTheme();
    void onDeleteTheme();
    void onResetTheme();
    void onRandomizeColors();
    void onImportTheme();
    void onExportTheme();
    void onBackgroundModeChanged();
    void onBrowseBackgroundImage();
    void onColorSwatchClicked();
    void onThemePropertyChanged();
    void onMonochromeToggled(bool checked);

  private:
    bool saveThemeOrShowError(const ui::themes::TerminalTheme &theme);
    void setupUI();
    QWidget *buildThemeSection();
    QWidget *buildBackgroundSection();
    QWidget *buildFontSection();
    QWidget *buildColorsSection();
    QWidget *buildSelectionSection();
    QWidget *buildHRuleSection();
    QWidget *buildFooterColorsSection();
    QWidget *buildCursorPositionSection();
    QWidget *buildColumnSeparatorSection();
    QWidget *buildCursorSection();
    QWidget *buildGridModeSection();
    QWidget *buildCRTSection();
    QWidget *buildBrightnessSection();

    void populateThemeDropdown();
    void loadThemeToUI(const ui::themes::TerminalTheme &theme,
                       const ui::themes::TerminalTheme &rawTheme);
    ui::themes::TerminalTheme collectThemeFromUI() const;
    ui::themes::TerminalTheme resolveThemeFromUI() const;
    void updatePreview();
    void updateContrastLabels();
    static double wcagContrastRatio(const QColor &fg, const QColor &bg);

    // Helper: create a color swatch button
    QPushButton *createColorSwatch(const QString &objectName, const QColor &initial);
    void setSwatchColor(QPushButton *btn, const QColor &color);
    QColor swatchColor(QPushButton *btn) const;
    QWidget *createOptionalColorControl(QPushButton *&swatch, const QString &name,
                                        const QString &accessibleName);
    void loadOptionalColor(QPushButton *swatch, const QColor &overrideColor);
    QColor optionalColor(QPushButton *swatch) const;

    // Theme dropdown
    QLineEdit *m_themeFilter;
    QComboBox *m_themeCombo;
    QPushButton *m_newBtn;
    QPushButton *m_duplicateBtn;
    QPushButton *m_saveBtn;
    QPushButton *m_deleteBtn;
    QPushButton *m_resetBtn;
    QPushButton *m_randomizeBtn;
    QPushButton *m_importBtn;
    QPushButton *m_exportBtn;

    // Theme info labels
    QLabel *m_parentThemeLabel;
    QLabel *m_descriptionLabel;

    // Background
    QRadioButton *m_bgColorRadio;
    QRadioButton *m_bgImageRadio;
    QPushButton *m_bgColorSwatch;
    QLineEdit *m_bgImagePath;
    QPushButton *m_bgBrowseBtn;
    QComboBox *m_bgLayoutCombo;
    QSlider *m_bgOpacitySlider;
    QLabel *m_bgOpacityLabel;
    QSlider *m_screenOpacitySlider;
    QLabel *m_screenOpacityLabel;

    // Font
    QComboBox *m_fontCombo;
    QSpinBox *m_fontSizeSpin;

    // Grid mode
    QComboBox *m_gridModeCombo;

    // Monochrome
    QCheckBox *m_monochromeEnabled;
    QPushButton *m_monochromeColorSwatch;

    // Terminal colors
    QPushButton *m_colorGreen;
    QPushButton *m_colorWhite;
    QPushButton *m_colorBlue;
    QPushButton *m_colorYellow;
    QPushButton *m_colorRed;
    QPushButton *m_colorCyan;
    QPushButton *m_colorPink;
    QPushButton *m_colorBlack;
    QPushButton *m_colorCursor;

    // Selection & indicators
    QPushButton *m_selBgSwatch;
    QPushButton *m_selFgSwatch;
    QPushButton *m_selBorderSwatch;
    QPushButton *m_fieldIndicatorSwatch;

    // HRule
    QPushButton *m_hruleColorSwatch;

    // Cell grid
    QPushButton *m_cellGridColorSwatch;

    // Footer colors
    QPushButton *m_footerKbdStateSwatch;
    QPushButton *m_footerSystemNameSwatch;
    QPushButton *m_footerHistorySwatch;
    QPushButton *m_footerMacroSwatch;

    // Cursor position
    QCheckBox *m_cursorPosCustom;
    QPushButton *m_cursorPosColorSwatch;

    // Column separator
    QCheckBox *m_colSepEnabled;
    QPushButton *m_colSepColorSwatch;
    QComboBox *m_colSepStyleCombo;

    // Cursor
    QRadioButton *m_cursorBlock;
    QRadioButton *m_cursorUnderline;
    QRadioButton *m_cursorBar;
    QSpinBox *m_cursorBlinkSpin;

    // CRT effect
    QCheckBox *m_crtEnabled;
    QSlider *m_crtScanline;
    QSlider *m_crtPhosphorBloom;
    QSlider *m_crtGlow;
    QSlider *m_crtCurvature;
    QLabel *m_crtScanlineLabel;
    QLabel *m_crtPhosphorBloomLabel;
    QLabel *m_crtGlowLabel;
    QLabel *m_crtCurvatureLabel;

    // Brightness/saturation
    QSlider *m_brightnessSlider;
    QSlider *m_saturationSlider;
    QLabel *m_brightnessLabel;
    QLabel *m_saturationLabel;

    // Contrast ratio labels (color swatch -> label)
    QMap<QPushButton *, QLabel *> m_contrastLabels;
    QMap<QPushButton *, QCheckBox *> m_colorOverrides;

    // Preview
    ThemePreviewWidget *m_preview;

    // Bottom button row (hidden in embedded mode)
    QWidget *m_buttonBar = nullptr;

    // Current state
    QString m_currentThemeId;
    QString m_parentThemeId;
    bool m_loading = false;
    bool m_themeEdited = false;
    QLabel *m_embeddedNote = nullptr;
};
