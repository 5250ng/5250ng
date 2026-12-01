#include "mcp/McpServer.h"
#include <QApplication>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTcpServer>
#include <QtTest/QtTest>

class TestMcpServerBusyPort : public QObject {
    Q_OBJECT
  private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }
    void busyPortFailsToStart() {
        QTcpServer blocker;
        QVERIFY(blocker.listen(QHostAddress::LocalHost, 0));
        mcp::McpServer server;
        QSignalSpy errors(&server, &mcp::McpServer::error);
        QVERIFY(!server.start(blocker.serverPort()));
        QVERIFY(!server.isRunning());
        QCOMPARE(errors.count(), 1);
        qInfo() << errors.first().first().toString();
        blocker.close();
        QVERIFY(server.start(blocker.serverPort()));
        QVERIFY(server.isRunning());
        server.stop();
    }
};
QTEST_MAIN(TestMcpServerBusyPort)
#include "test_mcp_server_busy_port.moc"
