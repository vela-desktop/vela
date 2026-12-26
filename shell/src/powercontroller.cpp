// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "powercontroller.h"

#include "compositorsocket.h"
#include "sleepguard.h"
#include "upowerbatteries.h"

extern "C" {
#include "caller/sandbox.h"
}

#include <QDBusArgument>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QSettings>
#include <QUuid>

#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace {

constexpr QLatin1StringView login("org.freedesktop.login1");
constexpr QLatin1StringView manager("org.freedesktop.login1.Manager");
constexpr QLatin1StringView path("/org/freedesktop/login1");

QDBusMessage request(const QString& method)
{
    auto call = QDBusMessage::createMethodCall(QString(login), QString(path), QString(manager), method);
    call.setAutoStartService(false);
    return call;
}

bool systemBlocked(const QDBusArgument& list)
{
    bool blocked = false;
    list.beginArray();
    while (!list.atEnd()) {
        QString what, who, why, mode;
        uint uid, pid;
        list.beginStructure();
        list >> what >> who >> why >> mode >> uid >> pid;
        list.endStructure();
        const auto types = what.split(u':');
        if ((mode == QLatin1String("block") || mode == QLatin1String("block-weak"))
            && (types.contains(QStringLiteral("idle")) || types.contains(QStringLiteral("sleep"))))
            blocked = true;
    }
    list.endArray();
    return blocked;
}

bool trusted(QLocalSocket* socket)
{
    struct ucred peer { };
    socklen_t len = sizeof(peer);
    return getsockopt(int(socket->socketDescriptor()), SOL_SOCKET, SO_PEERCRED, &peer, &len) == 0 && len == sizeof(peer)
        && peer.uid == geteuid() && vela_proc_sandbox("/proc", peer.pid, "/") == VELA_SANDBOX_NONE;
}

} // namespace

PowerController::PowerController(
    SleepGuard* guard, UPowerBatteries* batteries, const QDBusConnection& bus, QObject* parent)
    : QObject(parent)
    , m_guard(guard)
    , m_batteries(batteries)
    , m_bus(bus)
{
    connect(guard, &SleepGuard::controlConnected, this, [this] {
        m_guard->sendCommand("power-control 1");
        m_guard->sendCommand("watch power");
    });
    connect(guard, &SleepGuard::controlDisconnected, this, [this] {
        m_state = {};
        m_portal.setActive(false);
        m_sent.clear();
        m_checking.clear();
        m_authorized.clear();
        ++m_query;
        m_systemBlocked = true;
        publish();
    });
    connect(guard, &SleepGuard::controlMessage, this, &PowerController::snapshot);
    connect(guard, &SleepGuard::handoverChanged, this, &PowerController::sync);
    connect(batteries, &UPowerBatteries::powerChanged, this, &PowerController::sync);
    connect(&m_scopes, &UpdateScope::blockedChanged, this, &PowerController::sync);
    connect(&m_scopes, &UpdateScope::retriesExhausted, this, [this] {
        if (!m_state.isEmpty()) m_guard->sendCommand("power-retry");
    });
    connect(&m_scopes, &UpdateScope::refreshed, this, [this](bool blocked) {
        publish();
        if (!m_waitScope) return;
        m_waitScope = false;
        // A file replacement can precede both inotify and its debounce.
        // Re-read before releasing either permission, off the input path.
        refresh();
        if (!blocked && ready() && !m_checking.isEmpty() && ticket() == m_checking) {
            const auto phase = m_state.value("phase").toString();
            const bool final = phase == QLatin1String("covering") && m_state.value("covered").toBool();
            if (!final && phase != QLatin1String("due")) {
                m_checking.clear();
                return;
            }
            m_authorized = m_checking;
            m_guard->sendCommand((final ? "power-authorize " : "power-prepare ") + m_checking.mid(1));
        }
        m_checking.clear();
    });

    m_reload.setSingleShot(true);
    m_reload.setInterval(80);
    connect(&m_files, &QFileSystemWatcher::fileChanged, &m_reload, qOverload<>(&QTimer::start));
    connect(&m_files, &QFileSystemWatcher::directoryChanged, &m_reload, qOverload<>(&QTimer::start));
    connect(&m_reload, &QTimer::timeout, this, &PowerController::refresh);
    m_retry.setSingleShot(true);
    connect(&m_retry, &QTimer::timeout, this, &PowerController::check);
    auto* owner = new QDBusServiceWatcher(QString(login), bus, QDBusServiceWatcher::WatchForOwnerChange, this);
    connect(owner, &QDBusServiceWatcher::serviceOwnerChanged, this, [this] {
        m_systemBlocked = true;
        m_canSuspend = false;
        m_attempt = 0;
        sync();
        check();
    });
    m_bus.connect(QString(login), QString(path), QStringLiteral("org.freedesktop.DBus.Properties"),
        QStringLiteral("PropertiesChanged"), this, SLOT(logindChanged(QString, QVariantMap, QStringList)));

    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    connect(&m_server, &QLocalServer::newConnection, this, &PowerController::accept);
    const QString name = compositor::socketPath() + QStringLiteral(".power");
    QLocalServer::removeServer(name);
    m_server.listen(name);
    refresh();
}

