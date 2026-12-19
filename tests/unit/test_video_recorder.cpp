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

#include "core/video_recorder.h"

#include <QFile>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest/QtTest>

class TestVideoRecorder : public QObject {
    Q_OBJECT

  private slots:
    void recordsAndDecodes_data();
    void recordsAndDecodes();
    void preservesScreenTimingWhenEncoderStalls();
};

void TestVideoRecorder::recordsAndDecodes_data() {
    QTest::addColumn<QString>("format");
    QTest::newRow("mp4") << QStringLiteral("mp4");
    QTest::newRow("webm") << QStringLiteral("webm");
}

void TestVideoRecorder::recordsAndDecodes() {
    QFETCH(QString, format);
    const QString ffmpeg = QStandardPaths::findExecutable("ffmpeg");
    if (ffmpeg.isEmpty())
        QSKIP("FFmpeg is not installed");

    QProcess encoders;
    encoders.start(ffmpeg, {"-hide_banner", "-encoders"});
    QVERIFY(encoders.waitForFinished(5000));
    const bool mp4 = format == "mp4";
    if (!encoders.readAllStandardOutput().contains(mp4 ? "libx264" : "libvpx-vp9"))
        QSKIP("FFmpeg is missing the requested encoder");

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath("recording." + format);
    const QSize size(320, 200);
    QColor color(Qt::red);
    core::VideoRecorder recorder;
    const auto started = recorder.start(path, mp4 ? core::VideoRecorder::Format::Mp4
                                                 : core::VideoRecorder::Format::WebM,
                                        size, [&] {
        QImage frame(size, QImage::Format_ARGB32);
        frame.fill(color);
        return frame;
    });
    QVERIFY2(started.value("recording").toBool(), qPrintable(started.value("error").toString()));
    core::VideoRecorder another;
    QVERIFY(another.start(path, core::VideoRecorder::Format::Mp4, size, {}).contains("error"));

    QTest::qWait(240);
    color = Qt::blue;
    QTest::qWait(240);
    color = Qt::green;
    const auto stopped = recorder.stop();
    QVERIFY2(!stopped.contains("error"), qPrintable(stopped.value("error").toString()));
    QVERIFY(!stopped.value("recording").toBool());
    QVERIFY(stopped.value("duration_ms").toInt() >= 450);
    const int frames = stopped.value("frames").toInt();
    QVERIFY(frames >= 7);

    QProcess decoder;
    decoder.start(ffmpeg, {"-v", "error", "-i", path, "-f", "rawvideo", "-pix_fmt", "rgba", "pipe:1"});
    QVERIFY(decoder.waitForFinished(8000));
    QCOMPARE(decoder.exitCode(), 0);
    const QByteArray output = decoder.readAllStandardOutput();
    const int frameBytes = size.width() * size.height() * 4;
    QCOMPARE(output.size(), frames * frameBytes);
    QVERIFY(static_cast<quint8>(output[0]) > 200); // red channel of the first frame
    QVERIFY(static_cast<quint8>(output[output.size() - frameBytes + 1]) > 200); // final green frame
}

void TestVideoRecorder::preservesScreenTimingWhenEncoderStalls() {
#ifndef Q_OS_UNIX
    QSKIP("The encoder fixture uses a Unix executable script.");
#else
    const QString python = QStandardPaths::findExecutable("python3");
    if (python.isEmpty())
        QSKIP("The encoder fixture requires Python 3.");

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QFile encoder(directory.filePath("ffmpeg"));
    QVERIFY(encoder.open(QIODevice::WriteOnly));
    QVERIFY(encoder.write("#!" + python.toUtf8() + R"(
import sys
import time
time.sleep(0.7)
with open(sys.argv[-1], 'wb') as output:
    while frame := sys.stdin.buffer.read(320 * 200 * 4):
        output.write(frame[:1])
)") > 0);
    encoder.close();
    QVERIFY(encoder.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    const QByteArray originalPath = qgetenv("PATH");
    const auto restorePath = qScopeGuard([&] { qputenv("PATH", originalPath); });
    qputenv("PATH", directory.path().toLocal8Bit() + ':' + originalPath);

    const QString path = directory.filePath("timing.mp4");
    const QSize size(320, 200);
    char color = 'A';
    core::VideoRecorder recorder;
    const auto started = recorder.start(path, core::VideoRecorder::Format::Mp4, size, [&] {
        QImage frame(size, QImage::Format_RGBA8888);
        frame.fill(QColor(color, 0, 0));
        return frame;
    });
    QVERIFY2(started.value("recording").toBool(), qPrintable(started.value("error").toString()));

    QTest::qWait(320);
    const int firstChangeMs = recorder.status().value("duration_ms").toInt();
    color = 'B';
    recorder.screenChanged();
    QTest::qWait(220);
    const int secondChangeMs = recorder.status().value("duration_ms").toInt();
    color = 'C';
    recorder.screenChanged();
    QTest::qWait(60); // Stop while the fake encoder is still blocked.

    const auto stopped = recorder.stop();
    QVERIFY2(!stopped.contains("error"), qPrintable(stopped.value("error").toString()));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray frames = file.readAll();
    QCOMPARE(frames.size(), stopped.value("frames").toInt());
    const qsizetype first = frames.indexOf('B');
    const qsizetype second = frames.indexOf('C');
    QVERIFY2(qAbs(first - firstChangeMs * 15 / 1000) <= 1, frames.constData());
    QVERIFY2(qAbs(second - secondChangeMs * 15 / 1000) <= 1, frames.constData());
    QCOMPARE(frames, QByteArray(first, 'A') + QByteArray(second - first, 'B')
                     + QByteArray(frames.size() - second, 'C'));
#endif
}

QTEST_GUILESS_MAIN(TestVideoRecorder)
#include "test_video_recorder.moc"
