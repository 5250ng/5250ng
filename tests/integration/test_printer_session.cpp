// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// with any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#include "core/printing/scs_printer.h"
#include "session/config.h"
#include "ui/widgets/printer_session_widget.h"

#include <QBuffer>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPdfWriter>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSpinBox>
#include <QTcpServer>
#include <QTcpSocket>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QXmlStreamReader>
#include <QtEndian>
#include <QtTest/QtTest>
#ifdef Q_OS_LINUX
#include <csignal>
#include <sys/resource.h>
#endif

using core::printing::ScsPrinter;

namespace {

QByteArray printRecord(const QByteArray &payload, uint8_t opcode = 1) {
    auto record = QByteArray::fromHex("000012a001010a180001000000000000");
    record[9] = static_cast<char>(opcode);
    record.append(payload);
    qToBigEndian<quint16>(static_cast<quint16>(record.size()), record.data());
    return record;
}

void sendRecord(QTcpSocket *peer, QByteArray record) {
    record.replace(QByteArray(1, char(0xff)), QByteArray(2, char(0xff)));
    peer->write(record + QByteArray::fromHex("ffef"));
}

} // namespace

class TestPrinterSession : public QObject {
    Q_OBJECT
  private slots:
    void scsOrdersCanSpanRecordBoundaries() {
        ScsPrinter printer(core::CodePage::ID::CP037);
        const auto first = printer.receive(printRecord(QByteArray::fromHex("c1c205c30634")));
        QVERIFY(first.error.isEmpty() && !first.complete);
        const auto second = printer.receive(printRecord(QByteArray::fromHex("c004c40cc5")));
        QVERIFY(second.error.isEmpty() && !second.complete);
        const auto done = printer.receive(printRecord(QByteArray(1, '\0')));
        QVERIFY(done.complete);
        QCOMPARE(done.text, QStringLiteral("AB      C\n   D\fE"));
        QCOMPARE(ScsPrinter::response(done.opcode, true), QByteArray::fromHex("000a12a0010204000001"));

        const auto again = printer.receive(printRecord({}));
        QVERIFY(again.error.isEmpty() && !again.complete);
    }

    void scsUnderliningPreservesOverstruckGlyphs() {
        ScsPrinter printer(core::CodePage::ID::CP037);
        QVERIFY(printer.receive(printRecord(QByteArray::fromHex("c1c21616"))).error.isEmpty());
        QVERIFY(printer.receive(printRecord(QByteArray::fromHex("6d6d156d6d"))).error.isEmpty());
        const auto result = printer.receive(printRecord({}));
        QVERIFY(result.complete);
        QCOMPARE(result.text, QStringLiteral("AB\n__"));
        QCOMPARE(result.underlines.size(), 1);
        QCOMPARE(result.underlines.first().start, 0);
        QCOMPARE(result.underlines.first().length, 2);
    }

    void scsWordUnderscoreStopsAtWordDelimiters() {
        ScsPrinter printer(core::CodePage::ID::CP037);
        // Space, an underscore graphic, a print-position control and BS
        // each delimit the word even when two words touch on paper.
        QVERIFY(printer.receive(printRecord(QByteArray::fromHex(
            "C1C240C3C42315C16DC2C32315C1C234C800C3C42315C1C216C323"))).error.isEmpty());
        const auto result = printer.receive(printRecord({}));
        QVERIFY(result.complete);
        QCOMPARE(result.text, QStringLiteral("AB CD\nA_BC\nABCD\nAC"));
        QCOMPARE(result.underlines.size(), 4);
        QCOMPARE(result.underlines[0].start, 3);
        QCOMPARE(result.underlines[0].length, 2);
        QCOMPARE(result.underlines[1].start, 8);
        QCOMPARE(result.underlines[1].length, 2);
        QCOMPARE(result.underlines[2].start, 13);
        QCOMPARE(result.underlines[2].length, 2);
        QCOMPARE(result.underlines[3].start, 17);
        QCOMPARE(result.underlines[3].length, 1);
    }

