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

#include "network/hostserver/password_encrypt.h"
#include "core/codepage.h"
#include "network/tn5250_qt/client/ibmrseed.h"
#include "logger/logger.h"
#include <QByteArray>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

using tn5250::client::IBMRSeed;

class TestIBMRSeed : public QObject {
    Q_OBJECT

  private slots:
    void testRFC4777Vector();
    void testPasswordSubstituteWithoutLegacyProvider();
    void testSha1Substitute();
    void testSha512Substitute_data();
    void testSha512Substitute();
    void testJTOpenVectors_data();
    void testJTOpenVectors();
    void testEscapeNewEnviron();
    void testGenerateClientSeed();
    void testEncryptPasswordDoesNotLogPasswordSubstitute();
};

void TestIBMRSeed::testRFC4777Vector() {
    // RFC 4777 Section 5 test vector
    QString userId = "USER123";
    QString password = "ABCDEFG";
    QByteArray serverSeed = QByteArray::fromHex("7D4C2319F28004B2");
    QByteArray clientSeed = QByteArray::fromHex("08BEF662D851F4B1");
    QByteArray expected = QByteArray::fromHex("5A58BD50E4DD9B5F");

    QByteArray result = IBMRSeed::encryptPassword(userId, password,
                                                  serverSeed, clientSeed);

    QCOMPARE(result.toHex(), expected.toHex());
}

void TestIBMRSeed::testPasswordSubstituteWithoutLegacyProvider() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QFile config(dir.filePath("openssl.cnf"));
    const QByteArray contents =
        "openssl_conf = init\n"
        "[init]\n"
        "providers = providers\n"
        "[providers]\n"
        "null = use_null\n"
        "[use_null]\n"
        "activate = 1\n";
    QVERIFY(config.open(QIODevice::WriteOnly));
    QCOMPARE(config.write(contents), contents.size());
    config.close();

    // Explicit provider configuration disables default auto-loading. Use an
    // empty module directory in the child so it cannot load legacy dynamically.
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert("OPENSSL_CONF", config.fileName());
    environment.insert("OPENSSL_MODULES", dir.path());

    QProcess test;
    test.setProcessEnvironment(environment);
    test.setProcessChannelMode(QProcess::MergedChannels);
    test.start(QCoreApplication::applicationFilePath(), {"testJTOpenVectors"});
    QVERIFY2(test.waitForFinished(10000), qPrintable(test.errorString()));
    QCOMPARE(test.exitStatus(), QProcess::NormalExit);
    const auto output = test.readAll();
    QVERIFY2(test.exitCode() == 0, output.constData());
}

void TestIBMRSeed::testSha1Substitute() {
    using tn5250::client::PasswordSubstitute;
    const core::CodePage cp(core::CodePage::ID::CP037);
    const auto server = QByteArray::fromHex("3e3a71c78795e5f5");
    const auto client = QByteArray::fromHex("b1c806d5d377d994");
    // RFC 4777 §5.2, including case-sensitive password and padded user ID.
    QCOMPARE(IBMRSeed::substitutePassword(PasswordSubstitute::Sha1, "user123", "AbCdEfGh123?+",
                                          server, client, cp).toHex(),
             QByteArray("e7fab5f034beda42e91f439dd07532a24140e3dd"));
    QVERIFY(IBMRSeed::substitutePassword(PasswordSubstitute::Sha1, "user123", "AbCdEfGh123?+",
                                         server.chopped(1), client, cp).isEmpty());
    QVERIFY(IBMRSeed::substitutePassword(PasswordSubstitute::Des, "user123", "AbCdEfGh123?+",
                                         server, client, cp).isEmpty());
}

void TestIBMRSeed::testSha512Substitute_data() {
    QTest::addColumn<QString>("password");
    QTest::addColumn<QByteArray>("expected");
    // Generated with IBM JTOpen 21.0.7 using synthetic passwords and seeds.
    QTest::newRow("Unicode password") << QStringLiteral("SyntheticÅ8") << QByteArray(
        "ce801fec3d98d106a3ab34541bf2f4c156213d33fa3fed5522e559f6814d7f810"
        "a422fa5cb9609a79d27ce54a908796f4a4e58a24a995cdff6d03eea6e9113e8");
    QTest::newRow("short password salt padding") << QStringLiteral("Å7") << QByteArray(
        "a49a4636ed0c54ca91de3c15af50c20be8b81b43291e26d8aa26ad0954d8c432"
        "1f9636e040eec33dfea50d3f219e856cc67ac9efc2316a44bb9eb827dc2e7a42");
}

void TestIBMRSeed::testSha512Substitute() {
    using tn5250::client::PasswordSubstitute;
    QFETCH(QString, password);
    QFETCH(QByteArray, expected);
    const core::CodePage cp(core::CodePage::ID::CP037);
    const auto server = QByteArray::fromHex("4142434445464748");
    const auto client = QByteArray::fromHex("5152535455565758");
    QCOMPARE(IBMRSeed::substitutePassword(PasswordSubstitute::Sha512, "testuser", password,
                                          server, client, cp).toHex(), expected);
}

