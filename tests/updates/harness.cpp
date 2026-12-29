// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "harness.h"

#include <QDBusMetaType>
#include <utility>

static const char fakeUpdate[] = R"SH(#!/bin/sh
# The tests' vela-update: --check prints and records what check-output
# says; an install reports through the real vela-update-state.
printf '%s\n' "$*" >> "$FAKE/calls"
case " $* " in
*" --check "*)
    if [ -f "$FAKE/check-stubborn" ]; then trap '' TERM; fi
    # Like a stalled git fetch: a child that ignores TERM and holds stdout.
    if [ -f "$FAKE/check-orphan" ]; then
        (trap '' TERM; while :; do sleep 0.02; done) &
    fi
    while [ -f "$FAKE/check-hold" ]; do sleep 0.02; done
    if [ -f "$FAKE/check-output" ]; then
        cat "$FAKE/check-output"
        mkdir -p "$XDG_STATE_HOME/vela-update"
        cp "$FAKE/check-output" "$XDG_STATE_HOME/vela-update/.check.new"
        mv "$XDG_STATE_HOME/vela-update/.check.new" "$XDG_STATE_HOME/vela-update/check.json"
    fi
    exit "$(cat "$FAKE/check-exit" 2>/dev/null || echo 0)" ;;
esac
python3 -I "$STATE_HELPER" begin --pid $$ --action install --channel experimental
python3 -I "$STATE_HELPER" phase --pid $$ building
while [ ! -f "$FAKE/install-release" ]; do sleep 0.02; done
python3 -I "$STATE_HELPER" end --pid $$ --action install --channel experimental \
    --result "$(cat "$FAKE/install-result" 2>/dev/null || echo success)" --installed-version 0.1.1
)SH";

// A terminal that, like Konsole handing off to a running instance,
// returns at once; it runs the command only when terminal-runs exists.
static const char fakeTerminal[] = R"SH(#!/bin/sh
# Whole or not at all: the tests wait for the file, then read it.
printf '%s\n' "$@" > "$FAKE/terminal.new"
mv "$FAKE/terminal.new" "$FAKE/terminal"
if [ -f "$FAKE/terminal-runs" ]; then
    "$@" < /dev/null > /dev/null 2>&1 &
fi
)SH";

void FakeNetworkManager::set(uint metered, uint connectivity)
{
    m_metered = metered;
    m_connectivity = connectivity;
    QDBusMessage changed = QDBusMessage::createSignal(QStringLiteral("/org/freedesktop/NetworkManager"),
        QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("PropertiesChanged"));
    changed << QStringLiteral("org.freedesktop.NetworkManager")
            << QVariantMap { { QStringLiteral("Metered"), metered }, { QStringLiteral("Connectivity"), connectivity } }
            << QStringList {};
    QDBusConnection(QStringLiteral("fake-nm")).send(changed);
}

QString UpdatesBench::fake(const QString& name) const
{
    return m_home.filePath(QStringLiteral("fake/") + name);
}

QString UpdatesBench::state(const QString& name) const
{
    return m_home.filePath(QStringLiteral("state/vela-update/") + name);
}

bool UpdatesBench::write(const QString& path, const QByteArray& content)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(content) == content.size();
}

QByteArray UpdatesBench::read(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

void UpdatesBench::nextCheck(const QJsonObject& fields, int exitCode)
{
    QJsonObject check { { "schema_version", 2 }, { "channel", "experimental" }, { "status", "up-to-date" },
        { "installed_package", "vela-git" }, { "installed_version", "0.1.0.r1.gaaaaaaa-1" }, { "version", "0.1.0" },
        { "tag", "" }, { "commit", commitA }, { "source", "/src" }, { "changes", QJsonArray {} },
        { "changes_total", 0 }, { "notes", QJsonArray {} },
        { "checked_at", QDateTime::currentSecsSinceEpoch() - 1000 + ++m_checks }, { "error", QJsonValue::Null } };
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        check.insert(it.key(), it.value());
    }
    QVERIFY(write(fake("check-output"), QJsonDocument(check).toJson(QJsonDocument::Compact) + '\n'));
    QVERIFY(write(fake("check-exit"), QByteArray::number(exitCode)));
}

QStringList UpdatesBench::calls() const
{
    return QString::fromUtf8(read(fake("calls"))).split(u'\n', Qt::SkipEmptyParts);
}