    void malformedRecordDiscardsAnInterruptedJob() {
        ScsPrinter printer(core::CodePage::ID::CP037);
        const auto malformed = QByteArray::fromHex("000612a20101");
        QVERIFY(!printer.receive(malformed).error.isEmpty());
        QVERIFY(printer.receive(printRecord(QByteArray::fromHex("c1"))).error.isEmpty());
        QVERIFY(!printer.receive(malformed).error.isEmpty());
        const auto discarded = printer.receive(printRecord({}));
        QVERIFY(!discarded.complete);
        QVERIFY(discarded.text.isEmpty());
        QCOMPARE(discarded.opcode, 1);
        QVERIFY(discarded.error.contains("discarded"));
        QVERIFY(printer.receive(printRecord(QByteArray::fromHex("c2"))).error.isEmpty());
        const auto recovered = printer.receive(printRecord({}));
        QVERIFY(recovered.complete);
        QCOMPARE(recovered.text, QStringLiteral("B"));
    }

    void scsLayoutOrdersSetTabsBaselinesAndPageBreaks() {
        ScsPrinter printer(core::CodePage::ID::CP037);
        // Tab at column 5, 18 points between lines, two lines per host page.
        QVERIFY(printer.receive(printRecord(QByteArray::fromHex("2bd2060100000005"))).error.isEmpty());
        QVERIFY(printer.receive(printRecord(QByteArray::fromHex("2bc602122bc20202c105c215c315c4"))).error.isEmpty());
        const auto result = printer.receive(printRecord({}));
        QVERIFY2(result.complete, qPrintable(result.error));
        QCOMPARE(result.text, QStringLiteral("A   B\nC\fD"));
        QCOMPARE(result.lineDensities.size(), 1);
        QCOMPARE(result.lineDensities.first().start, 0);
        QCOMPARE(result.lineDensities.first().points, 18);

        printer.receive(printRecord(QByteArray::fromHex("2bd2060101000580c1")));
        const auto unsupported = printer.receive(printRecord({}));
        QVERIFY(!unsupported.complete);
        QVERIFY(unsupported.error.contains("horizontal tab format"));
    }

    void scsLayoutAcceptsDefaultsAndRejectsOutOfRangePositions() {
        ScsPrinter printer(core::CodePage::ID::CP037);
        printer.receive(printRecord(QByteArray::fromHex("2bc1012bc6012bc20202c1344c01c2")));
        const auto defaults = printer.receive(printRecord({}));
        QVERIFY2(defaults.complete, qPrintable(defaults.error));
        QCOMPARE(defaults.text, QStringLiteral("A\n B"));
        QCOMPARE(defaults.pageLengthStart, 0);
        QCOMPARE(defaults.lineDensities.first().points, 12);

        for (const auto &badPosition : {"2bc10204c134c005c2", "2bc10204c134c804c2", "2bc20202c1344c02c2"}) {
            printer.receive(printRecord(QByteArray::fromHex(badPosition)));
            const auto invalid = printer.receive(printRecord({}));
            QVERIFY(!invalid.complete);
            QVERIFY(invalid.error.contains("print position extends beyond"));
        }
    }

    void scsIndexReturnAndNumericBackspace() {
        ScsPrinter printer(core::CodePage::ID::CP037);
        printer.receive(printRecord(QByteArray::fromHex("c133c2366d")));
        const auto result = printer.receive(printRecord({}));
        QVERIFY2(result.complete, qPrintable(result.error));
        QCOMPARE(result.text, QStringLiteral("A\nB"));
        QCOMPARE(result.underlines.size(), 1);
        QCOMPARE(result.underlines.first().start, 2);
    }

    void unsupportedOrClearedJobDoesNotBecomeOutput() {
        ScsPrinter printer(core::CodePage::ID::CP037);
        printer.receive(printRecord(QByteArray::fromHex("c103021b45")));
        const auto unsupported = printer.receive(printRecord({}));
        QVERIFY(!unsupported.complete);
        QVERIFY(unsupported.error.contains("ASCII Transparency command (ATRN, 0x03)"));
        printer.receive(printRecord(QByteArray::fromHex("c135021b45")));
        const auto binary = printer.receive(printRecord({}));
        QVERIFY(!binary.complete);
        QVERIFY(binary.error.contains("Transparent command (TRN, 0x35)"));
        QVERIFY(!ScsPrinter::response(unsupported.opcode, false).isEmpty());

        printer.receive(printRecord(QByteArray::fromHex("c1")));
        QCOMPARE(printer.receive(printRecord({}, 2)).opcode, 2);
        QVERIFY(!printer.receive(printRecord({})).complete);
        printer.receive(printRecord(QByteArray::fromHex("c2")));
        QCOMPARE(printer.receive(printRecord({})).text, QStringLiteral("B"));
    }