void TestIBMRSeed::testEscapeNewEnviron() {
    // Test escaping of control bytes
    QByteArray input;
    input.append(static_cast<char>(0x00)); // VAR
    input.append(static_cast<char>(0x01)); // VALUE
    input.append(static_cast<char>(0x02)); // ESC
    input.append(static_cast<char>(0x03)); // USERVAR
    input.append(static_cast<char>(0x04)); // regular byte
    input.append(static_cast<char>(0xFF)); // IAC

    QByteArray escaped = IBMRSeed::escapeNewEnviron(input);

    // Each of bytes 0x00-0x03 should be prefixed with 0x02, 0xFF (IAC)
    // doubled (RFC 855), and 0x04 should remain as-is
    QByteArray expected;
    expected.append(static_cast<char>(0x02)); expected.append(static_cast<char>(0x00));
    expected.append(static_cast<char>(0x02)); expected.append(static_cast<char>(0x01));
    expected.append(static_cast<char>(0x02)); expected.append(static_cast<char>(0x02));
    expected.append(static_cast<char>(0x02)); expected.append(static_cast<char>(0x03));
    expected.append(static_cast<char>(0x04));
    expected.append(static_cast<char>(0xFF)); expected.append(static_cast<char>(0xFF));

    QCOMPARE(escaped.toHex(), expected.toHex());

    // Consecutive IACs, as in a binary seed: every one is doubled and none
    // is preceded by ESC.
    QCOMPARE(IBMRSeed::escapeNewEnviron(QByteArray::fromHex("11ffff35")).toHex(),
             QByteArray("11ffffffff35"));
}

void TestIBMRSeed::testGenerateClientSeed() {
    QByteArray seed1 = IBMRSeed::generateClientSeed();
    QByteArray seed2 = IBMRSeed::generateClientSeed();

    QCOMPARE(seed1.size(), 8);
    QCOMPARE(seed2.size(), 8);
    // Seeds should (almost certainly) be different
    QVERIFY(seed1 != seed2);
}

// The password substitute and the seeds are enough for an offline attack on
// the password, so debug logging (which can be saved and sent with a bug
// report, or read over MCP) must not contain it.
void TestIBMRSeed::testEncryptPasswordDoesNotLogPasswordSubstitute() {
    auto *log = logger::Logger::instance();
    log->enableConsoleOutput(false);
    log->setLogLevel(logger::LogLevel::Debug);

    QByteArray pwSub = IBMRSeed::encryptPassword(
        "USER123", "ABCDEFG", QByteArray::fromHex("7D4C2319F28004B2"),
        QByteArray::fromHex("08BEF662D851F4B1"));
    QCOMPARE(pwSub.size(), 8);

    const QString needle = QString::fromLatin1(pwSub.toHex());
    for (const QString &line : log->recentLogs())
        QVERIFY2(!line.contains(needle, Qt::CaseInsensitive), qPrintable(line));

    log->setLogLevel(logger::LogLevel::Info);
    log->enableConsoleOutput(true);
}

// Issue #273: user IDs and passwords of 9-10 characters were truncated to
// 8. Expected substitutes come from IBM JTOpen's own
// AS400ImplRemote.encryptPassword (jt400 21.0.7, called by reflection with
// blank-padded 10-byte EBCDIC buffers), client seed 0123456789abcdef and
// server seed fedcba9876543210.
void TestIBMRSeed::testJTOpenVectors_data() {
    QTest::addColumn<QString>("user");
    QTest::addColumn<QString>("password");
    QTest::addColumn<QByteArray>("expected");
    QTest::newRow("10-char user, 9-char pw") << "ABCDEFGHIJ" << "PASSWORD1" << QByteArray("cff50bafd0d635af");
    QTest::newRow("short user, 10-char pw") << "USER" << "PASSWORD12" << QByteArray("f356f58b475c5d6d");
    QTest::newRow("10-char user, short pw") << "LONGUSER10" << "SHORT" << QByteArray("929be830527ab925");
    QTest::newRow("9-char user, 10-char pw") << "ABCDEFGHI" << "ABCDEFGHIJ" << QByteArray("e5a7cef17ccc66ca");
    QTest::newRow("8-char pw") << "QSECOFR" << "QSECOFR0" << QByteArray("896efc7641988cfe");
    QTest::newRow("8-char user") << "TESTUSER" << "SECRET" << QByteArray("540263918ae73337");
    QTest::newRow("1-char both") << "A" << "B" << QByteArray("55145ebdbfd198bd");
    // JTOpen ignores what follows a blank, and user ID characters past 10
    QTest::newRow("blank in password") << "ABCDEFGHIJ" << "AB CD" << QByteArray("4992b451642d3649");
    QTest::newRow("11-char user") << "ABCDEFGHIJK" << "PASSWORD1" << QByteArray("cff50bafd0d635af");
}

void TestIBMRSeed::testJTOpenVectors() {
    QFETCH(QString, user);
    QFETCH(QString, password);
    QFETCH(QByteArray, expected);
    const QByteArray client = QByteArray::fromHex("0123456789abcdef");
    const QByteArray server = QByteArray::fromHex("fedcba9876543210");
    // RFC 4777 IBMRSEED (telnet) and the host server sign-on share the DES
    // substitute
    QCOMPARE(IBMRSeed::encryptPassword(user, password, server, client).toHex(), expected);
    // The host server sign-on rejects an ID past 10 characters instead, as
    // JTOpen's AS400 does before reaching this primitive (#450)
    if (user.size() > 10)
        QVERIFY(hostserver::PasswordEncrypt::encryptDES(user, password, client, server).isEmpty());
    else
        QCOMPARE(hostserver::PasswordEncrypt::encryptDES(user, password, client, server).toHex(), expected);
    // Lower case is folded to upper case as the host does at QPWDLVL 0-1
    QCOMPARE(IBMRSeed::encryptPassword(user.toLower(), password.toLower(), server, client).toHex(),
             expected);
}

QTEST_MAIN(TestIBMRSeed)
#include "test_ibmrseed.moc"