QProcessEnvironment UpdatesBench::daemonEnvironment(const QMap<QString, QString>& extra) const
{
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"), m_sessionAddress);
    environment.insert(QStringLiteral("DBUS_SYSTEM_BUS_ADDRESS"), m_systemAddress);
    environment.insert(QStringLiteral("HOME"), m_home.path());
    environment.insert(QStringLiteral("XDG_STATE_HOME"), m_home.filePath(QStringLiteral("state")));
    environment.insert(QStringLiteral("XDG_CONFIG_HOME"), m_home.filePath(QStringLiteral("config")));
    environment.insert(QStringLiteral("FAKE"), m_home.filePath(QStringLiteral("fake")));
    environment.insert(QStringLiteral("STATE_HELPER"), QStringLiteral(VELA_UPDATE_STATE));
    environment.insert(QStringLiteral("VELA_UPDATE_COMMAND"), fake(QStringLiteral("vela-update")));
    environment.insert(QStringLiteral("VELA_UPDATE_TERMINAL"), fake(QStringLiteral("terminal-program")));
    // No automatic check unless a case asks for one.
    environment.insert(QStringLiteral("VELA_UPDATE_FIRST_CHECK_MS"), QStringLiteral("3600000"));
    for (auto it = extra.begin(); it != extra.end(); ++it) {
        environment.insert(it.key(), it.value());
    }
    return environment;
}

bool UpdatesBench::startDaemon(const QMap<QString, QString>& extra)
{
    m_daemon.setProcessEnvironment(daemonEnvironment(extra));
    m_daemon.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    m_daemon.start(QStringLiteral(VELA_UPDATE_DAEMON), {});
    if (!m_daemon.waitForStarted()) {
        return false;
    }
    // Owned by this daemon: a stopped one's name can linger a moment.
    const auto owned = [this] { return bus().interface()->servicePid(service).value() == uint(m_daemon.processId()); };
    for (int i = 0; i < 500 && !owned(); ++i) {
        QTest::qWait(20);
    }
    if (!owned()) {
        qWarning("vela-update-daemon has no name: %s, exit %d",
            m_daemon.state() == QProcess::Running ? "running" : "not running", m_daemon.exitCode());
        return false;
    }
    return true;
}

void UpdatesBench::stopDaemon()
{
    if (m_daemon.state() == QProcess::NotRunning) {
        return;
    }
    m_daemon.terminate();
    if (!m_daemon.waitForFinished(5000)) {
        m_daemon.kill();
        m_daemon.waitForFinished();
    }
    // Gone from the bus too, before the next case starts another.
    for (int i = 0; i < 250 && bus().interface()->isServiceRegistered(service); ++i) {
        QTest::qWait(20);
    }
}

QString UpdatesBench::setUp()
{
    if (!m_home.isValid()) {
        return m_home.errorString();
    }
    qDBusRegisterMetaType<QVariantMap>();
    for (auto [process, address] :
        { std::pair { &m_systemBus, &m_systemAddress }, std::pair { &m_sessionBus, &m_sessionAddress } }) {
        process->start(QStringLiteral("dbus-daemon"),
            { QStringLiteral("--session"), QStringLiteral("--nofork"), QStringLiteral("--print-address=1") });
        if (!process->waitForStarted() || !process->waitForReadyRead()) {
            return QStringLiteral("dbus-daemon is needed");
        }
        *address = QString::fromUtf8(process->readAllStandardOutput().trimmed());
    }
    if (!QDBusConnection::connectToBus(m_sessionAddress, m_connection).isConnected()) {
        return QStringLiteral("no session bus connection");
    }
    QDBusConnection system = QDBusConnection::connectToBus(m_systemAddress, QStringLiteral("fake-nm"));
    if (!system.registerService(networkManager)
        || !system.registerObject(
            QStringLiteral("/org/freedesktop/NetworkManager"), &m_network, QDBusConnection::ExportAllProperties)) {
        return QStringLiteral("can't register the fake NetworkManager");
    }
    return {};
}

void UpdatesBench::reset()
{
    QVERIFY(m_home.isValid());
    QDir(m_home.path()).removeRecursively();
    QDir().mkpath(m_home.filePath(QStringLiteral("config")));
    QVERIFY(write(fake(QStringLiteral("vela-update")), fakeUpdate));
    QVERIFY(write(fake(QStringLiteral("terminal-program")), fakeTerminal));
    for (const char* name : { "vela-update", "terminal-program" }) {
        QFile(fake(QLatin1String(name))).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    QDBusConnection(QStringLiteral("fake-nm")).registerService(networkManager);
    m_network.set(2, 4);
}

void UpdatesBench::release()
{
    QFile::remove(fake(QStringLiteral("check-hold")));
    write(fake(QStringLiteral("install-release")), "");
    stopDaemon();
}

void UpdatesBench::tearDown()
{
    QDBusConnection::disconnectFromBus(m_connection);
    QDBusConnection::disconnectFromBus(QStringLiteral("fake-nm"));
    for (QProcess* process : { &m_systemBus, &m_sessionBus }) {
        process->kill();
        process->waitForFinished();
    }
}

#include "moc_harness.cpp"