PowerController::~PowerController()
{
    for (auto* socket : std::as_const(m_clients)) socket->disconnect(this);
}

void PowerController::watch()
{
    QSettings settings(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
    for (const auto& file : { PowerPolicy::path(), settings.fileName() }) {
        const QFileInfo info(file);
        if (info.isFile() && !m_files.files().contains(file)) m_files.addPath(file);
        auto dir = info.dir();
        if (!dir.exists()) dir = QFileInfo(dir.absolutePath()).dir();
        if (dir.exists() && !m_files.directories().contains(dir.absolutePath())) m_files.addPath(dir.absolutePath());
    }
}

void PowerController::refresh()
{
    watch();
    const auto next = PowerPolicy::load();
    if (m_valid && next.valid && m_policy == next) return;
    if (next.valid) {
        const auto current = source();
        // A temporary read error disarms automation but does not erase
        // the snapshot against which timer edits must be detected.
        if (m_havePolicy
            && (current != PowerPolicy::Unknown || m_batteries->powerState().machine == MachineType::Unknown)) {
            const auto before = m_policy.forSource(current);
            const auto after = next.forSource(current);
            m_restart |= (before.screen != after.screen ? 1 : 0) | (before.suspend != after.suspend ? 2 : 0);
        }
        m_policy = next;
        m_havePolicy = true;
    }
    m_valid = next.valid;
    m_version = QUuid::createUuid().toString(QUuid::Id128);
    sync();
}

PowerPolicy::Source PowerController::source() const
{
    const auto& power = m_batteries->powerState();
    if (power.machine == MachineType::Desktop) return PowerPolicy::Desktop;
    if (power.machine != MachineType::Laptop) return PowerPolicy::Unknown;
    if (power.source == PowerSource::Battery) return PowerPolicy::Battery;
    return power.source == PowerSource::PluggedIn ? PowerPolicy::External : PowerPolicy::Unknown;
}

bool PowerController::ready() const
{
    return m_valid && m_guard->handedOver() && m_canSuspend && !m_systemBlocked && !m_scopes.blocked()
        && m_state.value("guard").toBool() && m_state.value("eligible").toBool() && !m_state.value("pending").toBool()
        && !m_state.value("shutdown").toBool() && !m_state.value("blocked").toBool(true)
        && m_state.value("screensaver").toBool() && m_state.value("portal").toBool()
        && !m_state.value("idleBlocked").toBool(true) && !m_state.value("jobs").toInt()
        && !m_state.value("portalSuspend").toInt() && source() != PowerPolicy::Unknown;
}

void PowerController::sync()
{
    if (!m_state.isEmpty() && !m_valid) {
        if (m_sent != "disarmed") {
            m_checking.clear();
            m_restart = 0;
            m_sent = "disarmed";
            m_guard->sendCommand("power-disarm " + QByteArray::number(++m_policyId));
        }
    } else if (!m_state.isEmpty()) {
        const auto s = source();
        const auto times = m_policy.forSource(s);
        const int legacy = m_batteries->powerState().machine == MachineType::Unknown ? 4 : 0;
        const bool block = !m_canSuspend || m_systemBlocked || m_scopes.blocked();
        const QByteArray fields = QByteArray::number(s) + ' '
            + QByteArray::number(PowerPolicy::milliseconds(times.screen)) + ' '
            + QByteArray::number(PowerPolicy::milliseconds(times.suspend)) + ' '
            + QByteArray::number(m_guard->handedOver()) + ' ' + QByteArray::number(block);
        const auto lock = QByteArray::number(m_policy.lock);
        const auto signature = fields + lock + QByteArray::number(legacy);
        if (m_sent != signature || m_restart) {
            m_checking.clear();
            m_sent = signature;
            const auto command = "power-policy " + QByteArray::number(++m_policyId) + ' ' + fields + ' '
                + QByteArray::number(m_restart | legacy) + ' ' + lock;
            m_restart = 0;
            m_guard->sendCommand(command);
        }
    }
    publish();
}

void PowerController::snapshot(const QJsonObject& message)
{
    if (message.value("power").toInt() != 1 || message.value("instance").toString().isEmpty()) return;
    const bool first = m_state.isEmpty();
    if (!first
        && (m_state.value("instance") != message.value("instance")
            || message.value("revision").toInteger() <= m_state.value("revision").toInteger()))
        return;
    const bool active = !m_state.value("eligible").toBool() && message.value("eligible").toBool();
    const bool resumed = m_state.value("pending").toBool() && !message.value("pending").toBool();
    const bool retry = !first && m_state.value("retry").toInteger() != message.value("retry").toInteger();
    m_state = message;
    m_portal.setActive(message.value("eligible").toBool());
    if (!message.value("pending").toBool()) m_guard->setCompositorGuard(message.value("guard").toBool());
    if (active || resumed) {
        m_systemBlocked = true;
        m_attempt = 0;
        m_scopes.reconcile();
        check();
    } else if (retry) {
        if (m_scopes.unavailable()) m_scopes.reconcile();
        if (m_attempt >= 3) {
            m_attempt = 0;
            check();
        }
    }
    if (message.value("phase").toString() == QLatin1String("failed")) {
        if (!m_reported) {
            // logind's own words when it refused, as for Start's Sleep.
            const auto reason = message.value("reason").toString();
            emit failure(reason.isEmpty() ? tr("The computer wasn't ready to suspend in time.") : reason);
        }
        m_reported = true;
    } else {
        m_reported = false;
    }
    sync();
    advance();
}

QByteArray PowerController::ticket() const
{
    const bool final = m_state.value("phase").toString() == QLatin1String("covering");
    QByteArray id(final ? "C" : "D");
    id += m_state.value("instance").toString().toLatin1();
    for (const auto* key : { "policy", "idle", "layout", "lock" })
        id += ' ' + QByteArray::number(m_state.value(key).toInteger());
    return id;
}

void PowerController::advance()
{
    const auto phase = m_state.value("phase").toString();
    if (!ready() || m_state.value("policy").toInteger() != m_policyId
        || !(
            phase == QLatin1String("due") || (phase == QLatin1String("covering") && m_state.value("covered").toBool())))
        return;
    const auto id = ticket();
    if (id == m_checking || id == m_authorized) return;
    m_checking = id;
    check();
}

void PowerController::logindChanged(
    const QString& interface, const QVariantMap& changed, const QStringList& invalidated)
{
    if (interface != manager) return;
    for (const auto& key : { QStringLiteral("BlockInhibited"), QStringLiteral("BlockWeakInhibited") }) {
        if (!changed.contains(key) && !invalidated.contains(key)) continue;
        m_attempt = 0;
        // Replace the outstanding query. The compositor vetoes commitment
        // during reconciliation. Unrelated holds must not restart idle.
        check();
        return;
    }
}

void PowerController::checkFailed()
{
    m_systemBlocked = true;
    m_canSuspend = false;
    sync();
    if (m_attempt < 3)
        m_retry.start(1000 << m_attempt++);
    else
        m_guard->sendCommand("power-retry");
}

void PowerController::check()
{
    m_retry.stop();
    m_waitScope = false;
    const auto query = ++m_query;
    auto* w = new QDBusPendingCallWatcher(m_bus.asyncCall(request(QStringLiteral("ListInhibitors")), 2000), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this, w, query] {
        w->deleteLater();
        if (query != m_query) return;
        const auto reply = w->reply();
        if (reply.type() != QDBusMessage::ReplyMessage || reply.signature() != QLatin1String("a(ssssuu)")) {
            checkFailed();
            return;
        }
        const auto list = reply.arguments().constFirst().value<QDBusArgument>();
        const bool blocked = systemBlocked(list);
        auto* can = new QDBusPendingCallWatcher(m_bus.asyncCall(request(QStringLiteral("CanSuspend")), 2000), this);
        connect(can, &QDBusPendingCallWatcher::finished, this, [this, can, query, blocked] {
            can->deleteLater();
            if (query != m_query) return;
            QDBusPendingReply<QString> reply = *can;
            if (reply.isError()) {
                checkFailed();
                return;
            }
            m_canSuspend = reply.value() == QLatin1String("yes");
            m_systemBlocked = blocked;
            m_attempt = 0;
            sync();
            if (!m_checking.isEmpty() && ready()) {
                m_waitScope = true;
                m_scopes.refresh();
            }
        });
    });
}

