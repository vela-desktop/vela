// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The lasting connection of the compositor's clients
// (src/compositorconnection.h), against a server that comes, goes, falls
// silent and says nonsense.

#include "compositorconnection.h"

#include <QCoreApplication>
#include <QLocalServer>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

namespace {

struct Server {
    explicit Server(const QString& path) { listening = server.listen(path); }
    // The next client, or nothing.
    QLocalSocket* accept()
    {
        return QTest::qWaitFor([this] { return server.hasPendingConnections(); }) ? server.nextPendingConnection()
                                                                                  : nullptr;
    }
    QLocalServer server;
    bool listening = false;
};

} // namespace

class CompositorConnectionTest : public QObject {
    Q_OBJECT

private slots:
    void init()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        m_path = m_dir->filePath(QStringLiteral("socket"));
    }

    // There before the other side, and still there after it restarts.
    void comesBack()
    {
        CompositorConnection connection;
        QSignalSpy connected(&connection, &CompositorConnection::connected);
        QSignalSpy disconnected(&connection, &CompositorConnection::disconnected);
        QSignalSpy unavailable(&connection, &CompositorConnection::unavailable);
        QVERIFY(!connection.send("early"));
        connection.open(m_path);
        QTRY_COMPARE(unavailable.count(), 1);
        QCOMPARE(connected.count(), 0);

        auto server = std::make_unique<Server>(m_path);
        QVERIFY(server->listening);
        QTRY_COMPARE(connected.count(), 1);
        QVERIFY(connection.isConnected());
        QCOMPARE(disconnected.count(), 0);

        server.reset();
        QTRY_COMPARE(disconnected.count(), 1);
        QVERIFY(!connection.isConnected());
        QVERIFY(!connection.send("lost"));

        server = std::make_unique<Server>(m_path);
        QVERIFY(server->listening);
        QTRY_COMPARE(connected.count(), 2);
        // Nothing from before is sent again.
        QLocalSocket* client = server->accept();
        QVERIFY(client);
        QVERIFY(connection.send("now"));
        QTRY_VERIFY(client->canReadLine());
        QCOMPARE(client->readAll(), QByteArray("now\n"));
        QCOMPARE(disconnected.count(), 1);
    }

    void lines_data()
    {
        QTest::addColumn<bool>("newest");
        QTest::addColumn<QByteArrayList>("expected");
        QTest::newRow("all") << false << QByteArrayList { "one", "", "two", "three" };
        QTest::newRow("newest") << true << QByteArrayList { "two", "three" };
    }

    void lines()
    {
        QFETCH(bool, newest);
        QFETCH(QByteArrayList, expected);
        Server server(m_path);
        CompositorConnection connection(
            newest ? CompositorConnection::Lines::Newest : CompositorConnection::Lines::All);
        QByteArrayList got;
        connect(&connection, &CompositorConnection::line, this, [&got](const QByteArray& line) { got.append(line); });
        connection.open(m_path);
        QLocalSocket* client = server.accept();
        QVERIFY(client);
        client->write("one\n\ntwo\nthr");
        QTRY_VERIFY(got.contains("two"));
        client->write("ee\n");
        QTRY_COMPARE(got, expected);
    }

    // A line can make its reader give up: those behind it are gone too.
    void dropsWhileReading()
    {
        Server server(m_path);
        CompositorConnection connection;
        QSignalSpy disconnected(&connection, &CompositorConnection::disconnected);
        QByteArrayList got;
        connect(&connection, &CompositorConnection::line, this, [&](const QByteArray& line) {
            got.append(line);
            connection.drop();
        });
        connection.open(m_path);
        QLocalSocket* client = server.accept();
        QVERIFY(client);
        client->write("one\ntwo\n");
        QTRY_COMPARE(disconnected.count(), 1);
        connection.drop(); // again, waiting to retry: nothing
        QCOMPARE(got, QByteArrayList { "one" });
        QCOMPARE(disconnected.count(), 1);
        QVERIFY(server.accept()); // it comes back
        QTRY_VERIFY(connection.isConnected());
    }

    void refusesEndlessLines()
    {
        Server server(m_path);
        CompositorConnection connection;
        QSignalSpy disconnected(&connection, &CompositorConnection::disconnected);
        QSignalSpy line(&connection, &CompositorConnection::line);
        connection.open(m_path);
        QLocalSocket* client = server.accept();
        QVERIFY(client);
        client->write(QByteArray(1024 * 1024 + 1, 'x'));
        QTRY_COMPARE(disconnected.count(), 1);
        QCOMPARE(line.count(), 0);
    }

    // One call is one command, or none.
    void sendsOneLine()
    {
        Server server(m_path);
        CompositorConnection connection;
        connection.open(m_path);
        QLocalSocket* client = server.accept();
        QVERIFY(client);
        QTRY_VERIFY(connection.isConnected());
        for (const QByteArray& bad : { QByteArray(), QByteArray("a\nb"), QByteArray("a\r"), QByteArray("a\0b", 3) }) {
            QVERIFY(!connection.send(bad));
        }
        QVERIFY(connection.isConnected());
        QVERIFY(connection.send("a b"));
        QTRY_VERIFY(client->canReadLine());
        QCOMPARE(client->readAll(), QByteArray("a b\n"));
    }

    // The other side stopped reading: what waits doesn't grow for ever.
    void givesUpOnASilentReader()
    {
        Server server(m_path);
        CompositorConnection connection;
        QSignalSpy disconnected(&connection, &CompositorConnection::disconnected);
        connection.open(m_path);
        QLocalSocket* client = server.accept();
        QVERIFY(client);
        client->setReadBufferSize(1);
        QTRY_VERIFY(connection.isConnected());
        const QByteArray command(4096, 'x');
        int sent = 0;
        while (sent < 10000 && connection.send(command)) {
            ++sent;
            QCoreApplication::processEvents();
        }
        QVERIFY(sent > 0 && sent < 10000);
        QCOMPARE(disconnected.count(), 1);
        QVERIFY(!connection.isConnected());
    }

    void closes()
    {
        Server server(m_path);
        CompositorConnection connection;
        QSignalSpy connected(&connection, &CompositorConnection::connected);
        QSignalSpy disconnected(&connection, &CompositorConnection::disconnected);
        connection.open(m_path);
        QTRY_COMPARE(connected.count(), 1);
        connection.close();
        QVERIFY(!connection.isConnected());
        QTest::qWait(1200); // longer than a retry
        QCOMPARE(connected.count(), 1);
        QCOMPARE(disconnected.count(), 0);
        connection.open(m_path);
        QTRY_COMPARE(connected.count(), 2);
    }

    // As a member, it goes after the rest of its owner.
    void saysNothingWhenDestroyed()
    {
        const Server server(m_path);
        auto connection = std::make_unique<CompositorConnection>();
        QSignalSpy disconnected(connection.get(), &CompositorConnection::disconnected);
        connection->open(m_path);
        QTRY_VERIFY(connection->isConnected());
        connection.reset();
        QCOMPARE(disconnected.count(), 0);
    }

private:
    std::unique_ptr<QTemporaryDir> m_dir;
    QString m_path;
};

QTEST_GUILESS_MAIN(CompositorConnectionTest)
#include "compositorconnection_test.moc"
