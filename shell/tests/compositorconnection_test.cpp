// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The lasting connection of the compositor's clients
// (src/compositorconnection.h), against a server that comes, goes, falls
// silent and says nonsense.

#include "compositorconnection.h"

#include <QCoreApplication>
#include <QFile>
#include <QLocalServer>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <memory>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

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
        QList<qsizetype> caughtUp; // how many lines were out by then
        connect(&connection, &CompositorConnection::line, this, [&got](const QByteArray& line) { got.append(line); });
        connect(&connection, &CompositorConnection::caughtUp, this, [&] { caughtUp.append(got.size()); });
        connection.open(m_path);
        QLocalSocket* client = server.accept();
        QVERIFY(client);
        client->write("one\n\ntwo\nthr");
        QTRY_VERIFY(got.contains("two"));
        client->write("ee\n");
        QTRY_COMPARE(got, expected);
        QCOMPARE(caughtUp, QList<qsizetype>({ expected.size() - 1, expected.size() }));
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

    // The newline that ends a line too long doesn't make it acceptable.
    void refusesLongLines_data()
    {
        QTest::addColumn<bool>("newest");
        QTest::addColumn<QByteArray>("ending");
        QTest::addColumn<qsizetype>("length"); // of the line emitted, if any
        QTest::newRow("all, at the limit") << false << QByteArray("\n") << qsizetype(1024 * 1024);
        QTest::newRow("all, over it") << false << QByteArray("x\nnext\n") << qsizetype(-1);
        QTest::newRow("newest, at the limit") << true << QByteArray("\nnext\n") << qsizetype(4);
        // Too long even if a newer one would have replaced it.
        QTest::newRow("newest, over it") << true << QByteArray("x\nnext\n") << qsizetype(-1);
    }

    void refusesLongLines()
    {
        QFETCH(bool, newest);
        QFETCH(QByteArray, ending);
        QFETCH(qsizetype, length);
        Server server(m_path);
        CompositorConnection connection(
            newest ? CompositorConnection::Lines::Newest : CompositorConnection::Lines::All);
        QSignalSpy disconnected(&connection, &CompositorConnection::disconnected);
        QSignalSpy caughtUp(&connection, &CompositorConnection::caughtUp);
        QList<qsizetype> got;
        connect(&connection, &CompositorConnection::line, this,
            [&got](const QByteArray& line) { got.append(line.size()); });
        connection.open(m_path);
        QLocalSocket* client = server.accept();
        QVERIFY(client);
        client->write(QByteArray(1024 * 1024, 'x'));
        QTRY_COMPARE(client->bytesToWrite(), 0);
        QTest::qWait(50); // read up to here: what follows arrives on its own
        QCOMPARE(disconnected.count(), 0);
        client->write(ending);
        QTRY_VERIFY(disconnected.count() + caughtUp.count() > 0);
        QCOMPARE(got, length < 0 ? QList<qsizetype>() : QList<qsizetype> { length });
        QCOMPARE(disconnected.count(), length < 0 ? 1 : 0);
    }

    // Its queue of connections is full: nobody refuses, nobody answers.
    void leavesAStuckServer()
    {
        const int listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        const int first = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        const auto closeSockets = qScopeGuard([listener, first] {
            ::close(listener);
            ::close(first);
        });
        if (listener < 0 || first < 0) {
            QFAIL("no sockets");
        }
        sockaddr_un address {};
        address.sun_family = AF_UNIX;
        qstrncpy(address.sun_path, QFile::encodeName(m_path).constData(), sizeof(address.sun_path));
        const auto* name = reinterpret_cast<const sockaddr*>(&address);
        QCOMPARE(bind(listener, name, sizeof(address)), 0);
        QCOMPARE(listen(listener, 0), 0);
        QCOMPARE(::connect(first, name, sizeof(address)), 0);

        CompositorConnection connection;
        QSignalSpy unavailable(&connection, &CompositorConnection::unavailable);
        connection.open(m_path);
        QTest::qWait(100);
        QCOMPARE(unavailable.count(), 0);
        QVERIFY(!connection.isConnected());
        QTRY_COMPARE_WITH_TIMEOUT(unavailable.count(), 1, 5000);
        // Room again: the next attempt gets through.
        ::close(accept(listener, nullptr, nullptr));
        QTRY_VERIFY(connection.isConnected());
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

    // One command can be too much by itself, with nothing waiting.
    void refusesLongCommands()
    {
        Server server(m_path);
        CompositorConnection connection;
        QSignalSpy disconnected(&connection, &CompositorConnection::disconnected);
        connection.open(m_path);
        QLocalSocket* client = server.accept();
        QVERIFY(client);
        QTRY_VERIFY(connection.isConnected());
        const QByteArray longest(65535, 'x'); // and its newline
        QVERIFY(connection.send(longest));
        QTRY_VERIFY(client->canReadLine());
        QCOMPARE(client->readAll(), longest + '\n');
        QVERIFY(!connection.send(longest + 'x'));
        QCOMPARE(disconnected.count(), 1);
        QVERIFY(server.accept()); // it comes back
        QTRY_VERIFY(connection.isConnected());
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

    // Nothing left of what it was doing: neither the next attempt nor half
    // a line.
    void closesInTheMiddle()
    {
        CompositorConnection connection;
        QSignalSpy connected(&connection, &CompositorConnection::connected);
        QSignalSpy unavailable(&connection, &CompositorConnection::unavailable);
        QByteArrayList got;
        connect(&connection, &CompositorConnection::line, this, [&got](const QByteArray& line) { got.append(line); });
        connection.open(m_path);
        QTRY_COMPARE(unavailable.count(), 1);
        connection.close();
        Server server(m_path);
        QTest::qWait(1200); // longer than a retry
        QCOMPARE(connected.count(), 0);

        connection.open(m_path);
        QLocalSocket* client = server.accept();
        QVERIFY(client);
        client->write("one\nhal");
        QTRY_COMPARE(got, QByteArrayList { "one" });
        connection.close();
        connection.open(m_path);
        client = server.accept();
        QVERIFY(client);
        client->write("two\n");
        QTRY_COMPARE(got, QByteArrayList({ "one", "two" }));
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