    void doubleByteJobCanSplitACharacterAcrossRecords() {
        if (!ScsPrinter::supportsDbcs("ibm-930"))
            QSKIP("This build has no ICU IBM-930 converter");
        ScsPrinter printer(core::CodePage::ID::CP037, "ibm-930");
        printer.receive(printRecord(QByteArray::fromHex("c10e456245")));
        printer.receive(printRecord(QByteArray::fromHex("660fc2")));
        const auto done = printer.receive(printRecord({}));
        QVERIFY(done.complete);
        QCOMPARE(done.text, QStringLiteral("A日本B"));
    }

    void doubleByteGlyphsUseTwoPrintPositions_data() {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<QString>("text");
        QTest::addColumn<QList<qsizetype>>("offsets");
        QTest::newRow("tab") << QByteArray::fromHex("C10E45620F05C2")
            << QStringLiteral("A日     B") << QList<qsizetype>{1};
        QTest::newRow("wrap") << QByteArray::fromHex("2BC10204C10E45620FC2C3")
            << QStringLiteral("A日B\nC") << QList<qsizetype>{1};
        QTest::newRow("early wide wrap") << QByteArray::fromHex("2BC10202C10E45620F")
            << QStringLiteral("A\n日") << QList<qsizetype>{2};
        QTest::newRow("overwrite half") << QByteArray::fromHex("C10E45620F16C2")
            << QStringLiteral("A B") << QList<qsizetype>{};
        QTest::newRow("shifted out backspace") << QByteArray::fromHex("C10E45621645660F")
            << QStringLiteral("A本") << QList<qsizetype>{1};
    }

    void doubleByteGlyphsUseTwoPrintPositions() {
        if (!ScsPrinter::supportsDbcs("ibm-930"))
            QSKIP("This build has no ICU IBM-930 converter");
        QFETCH(QByteArray, bytes);
        QFETCH(QString, text);
        QFETCH(QList<qsizetype>, offsets);
        ScsPrinter printer(core::CodePage::ID::CP037, "ibm-930");
        QVERIFY(printer.receive(printRecord(bytes)).error.isEmpty());
        const auto result = printer.receive(printRecord({}));
        QVERIFY(result.complete);
        QCOMPARE(result.text, text);
        QCOMPARE(result.doubleWidthOffsets, offsets);
    }