void PowerController::accept()
{
    while (auto* socket = m_server.nextPendingConnection()) {
        if (m_clients.size() >= 16 || !trusted(socket)) {
            socket->abort();
            socket->deleteLater();
            continue;
        }
        m_clients.append(socket);
        socket->setReadBufferSize(2048);
        connect(socket, &QLocalSocket::disconnected, this, [this, socket] {
            m_clients.removeOne(socket);
            socket->deleteLater();
        });
        connect(socket, &QLocalSocket::readyRead, this, [this, socket] {
            if (socket->bytesAvailable() >= 2048) {
                socket->abort();
                return;
            }
            if (!socket->canReadLine()) return;
            const auto edit = QJsonDocument::fromJson(socket->readLine()).object();
            const auto key = edit.value("key").toString();
            PowerPolicy written;
            const bool saved = m_valid && edit.value("revision").toString() == m_version
                && (key != QLatin1String("adopt") || m_batteries->powerState().machine == MachineType::Laptop)
                && m_policy.edit(key, edit.value("value").toInt(-1), &written);
            refresh();
            publish();
            const bool ok = saved && m_valid && m_policy == written;
            const QJsonObject ack { { "ok", ok }, { "id", edit.value("id").toInteger() } };
            socket->write(QJsonDocument(ack).toJson(QJsonDocument::Compact) + '\n');
        });
        publish();
    }
}

