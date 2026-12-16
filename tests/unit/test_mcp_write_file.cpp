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

#include "agent/tool_definitions.h"
#include "mcp/McpSessionRegistry.h"
#include "mcp/McpToolHandler.h"
#include <QApplication>
#include <QFile>
#include <QJsonArray>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#ifdef Q_OS_LINUX
#include <csignal>
#include <sys/resource.h>
#endif

class TestMcpWriteFile : public QObject {
    Q_OBJECT

  private slots:
    void init();
    void cleanup();
    void testMissingContentLeavesFileUntouched_data();
    void testMissingContentLeavesFileUntouched();
    void testEmptyContentTruncates();
    void testStorageFailurePreservesExistingFile();
    void testReadFilePreservesTextEncodingAndLineEndings();
    void testReadFileRejectsMalformedAndBinaryInputs();

  private:
    static QString resultText(const QJsonObject &result);
    static QByteArray readAll(const QString &path);

    QTemporaryDir *m_dir = nullptr;
    mcp::McpSessionRegistry *m_registry = nullptr;
    mcp::McpToolHandler *m_handler = nullptr;
};

static const QByteArray kOriginal = QByteArrayLiteral("original content");

QString TestMcpWriteFile::resultText(const QJsonObject &result) {
    return result.value("content").toArray().first().toObject().value("text").toString();
}

QByteArray TestMcpWriteFile::readAll(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QByteArray();
    return f.readAll();
}

void TestMcpWriteFile::init() {
    m_dir = new QTemporaryDir();
    QVERIFY(m_dir->isValid());
    m_registry = new mcp::McpSessionRegistry();
    m_handler = new mcp::McpToolHandler(m_registry);
}

void TestMcpWriteFile::cleanup() {
    delete m_handler;
    delete m_registry;
    delete m_dir;
}

// A call without a string "content" must fail and must not truncate an
// existing file.
void TestMcpWriteFile::testMissingContentLeavesFileUntouched_data() {
    QTest::addColumn<QJsonValue>("content");
    QTest::newRow("absent") << QJsonValue(QJsonValue::Undefined);
    QTest::newRow("null") << QJsonValue(QJsonValue::Null);
    QTest::newRow("number") << QJsonValue(42);
}

void TestMcpWriteFile::testMissingContentLeavesFileUntouched() {
    QFETCH(QJsonValue, content);
    const QString path = m_dir->filePath("target.txt");
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(kOriginal);
    }

    QJsonObject args{{"path", path}};
    if (!content.isUndefined())
        args.insert("content", content);
    const QJsonObject result = m_handler->callTool(agent::kToolWriteFile, args);

    QVERIFY(result.value("isError").toBool());
    QVERIFY2(resultText(result).contains("content"), qPrintable(resultText(result)));
    QCOMPARE(readAll(path), kOriginal);
}

// An explicit empty string is a valid request to empty the file.
void TestMcpWriteFile::testEmptyContentTruncates() {
    const QString path = m_dir->filePath("target.txt");
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(kOriginal);
    }

    const QJsonObject result = m_handler->callTool(
        agent::kToolWriteFile, QJsonObject{{"path", path}, {"content", QString()}});

    QVERIFY2(!result.value("isError").toBool(), qPrintable(resultText(result)));
    QCOMPARE(readAll(path), QByteArray());
}

void TestMcpWriteFile::testStorageFailurePreservesExistingFile() {
#ifdef Q_OS_LINUX
    const QString path = m_dir->filePath("target.txt");
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(kOriginal), kOriginal.size());
    }
    QJsonObject result;
    {
        struct rlimit original;
        QVERIFY(getrlimit(RLIMIT_FSIZE, &original) == 0);
        const auto signalHandler = std::signal(SIGXFSZ, SIG_IGN);
        QVERIFY(signalHandler != SIG_ERR);
        const auto restore = qScopeGuard([&] {
            setrlimit(RLIMIT_FSIZE, &original);
            std::signal(SIGXFSZ, signalHandler);
        });
        struct rlimit limited = original;
        limited.rlim_cur = 3;
        QVERIFY(setrlimit(RLIMIT_FSIZE, &limited) == 0);
        result = m_handler->callTool(agent::kToolWriteFile,
                                    {{"path", path}, {"content", "replacement bytes"}});
    }
    QVERIFY(result.value("isError").toBool());
    QVERIFY(resultText(result).contains("file"));
    QCOMPARE(readAll(path), kOriginal);
#else
    QSKIP("This test injects a Linux file size limit to force a partial write.");
#endif
}

void TestMcpWriteFile::testReadFilePreservesTextEncodingAndLineEndings() {
    const auto expected = QStringLiteral("café\r\n");
    QFile file(m_dir->filePath("encoded.txt"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    const QByteArray utf16 = QByteArray::fromHex("FFFE630061006600E9000D000A00");
    QCOMPARE(file.write(utf16), utf16.size());
    file.close();
    const auto bom = m_handler->callTool(agent::kToolReadFile, {{"path", file.fileName()}});
    QVERIFY2(!bom.value("isError").toBool(), qPrintable(resultText(bom)));
    QCOMPARE(resultText(bom), expected);

    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    const QByteArray latin1 = QByteArray::fromHex("636166E90D0A");
    QCOMPARE(file.write(latin1), latin1.size());
    file.close();
    const auto override = m_handler->callTool(agent::kToolReadFile, {
        {"path", file.fileName()}, {"encoding", "ISO-8859-1"},
    });
    QVERIFY2(!override.value("isError").toBool(), qPrintable(resultText(override)));
    QCOMPARE(resultText(override), expected);
}

void TestMcpWriteFile::testReadFileRejectsMalformedAndBinaryInputs() {
    QFile file(m_dir->filePath("incomplete.txt"));
    for (const auto &data : {QByteArray::fromHex("61C3"), QByteArray::fromHex("610062")}) {
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(data), data.size());
        file.close();
        const auto result = m_handler->callTool(agent::kToolReadFile, {{"path", file.fileName()}});
        QVERIFY2(result.value("isError").toBool(), qPrintable(resultText(result)));
        QVERIFY(resultText(result).contains("not valid text"));
    }
    const auto invalid = m_handler->callTool(agent::kToolReadFile, {
        {"path", file.fileName()}, {"encoding", false},
    });
    QVERIFY(invalid.value("isError").toBool());
    QVERIFY(resultText(invalid).contains("encoding must be a string"));
}

QTEST_MAIN(TestMcpWriteFile)
#include "test_mcp_write_file.moc"
