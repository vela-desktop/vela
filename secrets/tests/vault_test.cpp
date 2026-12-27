// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "vault.h"

#include <QDBusConnection>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QTest>

#include <cstring>
#include <unistd.h>

using namespace Qt::StringLiterals;

namespace {

// Use the real QProcess framing and lifetime. The test binary substitutes
// only its own --worker branch, with no libsecret or desktop connection.
int fixture()
{
    QFile input;
    QFile output;
    if (!input.open(STDIN_FILENO, QIODevice::ReadOnly | QIODevice::Unbuffered)
        || !output.open(STDOUT_FILENO, QIODevice::WriteOnly | QIODevice::Unbuffered)
        || !qgetenv("SECRET_SERVICE_BUS_NAME").startsWith(':'))
        return 1;
    const auto request = QJsonDocument::fromJson(input.readLine(8192)).object();
    const auto action = request.value(u"action").toString();
    if (action == u"lock") {
        return output.write(R"({"state":"locked","result":"ok"})") > 0 ? 0 : 1;
    }
    if (action == u"list" || action == u"unlock") {
        return output.write(R"({"state":"ready","result":"ok","entries":[{"label":"Current"}]})") > 0 ? 0 : 1;
    }
    if (action != u"import" || request.value(u"size").toInt() != 7 || input.read(7) != "fixture") return 1;
    const auto dir = qEnvironmentVariable("VELA_IMPORT_RUNTIME");
    if (dir.isEmpty()) return 1;
    QFile marker(dir + u"/pending"_s);
    if (!marker.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return 1;
    marker.close();
    if (!input.read(1).isEmpty()) return 1; // wait for cancellation
    if (request.value(u"id").toString() == u"crash") return 1;
    return output.write(R"({"state":"ready","result":"interrupted","entries":[{"label":"Obsolete"}],)"
                        R"("copied":2,"skipped":3,"failed":1})")
            > 0
        ? 0
        : 1;
}

QStringList scratch()
{
    return QDir(qEnvironmentVariable("XDG_RUNTIME_DIR")).entryList({ u"vela-import-*"_s }, QDir::Dirs);
}

bool pending()
{
    const auto dirs = scratch();
    return dirs.size() == 1
        && QFile::exists(qEnvironmentVariable("XDG_RUNTIME_DIR") + u'/' + dirs.first() + u"/pending"_s);
}

} // namespace

class VaultTest : public QObject {
    Q_OBJECT

private slots:
    void lockUnlock()
    {
        const auto service = u"org.freedesktop.secrets"_s;
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerService(service));
        Vault vault;
        vault.refresh();
        QTRY_COMPARE(vault.state(), u"ready"_s);
        vault.lock();
        QTRY_COMPARE(vault.state(), u"locked"_s);
        QVERIFY(vault.entries().isEmpty());
        QVERIFY(vault.message().isEmpty());
        vault.unlock();
        QTRY_COMPARE(vault.state(), u"ready"_s);
        QCOMPARE(vault.entries().size(), 1);
        QVERIFY(vault.message().isEmpty());
        QVERIFY(bus.unregisterService(service));
    }

    void interrupted_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::newRow("cancel") << u"cancel"_s;
        QTest::newRow("owner gone") << u"gone"_s;
        QTest::newRow("no reply") << u"crash"_s;
    }

    void interrupted()
    {
        QFETCH(QString, mode);
        const auto service = u"org.freedesktop.secrets"_s;
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerService(service));
        Vault vault;
        bool obsolete = false;
        connect(&vault, &Vault::contentsChanged, &vault, [&] {
            const auto entries = vault.entries();
            for (const auto& entry : entries)
                if (entry.toMap().value(u"label"_s) == u"Obsolete"_s) obsolete = true;
        });
        vault.refresh();
        QTRY_COMPARE(vault.state(), u"ready"_s);
        QCOMPARE(vault.entries().size(), 1);
        vault.importFrom(mode, u"fixture"_s);
        QTRY_VERIFY(pending());
        if (mode == u"gone") {
            QVERIFY(bus.unregisterService(service));
        } else {
            vault.cancel();
        }
        QTRY_VERIFY(!vault.busy());
        QVERIFY(!obsolete);
        QVERIFY(scratch().isEmpty());
        QVERIFY(!vault.message().contains(u"fixture"));
        if (mode == u"gone") {
            QVERIFY(vault.error());
            QVERIFY(vault.message().contains(u"service changed"));
            QVERIFY(vault.entries().isEmpty());
        } else {
            QVERIFY(vault.message().contains(u"Cancelled"));
            QTRY_COMPARE(vault.state(), u"ready"_s);
            QVERIFY(bus.unregisterService(service));
        }
        QCOMPARE(vault.message().contains(u"Imported 2"), mode != u"crash");
        QCOMPARE(vault.message().contains(u"Skipped 3"), mode != u"crash");
        QCOMPARE(vault.message().contains(u"Could not copy 1"), mode != u"crash");
    }
};

int main(int argc, char** argv)
{
    if (qgetenv("VELA_TEST_PRIVATE_BUS") != "1" || qEnvironmentVariableIsEmpty("XDG_RUNTIME_DIR")) return 1;
    if (argc == 2 && std::strcmp(argv[1], "--worker") == 0) return fixture();
    QCoreApplication app(argc, argv);
    VaultTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "vault_test.moc"
