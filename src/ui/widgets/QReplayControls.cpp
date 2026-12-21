// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "QReplayControls.h"
#include <QComboBox>
#include <QDateTime>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QStringList>
#include <QTimeZone>
#include <QVBoxLayout>
#include <QtNumeric>
#include <limits>

namespace ui::widgets {

QReplayControls::QReplayControls(QWidget *parent) : QWidget(parent) {
    setObjectName("replayControls");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 4, 6, 4);
    auto *buttons = new QHBoxLayout;
    m_play = new QPushButton("Play", this);
    m_play->setObjectName("replayPlay");
    buttons->addWidget(m_play);
    m_step = new QPushButton("Step", this);
    m_step->setObjectName("replayStep");
    m_step->setToolTip("Advance one captured record");
    buttons->addWidget(m_step);
    auto *speed = new QComboBox(this);
    speed->setObjectName("replaySpeed");
    for (double rate : {0.5, 1.0, 2.0, 4.0, 8.0})
        speed->addItem(QStringLiteral("%1×").arg(rate), rate);
    speed->setCurrentIndex(1);
    auto *speedLabel = new QLabel("&Speed", this);
    speedLabel->setBuddy(speed);
    buttons->addWidget(speedLabel);
    buttons->addWidget(speed);
    buttons->addStretch();
    m_positionLabel = new QLabel(this);
    m_positionLabel->setObjectName("replayPosition");
    buttons->addWidget(m_positionLabel);
    layout->addLayout(buttons);

    m_slider = new QSlider(Qt::Horizontal, this);
    m_slider->setObjectName("replayTimeline");
    m_slider->setAccessibleName("Replay position by record");
    m_slider->setRange(0, 0);
    m_slider->setTracking(false);
    layout->addWidget(m_slider);
    m_gapLabel = new QLabel(this);
    m_gapLabel->setObjectName("replayGaps");
    m_gapLabel->setWordWrap(true);
    m_gapLabel->hide();
    layout->addWidget(m_gapLabel);

    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &QReplayControls::tick);
    connect(m_play, &QPushButton::clicked, this, &QReplayControls::togglePlaying);
    connect(m_step, &QPushButton::clicked, this, &QReplayControls::step);
    connect(m_slider, &QSlider::valueChanged, this, &QReplayControls::seek);
    connect(speed, &QComboBox::currentIndexChanged, this, [this, speed] {
        m_speed = speed->currentData().toDouble();
        if (m_playing && m_position > 0)
            scheduleNext();
    });
    updateControls();
}

void QReplayControls::loadCapture(const core::pcap::ReplaySession &capture) {
    stop();
    m_records = capture.records;
    const auto &gaps = capture.gaps;
    QStringList warnings;
    m_gapLabel->setToolTip({});
    if (!gaps.isEmpty()) {
        warnings.append(gaps.size() == 1 ? QStringLiteral("1 gap in capture.")
            : QStringLiteral("%1 gaps in capture.").arg(gaps.size()));
        m_gapLabel->setToolTip(QStringLiteral("First gap at %1")
            .arg(QDateTime::fromMSecsSinceEpoch(gaps.first().timestampUsec / 1000, QTimeZone::utc())
                     .toUTC().toString(Qt::ISODateWithMs)));
    }
    if (capture.incompleteCapture)
        warnings.append(QStringLiteral("The capture has truncated data."));
    if (!warnings.isEmpty())
        warnings.append(QStringLiteral("Some records may be missing."));
    m_gapLabel->setText(warnings.join(QLatin1Char(' ')));
    m_gapLabel->setVisible(!warnings.isEmpty());
    {
        const QSignalBlocker block(m_slider);
        m_slider->setMaximum(static_cast<int>(m_records.size()));
    }
    m_playing = !m_records.isEmpty();
    if (m_playing)
        m_timer.start(250);
    updateControls();
}

void QReplayControls::stop() {
    m_timer.stop();
    m_pausedCaptureDelayMs = 0;
    m_playing = false;
    m_resumeAfterSeek = false;
    if (m_seekTarget >= 0)
        emit rebuildingChanged(false);
    m_seekTarget = -1;
    m_records.clear();
    m_position = 0;
    m_latestCaptureTime.reset();
    m_gapLabel->hide();
    updateControls();
}

