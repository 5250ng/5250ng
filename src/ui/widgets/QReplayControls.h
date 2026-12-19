// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "core/pcap_replay.h"
#include <QTimer>
#include <QWidget>
#include <optional>

class QLabel;
class QPushButton;
class QSlider;

namespace ui::widgets {

// Playback and its decoder run in the same GUI thread, so queued records
// from an earlier position cannot reach the terminal after a seek.
class QReplayControls : public QWidget {
    Q_OBJECT

  public:
    explicit QReplayControls(QWidget *parent = nullptr);
    void loadCapture(const core::pcap::ReplaySession &capture);
    void stop();

  signals:
    void recordReady(const QByteArray &data);
    void resetRequested();
    void rebuildingChanged(bool rebuilding);
    void statusChanged(const QString &status);

  private:
    void togglePlaying();
    void step();
    void seek(int position);
    void tick();
    void emitRecord();
    void scheduleNext();
    void updateControls();

    QTimer m_timer;
    QVector<core::pcap::ReplayRecord> m_records;
    int m_position = 0;
    std::optional<qint64> m_latestCaptureTime;
    int m_seekTarget = -1;
    bool m_playing = false;
    bool m_resumeAfterSeek = false;
    double m_speed = 1.0;
    double m_pausedCaptureDelayMs = 0;
    QPushButton *m_play;
    QPushButton *m_step;
    QSlider *m_slider;
    QLabel *m_positionLabel;
    QLabel *m_gapLabel;
};

} // namespace ui::widgets
