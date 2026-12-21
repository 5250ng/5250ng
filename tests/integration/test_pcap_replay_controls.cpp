// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui/main_window.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include "ui/widgets/QReplayControls.h"
#include <QApplication>
#include <QComboBox>
#include <QDataStream>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QLineEdit>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest/QtTest>

namespace {

QByteArray record(const QByteArray &commands) {
    QByteArray data = QByteArray::fromHex("000012A0000004000003") + commands;
    qToBigEndian<quint16>(data.size(), data.data());
    return data + QByteArray::fromHex("FFEF");
}

struct Packet {
    quint16 terminalPort;
    quint32 sequence;
    QByteArray payload;
    bool fromTerminal = false;
};

bool writeCapture(const QString &path, const QList<Packet> &packets) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    out << quint32(0xA1B2C3D4) << quint16(2) << quint16(4)
        << quint32(0) << quint32(0) << quint32(65535) << quint32(101); // DLT_RAW
    quint32 time = 1700000000;
    for (const Packet &packet : packets) {
        QByteArray frame = QByteArray::fromHex(packet.fromTerminal
            ? "4500000000004000400600000A0000020A0000010000001700000000000000005010200000000000"
            : "4500000000004000400600000A0000010A0000020017000000000000000000005010200000000000");
        frame.append(packet.payload);
        qToBigEndian<quint16>(frame.size(), frame.data() + 2);
        qToBigEndian(packet.terminalPort, frame.data() + (packet.fromTerminal ? 20 : 22));
        qToBigEndian(packet.sequence, frame.data() + 24);
        out << time++ << quint32(0) << quint32(frame.size()) << quint32(frame.size());
        out.writeRawData(frame.constData(), frame.size());
    }
    return out.status() == QDataStream::Ok;
}

} // namespace