void QReplayControls::togglePlaying() {
    if (m_records.isEmpty() || m_seekTarget >= 0)
        return;
    if (m_playing) {
        m_playing = false;
        m_pausedCaptureDelayMs = qMax(0, m_timer.remainingTime()) * m_speed;
        m_timer.stop();
    } else if (m_position == m_records.size()) {
        m_resumeAfterSeek = true;
        seek(0);
        return;
    } else {
        m_playing = true;
        m_timer.start(qRound(m_pausedCaptureDelayMs / m_speed));
        m_pausedCaptureDelayMs = 0;
    }
    updateControls();
}

void QReplayControls::step() {
    if (m_seekTarget >= 0 || m_position >= m_records.size())
        return;
    m_playing = false;
    m_timer.stop();
    m_pausedCaptureDelayMs = 0;
    emitRecord();
    updateControls();
}

void QReplayControls::seek(int position) {
    if (m_records.isEmpty() || m_seekTarget >= 0 || position == m_position)
        return;
    m_timer.stop();
    m_pausedCaptureDelayMs = 0;
    m_playing = false;
    m_position = 0;
    m_latestCaptureTime.reset();
    m_seekTarget = position;
    emit rebuildingChanged(true);
    emit resetRequested();
    updateControls();
    m_timer.start(0);
}

void QReplayControls::tick() {
    if (m_seekTarget >= 0) {
        QElapsedTimer batch;
        batch.start();
        while (m_position < m_seekTarget && batch.elapsed() < 8)
            emitRecord();
        if (m_position < m_seekTarget) {
            m_timer.start(0);
        } else {
            m_seekTarget = -1;
            emit rebuildingChanged(false);
            if (m_resumeAfterSeek) {
                m_resumeAfterSeek = false;
                m_playing = true;
                m_timer.start(0);
            }
        }
    } else if (m_playing) {
        emitRecord();
        m_playing = m_position < m_records.size();
        if (m_playing)
            scheduleNext();
    }
    updateControls();
}

void QReplayControls::emitRecord() {
    const auto &record = m_records[m_position++];
    m_latestCaptureTime = qMax(m_latestCaptureTime.value_or(record.timestampUsec), record.timestampUsec);
    const QByteArray data = record.data;
    emit recordReady(data);
}

void QReplayControls::scheduleNext() {
    qint64 deltaUsec = 0;
    const qint64 latest = *m_latestCaptureTime;
    const qint64 next = qMax(latest, m_records[m_position].timestampUsec);
    if (qSubOverflow(next, latest, &deltaUsec))
        deltaUsec = std::numeric_limits<qint64>::max();
    // Keep the existing capture pacing range, then apply the chosen rate.
    const qint64 ms = qBound(qint64{40}, deltaUsec / 1000, qint64{1000});
    m_timer.start(qRound(ms / m_speed));
}

void QReplayControls::updateControls() {
    const bool ready = !m_records.isEmpty();
    const bool rebuilding = m_seekTarget >= 0;
    const bool finished = ready && m_position == m_records.size();
    m_play->setEnabled(ready && !rebuilding);
    m_play->setText(m_playing ? QStringLiteral("Pause") : finished ? QStringLiteral("Replay") : QStringLiteral("Play"));
    m_step->setEnabled(ready && !rebuilding && !finished);
    m_slider->setEnabled(ready && !rebuilding);
    {
        const QSignalBlocker block(m_slider);
        if (!m_slider->isSliderDown())
            m_slider->setValue(rebuilding ? m_seekTarget : m_position);
    }
    m_positionLabel->setText(QStringLiteral("%1 / %2 records").arg(m_position).arg(m_records.size()));
    if (ready)
        emit statusChanged(rebuilding ? QStringLiteral("Seeking") : m_playing ? QStringLiteral("Replaying")
            : finished ? QStringLiteral("Replay finished") : QStringLiteral("Replay paused"));
}

} // namespace ui::widgets