    void displayAssociatesAnExistingPrinterInNewEnviron() {
        session::SessionConfig config;
        config.setHostname(QStringLiteral("127.0.0.1"));
        config.setAssociatedPrinter(QStringLiteral(" p5250 "));
        const session::SessionConfig copied(config);
        session::SessionConfig reloaded;
        QVERIFY(reloaded.fromJson(copied.toJson()));
        QCOMPARE(reloaded.associatedPrinter(), QStringLiteral("P5250"));

        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));
        tn5250::client::TN5250Client display;
        display.setDeviceName(QStringLiteral("SCREEN"));
        display.setAssociatedPrinter(reloaded.associatedPrinter());
        display.connectToHost(reloaded.hostname(), host.serverPort());
        QTRY_VERIFY(host.hasPendingConnections());
        auto *peer = host.nextPendingConnection();
        peer->write(QByteArray::fromHex("fffd27fffa27010003fff0fffb19fffb00fffa1801fff0"));
        QByteArray received;
        QTRY_VERIFY(received.append(peer->readAll()).contains("IBMSENDCONFREC\x01YES"));
        QVERIFY(received.contains("IBMASSOCPRT\x01P5250"));
        QVERIFY(!received.contains("IBMTRANSFORM"));

        received.clear();
        const auto end = QByteArray::fromHex("fff0");
        const auto request = QByteArray::fromHex("fffa2701");
        peer->write(request + '\x03' + "DEVNAME" + end);
        const auto retry = QByteArray::fromHex("fffa270003") + "DEVNAME\x01SCREEN1" + end;
        QTRY_VERIFY(received.append(peer->readAll()).contains(retry));

        received.clear();
        peer->write(request + end);
        QTRY_VERIFY(received.append(peer->readAll()).contains("IBMSENDCONFREC\x01YES"));
        QVERIFY(received.contains("DEVNAME\x01SCREEN1"));
        QVERIFY(received.contains("IBMASSOCPRT\x01P5250"));
        reloaded.setAssociatedPrinter(QStringLiteral("LONG-INVALID!"));
        QVERIFY(reloaded.associatedPrinter().isEmpty());
    }

    void printerRejectsAnOversizedUnterminatedRecord_data() {
        QTest::addColumn<bool>("subnegotiation");
        QTest::newRow("application-record") << false;
        QTest::newRow("telnet-subnegotiation") << true;
    }

    void printerRejectsAnOversizedUnterminatedRecord() {
        QFETCH(bool, subnegotiation);
        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));
        tn5250::client::TN5250Client client;
        client.setTerminalType(QStringLiteral("IBM-3812-1"));
        QSignalSpy errors(&client, &tn5250::client::TN5250Client::errorOccurred);
        QSignalSpy received(&client, &tn5250::client::TN5250Client::dataReceived);
        client.connectToHost("127.0.0.1", host.serverPort(), false);
        QTRY_VERIFY(host.hasPendingConnections());
        auto *peer = host.nextPendingConnection();
        peer->write(QByteArray::fromHex("fffd27fffa27010003fff0fffb19fffb00fffa1801fff0"));
        QTRY_VERIFY(client.isConnected());
        const auto normal = printRecord(QByteArray("data"));
        peer->write(normal.first(3));
        QTest::qWait(20);
        QVERIFY(received.isEmpty());
        sendRecord(peer, normal.sliced(3));
        QTRY_COMPARE(received.size(), 1);
        QCOMPARE(received.first().first().toByteArray(), normal);

        const QByteArray chunk(64 * 1024, char(0x40));
        if (subnegotiation) {
            peer->write(QByteArray::fromHex("fffa7f"));
            for (int i = 0; i < 64; ++i)
                QVERIFY(peer->write(chunk) == chunk.size());
            peer->write(QByteArray::fromHex("ff"));
            QTRY_COMPARE(peer->bytesToWrite(), 0);
            QTest::qWait(20);
            QVERIFY(errors.isEmpty());
            peer->write(QByteArray::fromHex("f0"));
            sendRecord(peer, normal);
            QTRY_COMPARE(received.size(), 2);
            QCOMPARE(received.last().first().toByteArray(), normal);
            peer->write(QByteArray::fromHex("fffa7f"));
        }
        for (int i = 0; i < 65; ++i)
            QVERIFY(peer->write(chunk) == chunk.size());
        QTRY_VERIFY(!errors.isEmpty());
        QVERIFY(errors.last().first().toString().contains("4 MiB"));
        QVERIFY(!client.isConnected());
        QCOMPARE(received.size(), subnegotiation ? 2 : 1);
    }

    void printerInheritsTlsFilesOnlyForItsProfileEndpoint() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        session::SessionConfig config;
        config.setHostname(QStringLiteral("127.0.0.1"));
        config.setPort(992);
        config.setUseTLS(true);
        config.setAllowInvalidCertificates(true);
        config.setTlsCaCertificateFile(directory.filePath("ca.pem"));
        config.setTlsClientCertificateFile(directory.filePath("client.pem"));
        config.setTlsClientKeyFile(directory.filePath("client.key"));
        ui::widgets::PrinterSessionWidget printer(config);
        auto *client = printer.findChild<tn5250::client::TN5250Client *>();
        auto *start = printer.findChild<QPushButton *>("printerConnect");
        auto *port = printer.findChild<QSpinBox *>("printerPort");
        QVERIFY(client && start && port);
        start->click();
        QCOMPARE(client->tlsCaCertificateFile(), config.tlsCaCertificateFile());
        QCOMPARE(client->tlsClientCertificateFile(), config.tlsClientCertificateFile());
        QCOMPARE(client->tlsClientKeyFile(), config.tlsClientKeyFile());
        QVERIFY(!client->allowInvalidCertificates());
        // A build without TLS support may still need an explicit stop here.
        if (start->text() != QStringLiteral("Connect"))
            start->click();
        QCOMPARE(start->text(), QStringLiteral("Connect"));

        port->setValue(1992);
        start->click();
        QVERIFY(client->tlsCaCertificateFile().isEmpty());
        QVERIFY(client->tlsClientCertificateFile().isEmpty());
        QVERIFY(client->tlsClientKeyFile().isEmpty());
        QVERIFY(!client->allowInvalidCertificates());
    }

    void printerSessionWritesOnlyAfterHostCompletesTheJob_data() {
        QTest::addColumn<int>("format");
        QTest::addColumn<QString>("extension");
        QTest::addColumn<bool>("doubleByte");
        QTest::addColumn<bool>("closeAfterFinalRecord");
        QTest::addColumn<bool>("forceWriteFailure");
        QTest::addColumn<bool>("reducedPrinterFunction");
        QTest::addColumn<int>("startupRetry");
        QTest::addColumn<bool>("checkFixedPitch");
        QTest::addColumn<bool>("checkFullPage");
        QTest::addColumn<bool>("batchRecords");
        QTest::addColumn<int>("jobErrorAtEof");
        QTest::newRow("preview") << -1 << QString() << false << false << false << false << 0 << false << false << false << 0;
        QTest::newRow("preview-at-eof") << -1 << QString() << false << true << false << false << 0 << false << false << false << 0;
        QTest::newRow("text") << 0 << QStringLiteral("*.txt") << false << false << false << false << 0 << false << false << false << 0;
        QTest::newRow("pdf") << 1 << QStringLiteral("*.pdf") << false << false << false << false << 0 << false << false << false << 0;
        QTest::newRow("text-at-eof") << 0 << QStringLiteral("*.txt") << false << true << false << false << 0 << false << false << false << 0;
        if (ScsPrinter::supportsDbcs("ibm-930"))
            QTest::newRow("japanese-text") << 0 << QStringLiteral("*.txt") << true << false << false << false << 0 << false << false << false << 0;
#ifdef Q_OS_LINUX
        QTest::newRow("text-write-failure") << 0 << QStringLiteral("*.txt") << false << false << true << false << 0 << false << false << false << 0;
        QTest::newRow("pdf-write-failure") << 1 << QStringLiteral("*.pdf") << false << false << true << false << 0 << false << false << false << 0;
#endif
        QTest::newRow("i901-reduced-function") << 0 << QStringLiteral("*.txt") << false << false << false << true << 0 << false << false << false << 0;
        QTest::newRow("device-name-retry") << 0 << QStringLiteral("*.txt") << false << false << false << false << 1 << false << false << false << 0;
        QTest::newRow("device-refused") << 0 << QStringLiteral("*.txt") << false << false << false << false << 2 << false << false << false << 0;
        QTest::newRow("pdf-fixed-column-pitch") << 1 << QStringLiteral("*.pdf") << false << false << false << false << 0 << true << false << false << 0;
        QTest::newRow("pdf-full-page") << 1 << QStringLiteral("*.pdf") << false << false << false << false << 0 << false << true << false << 0;
        QTest::newRow("batched-records") << 0 << QStringLiteral("*.txt") << false << false << false << false << 0
                                         << false << false << true << 0;
        QTest::newRow("partial-job-at-eof") << 0 << QStringLiteral("*.txt") << false << false << false << false << 0
                                            << false << false << false << 1;
        QTest::newRow("failed-job-at-eof") << 0 << QStringLiteral("*.txt") << false << false << false << false << 0
                                           << false << false << false << 2;
        QTest::newRow("malformed-job-at-eof") << 0 << QStringLiteral("*.txt") << false << false << false << false << 0
                                              << false << false << false << 3;
        QTest::newRow("cleared-job-at-eof") << 0 << QStringLiteral("*.txt") << false << false << false << false << 0
                                            << false << false << false << 4;
        QTest::newRow("empty-job-at-eof") << 0 << QStringLiteral("*.txt") << false << false << false << false << 0
                                          << false << false << false << 5;
    }

    void printerSessionWritesOnlyAfterHostCompletesTheJob() {
        QFETCH(int, format);
        QFETCH(QString, extension);
        QFETCH(bool, doubleByte);
        QFETCH(bool, closeAfterFinalRecord);
        QFETCH(bool, forceWriteFailure);
        QFETCH(bool, reducedPrinterFunction);
        QFETCH(int, startupRetry);
        QFETCH(bool, checkFixedPitch);
        QFETCH(bool, checkFullPage);
        QFETCH(bool, batchRecords);
        QFETCH(int, jobErrorAtEof);
        QString extractor;
        if (checkFixedPitch) {
            extractor = QStandardPaths::findExecutable(QStringLiteral("pdftotext"));
            if (extractor.isEmpty())
                QSKIP("PDF bounding-box extraction requires pdftotext with -bbox support.");
            QProcess help;
            help.setProcessChannelMode(QProcess::MergedChannels);
            help.start(extractor, {QStringLiteral("-h")});
            QVERIFY2(help.waitForFinished(5000), qPrintable(help.errorString()));
            QCOMPARE(help.exitStatus(), QProcess::NormalExit);
            static const QRegularExpression bboxOption(QStringLiteral(R"((?:^|\s)-bbox(?:\s|$))"));
            if (!bboxOption.match(QString::fromLocal8Bit(help.readAll())).hasMatch())
                QSKIP("The installed pdftotext does not support -bbox.");
        }
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));
        session::SessionConfig config;
        config.setHostname(QStringLiteral("127.0.0.1"));
        config.setPort(host.serverPort());
        const bool previewOnly = format == -1;
        if (previewOnly)
            config.setAssociatedPrinter(QStringLiteral("PCPRINTER"));
        ui::widgets::PrinterSessionWidget printer(config);
        auto *start = printer.findChild<QPushButton *>("printerConnect");
        auto *output = printer.findChild<QComboBox *>("printerOutput");
        auto *model = printer.findChild<QComboBox *>("printerModel");
        auto *folder = printer.findChild<QLineEdit *>("printerDirectory");
        auto *status = printer.findChild<QLabel *>("printerStatus");
        auto *jobStatus = printer.findChild<QLabel *>("printerJobStatus");
        auto *jobs = printer.findChild<QListWidget *>("printerJobs");
        auto *preview = printer.findChild<QPlainTextEdit *>("printerJobPreview");
        QVERIFY(start && output && model && folder && status && jobStatus && jobs && preview);
        QVERIFY(preview->isReadOnly());
        if (previewOnly) {
            QCOMPARE(output->currentText(), QStringLiteral("Preview only"));
            QVERIFY(!folder->isEnabled());
        } else {
            output->setCurrentIndex(format);
            start->click();
            QCOMPARE(status->text(), QStringLiteral("Choose a writable output folder."));
            folder->setText(directory.path());
        }
        if (doubleByte) {
            const int japanese = model->findData(QByteArray("ibm-930"));
            QVERIFY(japanese >= 0);
            model->setCurrentIndex(japanese);
        }
        if (startupRetry) {
            auto *device = printer.findChild<QLineEdit *>("printerDeviceName");
            QVERIFY(device);
            device->setText("PRINTER");
        }
        start->click();
        QTRY_VERIFY(host.hasPendingConnections());
        auto *peer = host.nextPendingConnection();
        peer->write(QByteArray::fromHex("fffd27fffa27010003fff0fffb19fffb00fffa1801fff0"));
        QByteArray received;
        const auto readPeer = [&] {
            received.append(peer->readAll());
            return received;
        };
        QTRY_VERIFY(readPeer().contains(doubleByte ? "IBM-5553-B01" : "IBM-3812-1"));
        QVERIFY(received.contains("IBMTRANSFORM\x01" "0"));
        QVERIFY(received.contains("IBMSENDCONFREC\x01YES"));
        if (previewOnly)
            QVERIFY(received.contains("DEVNAME\x01PCPRINTER"));
        QVERIFY(!received.contains("KBDTYPE"));
        if (doubleByte)
            QVERIFY(received.contains("IBMIGCFEAT\x01" "2424J0"));

        QByteArray confirmation = QByteArray::fromHex(
            "004912a090000560060020c0003d0000c9f9f0f2e3c1d9c7c5e34040"
            "d7c3d7d9c9d5e3c5d940") + QByteArray(35, '\0');
        if (startupRetry) {
            auto refused = confirmation;
            refused.replace(16, 4, QByteArray::fromHex("f8f9f0f2"));
            sendRecord(peer, refused);
            if (startupRetry == 1) {
                peer->write(QByteArray::fromHex("fffa270103") + "DEVNAME" + QByteArray::fromHex("fff0"));
                QTRY_VERIFY(readPeer().contains("DEVNAME\x01PRINTER1"));
            } else {
                peer->disconnectFromHost();
                QTRY_COMPARE(start->text(), QStringLiteral("Connect"));
                QVERIFY(status->text().contains("declined the printer session (8902)"));
                return;
            }
        }
        if (reducedPrinterFunction)
            confirmation[19] = char(0xf1);
        if (batchRecords) {
            auto first = printRecord(QByteArray(1, char(0xc1)));
            auto last = printRecord(QByteArray(1, char(0xc2)));
            first[7] = char(0x10);
            last[7] = char(0x08);
            sendRecord(peer, confirmation + first + last);
        } else {
            sendRecord(peer, confirmation);
        }
        QTRY_VERIFY(status->text().endsWith(QStringLiteral("PCPRINTER")));
        QCOMPARE(status->text().contains("reduced printer function"), reducedPrinterFunction);

        QByteArray payload = checkFixedPitch
            ? QByteArray(132, char(0xc1)) + char(0x15) + QByteArray(10, char(0xc1))
            : QByteArray::fromHex(doubleByte ? "0e456245660f15" : "c8c5d3d3d615");
        if (checkFullPage) {
            QBuffer buffer;
            QVERIFY(buffer.open(QIODevice::WriteOnly));
            QPdfWriter pdf(&buffer);
            pdf.setResolution(96);
            pdf.setPageMargins(QMarginsF(12, 12, 12, 12), QPageLayout::Millimeter);
            QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
            font.setPointSize(10);
            const QFontMetricsF metrics(font, &pdf);
            const int height = pdf.pageLayout().paintRectPixels(pdf.resolution()).height();
            const auto lines = static_cast<int>(height / metrics.lineSpacing());
            payload = QByteArray::fromHex("c115").repeated(lines) + '\x0c';
        }
        if (jobErrorAtEof == 2)
            payload = QByteArray::fromHex("c103021b45");
        else if (jobErrorAtEof == 5)
            payload = QByteArray::fromHex("2a");
        if (!batchRecords)
            sendRecord(peer, printRecord(payload));
        const int expectedBeforeFinal = batchRecords ? 2 : 1;
        const auto ack = QByteArray::fromHex("000a12a0010204000001ffef");
        QTRY_COMPARE(readPeer().count(ack), expectedBeforeFinal);
        QCOMPARE(jobs->count(), 0);
        const QDir outputDirectory(directory.path());
        QVERIFY(outputDirectory.entryList(QDir::Files).isEmpty());