void PowerController::publish()
{
    if (m_clients.isEmpty()) return;
    QJsonObject state { { "revision", m_version }, { "source", source() }, { "valid", m_valid },
        { "online", !m_state.isEmpty() }, { "desktop", m_batteries->powerState().machine == MachineType::Desktop },
        { "laptop", m_batteries->powerState().machine == MachineType::Laptop }, { "lock-on-idle", m_policy.lock },
        { "adopted", m_policy.adopted }, { "offered", m_policy.offered },
        { "newBatteryScreen", m_policy.batteryDefaults.screen }, { "newAcScreen", m_policy.externalDefaults.screen },
        { "newBatterySleep", m_policy.batteryDefaults.suspend }, { "newAcSleep", m_policy.externalDefaults.suspend },
        { "screen-off-battery", m_policy.battery.screen }, { "screen-off-ac", m_policy.external.screen },
        { "screen-off", m_policy.desktop.screen }, { "suspend-battery", m_policy.battery.suspend },
        { "suspend-ac", m_policy.external.suspend }, { "suspend", m_policy.desktop.suspend },
        { "guard", m_state.value("guard").toBool() && m_guard->handedOver() },
        { "inhibition", m_state.value("portal").toBool() && m_state.value("screensaver").toBool() },
        { "canSuspend", m_canSuspend }, { "eligible", m_state.value("eligible").toBool() },
        { "updatesUnavailable", m_scopes.unavailable() } };
    const auto line = QJsonDocument(state).toJson(QJsonDocument::Compact) + '\n';
    const auto clients = m_clients;
    for (auto* socket : clients) {
        if (socket->bytesToWrite() > 32768 || socket->write(line) != line.size()) socket->abort();
    }
}