class TestPcapReplayControls : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    }

    void outOfOrderCaptureTimeDoesNotRepeatAnIdlePeriod() {
        ui::widgets::QReplayControls replay;
        core::pcap::ReplaySession capture;
        capture.records = {{2000000, "first"}, {2600000, "second"},
                           {2050000, "third"}, {2650000, "fourth"}};
        QStringList seen;
        QElapsedTimer sinceThird;
        qint64 fourthDelay = -1;
        connect(&replay, &ui::widgets::QReplayControls::recordReady, this, [&](const QByteArray &data) {
            seen.append(QString::fromLatin1(data));
            if (data == "third")
                sinceThird.start();
            if (data == "fourth")
                fourthDelay = sinceThird.elapsed();
        });
        replay.loadCapture(capture);
        QTRY_COMPARE_WITH_TIMEOUT(seen.size(), 4, 3000);
        const QStringList expected{"first", "second", "third", "fourth"};
        QCOMPARE(seen, expected);
        QVERIFY2(fourthDelay >= 0 && fourthDelay < 400, qPrintable(QString::number(fourthDelay)));
    }

    void pausePreservesTimeUntilTheNextRecord() {
        ui::widgets::QReplayControls replay;
        core::pcap::ReplaySession capture;
        capture.records = {{1000000, "first"}, {2000000, "second"}};
        QSignalSpy records(&replay, &ui::widgets::QReplayControls::recordReady);
        auto *play = replay.findChild<QPushButton *>("replayPlay");
        QVERIFY(play);

        replay.loadCapture(capture);
        QTRY_COMPARE(records.size(), 1);
        play->click();
        QTest::qWait(200);
        QCOMPARE(records.size(), 1);
        play->click();
        QTest::qWait(200);
        QCOMPARE(records.size(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(records.size(), 2, 2000);
    }

    void captureGapTooltipUsesUtc() {
        ui::widgets::QReplayControls replay;
        core::pcap::ReplaySession capture;
        capture.gaps.append(core::pcap::ReplayGap{1234567, 42});

        replay.loadCapture(capture);

        const auto *label = replay.findChild<QLabel *>("replayGaps");
        QVERIFY(label);
        QCOMPARE(label->toolTip(), QStringLiteral("First gap at 1970-01-01T00:00:01.234Z"));
    }

    void controlsReconstructSelectedPositionAndLeaveLiveTabUntouched() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("seek.pcap");
        const QByteArray first = record(QByteArray::fromHex("044004110000C1"));
        const QByteArray second = record(QByteArray::fromHex("04110000110102C2"));
        const QByteArray last = record(QByteArray::fromHex("042004110000C3"));
        const quint32 secondSequence = first.size();
        const quint32 gapEndSequence = first.size() + second.size() + 12;
        QVERIFY(writeCapture(path, {
            {51000, 0, first}, {51000, secondSequence, second},
            {51000, gapEndSequence, QByteArray::fromHex("40FFEF") + last}
        }));
        QFile captureTail(path);
        QVERIFY(captureTail.open(QIODevice::Append));
        QCOMPARE(captureTail.write(QByteArray(3, char(0))), qint64(3));
        captureTail.close();

        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));
        connect(&host, &QTcpServer::newConnection, &host, [&] {
            auto *socket = host.nextPendingConnection();
            socket->write(QByteArray::fromHex("FFFB00FFFD00FFFA1801FFF0"));
        });
        MainWindow window;
        window.show();
        session::SessionConfig liveConfig;
        liveConfig.setName("Live session");
        liveConfig.setHostname("127.0.0.1");
        liveConfig.setPort(host.serverPort());
        window.autoConnect(liveConfig);
        auto *tabs = window.findChild<QTabWidget *>();
        QVERIFY(tabs);
        QTRY_COMPARE(tabs->count(), 1);
        auto *live = tabs->widget(0)->findChild<ui::widgets::Q5250ScreenWidget *>();
        QVERIFY(live);
        QVERIFY(!tabs->widget(0)->findChild<ui::widgets::QReplayControls *>());
        live->screenBuffer()->writeChar(0, 0, 0xD3);

        window.startPcapReplay(path);
        QTRY_COMPARE(tabs->count(), 2);
        auto *replay = tabs->widget(1)->findChild<ui::widgets::Q5250ScreenWidget *>();
        auto *controls = tabs->widget(1)->findChild<ui::widgets::QReplayControls *>();
        QVERIFY(replay && controls && replay->isReadOnly());
        auto *play = controls->findChild<QPushButton *>("replayPlay");
        auto *step = controls->findChild<QPushButton *>("replayStep");
        auto *speed = controls->findChild<QComboBox *>("replaySpeed");
        auto *timeline = controls->findChild<QSlider *>("replayTimeline");
        QVERIFY(play && step && speed && timeline);
        QTRY_COMPARE(play->text(), QStringLiteral("Pause"));
        play->click();
        QCOMPARE(timeline->value(), 0);
        QVERIFY(controls->findChild<QLabel *>("replayGaps")->text().contains("1 gap"));
        QVERIFY(controls->findChild<QLabel *>("replayGaps")->text().contains("truncated data"));

        step->click();
        QCOMPARE(timeline->value(), 1);
        QCOMPARE(replay->screenBuffer()->character(0, 0), uint8_t(0xC1));
        QCOMPARE(replay->screenBuffer()->character(0, 1), uint8_t(0x40));
        speed->setCurrentIndex(speed->findData(8.0));
        play->click();
        QTRY_COMPARE(timeline->value(), 3);
        QCOMPARE(replay->screenBuffer()->cols(), 132);
        QCOMPARE(replay->screenBuffer()->character(0, 0), uint8_t(0xC3));

        tabs->setCurrentIndex(0);
        timeline->setValue(2);
        QTRY_VERIFY(timeline->isEnabled());
        QCOMPARE(tabs->currentIndex(), 0);
        QCOMPARE(live->screenBuffer()->character(0, 0), uint8_t(0xD3));
        QCOMPARE(replay->screenBuffer()->cols(), 80);
        QCOMPARE(replay->screenBuffer()->character(0, 0), uint8_t(0xC1));
        QCOMPARE(replay->screenBuffer()->character(0, 1), uint8_t(0xC2));
        QCOMPARE(play->text(), QStringLiteral("Play"));
        QTest::qWait(150);
        QCOMPARE(timeline->value(), 2);

        timeline->setValue(0);
        QTRY_VERIFY(timeline->isEnabled());
        QCOMPARE(replay->screenBuffer()->character(0, 0), uint8_t(0x40));
    }

    void automaticReplayUsesCapturedTerminalMetadata() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("negotiated.pcap");
        const QByteArray metadata = QByteArray::fromHex("FFFA1800") + "IBM-3477-FC"
            + QByteArray::fromHex("FFF0FFFA270003") + "CODEPAGE" + char(1) + "500"
            + QByteArray::fromHex("FFF0");
        QVERIFY(writeCapture(path, {{51000, 0, metadata, true},
                                    {51000, 0, record(QByteArray::fromHex("041100004A"))}}));

        MainWindow window;
        window.startPcapReplay(path);
        auto *tabs = window.findChild<QTabWidget *>();
        QVERIFY(tabs);
        QTRY_COMPARE(tabs->count(), 1);
        auto *replay = tabs->widget(0)->findChild<ui::widgets::Q5250ScreenWidget *>();
        QVERIFY(replay);
        QTRY_COMPARE(replay->screenBuffer()->character(0, 0), uint8_t(0x4A));
        QCOMPARE(replay->screenBuffer()->rows(), 27);
        QCOMPARE(replay->screenBuffer()->cols(), 132);
        QCOMPARE(replay->codePage().id(), core::CodePage::ID::CP500);
    }

    void chooserOpensSmallerStreamWithOverrides() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("streams.pcap");
        const QByteArray primary = record(QByteArray::fromHex("044004110000") + QByteArray(120, char(0xC1)));
        const QByteArray secondary = record(QByteArray::fromHex("044004110000C2"));
        QVERIFY(writeCapture(path, {{51000, 0, primary}, {51001, 0, secondary}}));

        MainWindow window;
        window.show();
        QVERIFY(QMetaObject::invokeMethod(&window, "onReplayPcap"));
        QVERIFY(QMetaObject::invokeMethod(&window, "onReplayPcap"));
        QCOMPARE(window.findChildren<QFileDialog *>().size(), 1);
        auto *picker = window.findChild<QFileDialog *>();
        QVERIFY(picker);
        auto *fileName = picker->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
        QVERIFY(fileName);
        fileName->setText(path);
        QTRY_COMPARE(picker->selectedFiles(), QStringList{path});
        auto *fileButtons = picker->findChild<QDialogButtonBox *>();
        QVERIFY(fileButtons && fileButtons->button(QDialogButtonBox::Open));
        QTRY_VERIFY(fileButtons->button(QDialogButtonBox::Open)->isEnabled());
        fileButtons->button(QDialogButtonBox::Open)->click();

        QTRY_VERIFY(window.findChild<QComboBox *>("replayStream"));
        auto *streams = window.findChild<QComboBox *>("replayStream");
        auto *dialog = qobject_cast<QDialog *>(streams->window());
        QVERIFY(dialog && dialog->isVisible());
        QCOMPARE(streams->count(), 2);
        auto *codePage = dialog->findChild<QComboBox *>("replayCodePage");
        auto *geometry = dialog->findChild<QComboBox *>("replayGeometry");
        QVERIFY(codePage && geometry);
        streams->setCurrentIndex(1);
        codePage->setCurrentIndex(codePage->findData(500));
        geometry->setCurrentIndex(2);
        dialog->accept();
        auto *tabs = window.findChild<QTabWidget *>();
        QTRY_COMPARE(tabs->count(), 1);
        auto *replay = tabs->widget(0)->findChild<ui::widgets::Q5250ScreenWidget *>();
        QVERIFY(replay);
        QTRY_COMPARE(replay->screenBuffer()->character(0, 0), uint8_t(0xC2));
        QCOMPARE(replay->screenBuffer()->rows(), 27);
        QCOMPARE(replay->screenBuffer()->cols(), 132);
        QCOMPARE(static_cast<int>(replay->codePage().id()), 500);

        QVERIFY(QMetaObject::invokeMethod(&window, "onReconnect"));
        QCOMPARE(tabs->count(), 1);
        auto *reopened = tabs->widget(0)->findChild<ui::widgets::Q5250ScreenWidget *>();
        QVERIFY(reopened);
        QTRY_COMPARE(reopened->screenBuffer()->character(0, 0), uint8_t(0xC2));
        QCOMPARE(reopened->screenBuffer()->cols(), 132);
        QCOMPARE(static_cast<int>(reopened->codePage().id()), 500);
    }

    void screenshotSurvivesClosingItsOriginatingTab() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("screenshot.pcap");
        const QString screenshot = directory.filePath("terminal.png");
        QVERIFY(writeCapture(path, {{51000, 0, record(QByteArray::fromHex("0440"))}}));

        MainWindow window;
        window.show();
        window.startPcapReplay(path);
        auto *tabs = window.findChild<QTabWidget *>();
        QVERIFY(tabs);
        QTRY_COMPARE(tabs->count(), 1);
        const QSize imageSize = tabs->widget(0)->grab().size();
        bool closedTab = false;
        QStringList selectedFiles;
        QTimer::singleShot(0, &window, [&] {
            auto *picker = window.findChild<QFileDialog *>();
            if (!picker)
                return;
            auto *fileName = picker->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
            closedTab = QMetaObject::invokeMethod(&window, "onCloseTabRequested", Q_ARG(int, 0));
            // selectFile() leaves the name unchanged while the editor has focus.
            if (fileName) {
                fileName->setText(screenshot);
                selectedFiles = picker->selectedFiles();
            }
            if (selectedFiles == QStringList{screenshot})
                static_cast<QDialog *>(picker)->accept();
            else
                picker->reject();
        });
        QVERIFY(QMetaObject::invokeMethod(&window, "onTakeScreenshot"));
        QVERIFY(closedTab);
        QCOMPARE(tabs->count(), 0);
        QCOMPARE(selectedFiles, QStringList{screenshot});
        const QImage saved(screenshot);
        QVERIFY(!saved.isNull());
        QCOMPARE(saved.size(), imageSize);
    }

    void closingDuringCaptureLoadIgnoresCompletion() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("late.pcap");
        QVERIFY(writeCapture(path, {{51000, 0, record(QByteArray::fromHex("0440"))}}));

        MainWindow window;
        window.show();
        auto *tabs = window.findChild<QTabWidget *>();
        QVERIFY(tabs);
        window.startPcapReplay(path);
        QVERIFY(window.close());
        QTest::qWait(100); // allow a previously queued loader completion to arrive
        QCOMPARE(tabs->count(), 0);
        QVERIFY(!QApplication::activeModalWidget());
    }
};

QTEST_MAIN(TestPcapReplayControls)
#include "test_pcap_replay_controls.moc"