#ifdef Q_OS_LINUX
        if (forceWriteFailure) {
            struct rlimit original;
            QVERIFY(getrlimit(RLIMIT_FSIZE, &original) == 0);
            const auto prior = std::signal(SIGXFSZ, SIG_IGN);
            QVERIFY(prior != SIG_ERR);
            const auto restore = qScopeGuard([&] {
                setrlimit(RLIMIT_FSIZE, &original);
                std::signal(SIGXFSZ, prior);
            });
            struct rlimit limited = original;
            limited.rlim_cur = 3;
            QVERIFY(setrlimit(RLIMIT_FSIZE, &limited) == 0);
            sendRecord(peer, printRecord(QByteArray(1, '\0')));
            QTRY_VERIFY(readPeer().contains(ScsPrinter::response(1, false) + QByteArray::fromHex("ffef")));
            QCOMPARE(received.count(ack), 1);
            QCOMPARE(jobs->count(), 0);
            QVERIFY(jobStatus->text().contains("Could not save"));
            QVERIFY(outputDirectory.entryList(QDir::Files).isEmpty());
            return;
        }
#else
        Q_UNUSED(forceWriteFailure);
#endif

        if (jobErrorAtEof) {
            if (jobErrorAtEof == 3) {
                sendRecord(peer, QByteArray::fromHex("000612a20101"));
                QTRY_VERIFY(jobStatus->text().contains("Invalid printer record length or type"));
            }
            if (jobErrorAtEof >= 2 && jobErrorAtEof != 4)
                sendRecord(peer, printRecord(QByteArray(1, '\0')));
            else if (jobErrorAtEof == 4) {
                sendRecord(peer, printRecord({}, 2));
                QTRY_VERIFY(readPeer().contains(ScsPrinter::response(2, true) + QByteArray::fromHex("ffef")));
            }
            if (jobErrorAtEof == 3)
                QTRY_VERIFY(readPeer().contains(ScsPrinter::response(1, false) + QByteArray::fromHex("ffef")));
            if (jobErrorAtEof >= 4)
                QTRY_VERIFY(jobStatus->text().isEmpty());
            peer->disconnectFromHost();
            QTRY_COMPARE(start->text(), QStringLiteral("Connect"));
            QVERIFY(outputDirectory.entryList(QDir::Files).isEmpty());
            QVERIFY(!status->text().isEmpty());
            if (jobErrorAtEof == 1)
                QVERIFY(jobStatus->text().contains("incomplete job was discarded"));
            else if (jobErrorAtEof == 2)
                QVERIFY(jobStatus->text().contains("ASCII Transparency command (ATRN, 0x03)"));
            else if (jobErrorAtEof == 3)
                QVERIFY(jobStatus->text().contains("Invalid printer record length or type"));
            else
                QVERIFY(jobStatus->text().isEmpty());
            return;
        }

        sendRecord(peer, printRecord(QByteArray(1, '\0')));
        if (closeAfterFinalRecord) {
            peer->disconnectFromHost();
            QTRY_COMPARE(start->text(), QStringLiteral("Connect"));
        } else {
            QTRY_COMPARE(readPeer().count(ack), expectedBeforeFinal + 1);
        }
        QCOMPARE(jobs->count(), 1);
        const auto expected = batchRecords ? QStringLiteral("AB")
            : doubleByte ? QStringLiteral("日本\n") : QStringLiteral("HELLO\n");
        if (!checkFullPage && !checkFixedPitch)
            QCOMPARE(preview->toPlainText(), expected);
        if (previewOnly) {
            QVERIFY(outputDirectory.entryList(QDir::Files).isEmpty());
            if (!closeAfterFinalRecord) {
                sendRecord(peer, printRecord(QByteArray::fromHex("c1")));
                sendRecord(peer, printRecord({}));
                QTRY_COMPARE(readPeer().count(ack), 4);
                QCOMPARE(preview->toPlainText(), QStringLiteral("A"));
                jobs->setCurrentRow(1);
                QCOMPARE(preview->toPlainText(), expected);

                sendRecord(peer, printRecord(QByteArray::fromHex("c2")));
                sendRecord(peer, printRecord({}));
                QTRY_COMPARE(readPeer().count(ack), 6);
                QCOMPARE(jobs->count(), 3);
                QCOMPARE(preview->toPlainText(), expected);
                for (int i = 0; i < 100; ++i) {
                    sendRecord(peer, printRecord(QByteArray::fromHex("c4")));
                    sendRecord(peer, printRecord({}));
                }
                QTRY_COMPARE(readPeer().count(ack), 206);
                QCOMPARE(jobs->count(), 100);
                jobs->setCurrentRow(0);
                QCOMPARE(preview->toPlainText(), QStringLiteral("D"));
                start->click();
                QCOMPARE(status->text(), QStringLiteral("Disconnected"));
                QCOMPARE(jobs->count(), 100);
                QCOMPARE(preview->toPlainText(), QStringLiteral("D"));
            }
            return;
        }
        const auto files = outputDirectory.entryList({extension}, QDir::Files);
        QCOMPARE(files.size(), 1);
        QFile handle(outputDirectory.filePath(files.first()));
        QVERIFY(handle.open(QIODevice::ReadOnly));
        const auto content = handle.readAll();
        if (format == 0)
            QCOMPARE(content, expected.toUtf8());
        else
            QVERIFY(content.startsWith("%PDF-"));
        if (checkFullPage) {
            static const QRegularExpression page(QStringLiteral(R"((?m)^/Type /Page\r?$)"));
            auto matches = page.globalMatch(QString::fromLatin1(content));
            QVERIFY(matches.hasNext());
            matches.next();
            QVERIFY(!matches.hasNext());
        }
        if (checkFixedPitch) {
            QProcess process;
            process.start(extractor, {QStringLiteral("-bbox"), handle.fileName(), QStringLiteral("-")});
            QVERIFY(process.waitForFinished(5000));
            const auto errors = process.readAllStandardError();
            QVERIFY2(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0, errors.constData());
            QXmlStreamReader xml(process.readAllStandardOutput());
            QList<qreal> advances;
            while (!xml.atEnd()) {
                xml.readNext();
                if (!xml.isStartElement() || xml.name() != QStringLiteral("word"))
                    continue;
                const auto left = xml.attributes().value("xMin").toDouble();
                const auto right = xml.attributes().value("xMax").toDouble();
                const auto word = xml.readElementText();
                if (word.size() == 132 || word.size() == 10)
                    advances.append((right - left) / word.size());
            }
            QCOMPARE(advances.size(), 2);
            QVERIFY(qAbs(advances.first() - advances.last()) < 0.1);
        }
        if (!closeAfterFinalRecord) {
            start->click();
            QCOMPARE(status->text(), QStringLiteral("Disconnected"));
        }
    }
};

QTEST_MAIN(TestPrinterSession)
#include "test_printer_session.moc"
