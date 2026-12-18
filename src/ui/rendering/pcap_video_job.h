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

#include "core/pcap_replay.h"
#include "core/video_output.h"

#include <QJsonObject>
#include <QObject>
#include <memory>
#include <optional>

namespace ui::rendering {

struct PcapVideoOptions {
    QString pcapPath;
    QString path;
    core::VideoFormat format = core::VideoFormat::Mp4;
    QSize size;
    int stream = 1; // One-based, in the replay loader's stream order
    std::optional<qint64> maxIdleUsec;
    QString themeId;
};

// A single offline job. Run on the GUI thread to use the terminal widget;
// capture loading and video encoding execute independently of that thread.
class PcapVideoJob : public QObject {
    Q_OBJECT

  public:
    explicit PcapVideoJob(QObject *parent = nullptr);
    ~PcapVideoJob() override;

    void start(PcapVideoOptions options, std::optional<core::pcap::ReplaySession> capture = {});
    void cancel();

  signals:
    void progress(int percent);
    void finished(const QJsonObject &result);

  private:
    struct State;
    std::unique_ptr<State> m_state;
    void begin(std::optional<core::pcap::ReplaySession> capture);
    void renderCapture(core::pcap::ReplaySession capture);
    void renderNext();
    bool storeFrame(qint64 duration);
    bool writeFrameReference(const QByteArray &name, qint64 duration);
    void encode();
    void complete(const QJsonObject &result);
};

} // namespace ui::rendering
