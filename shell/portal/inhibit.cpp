// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// One activated backend per Vela session. Only the portal frontend exports
// public requests. Their union owns a single compositor connection, which
// is also the proof that this session actually routes Inhibit here.
#include "compositorconnection.h"
#include "compositorsocket.h"
#include "../../common/privatefile.h"

#include <QCoreApplication>
#include <QDBusConnectionInterface>
#include <QDBusContext>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QDBusVirtualObject>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <algorithm>
#include <functional>
#include <utility>

namespace {
constexpr QLatin1StringView frontend("org.freedesktop.portal.Desktop");
constexpr QLatin1StringView backend("org.freedesktop.impl.portal.desktop.vela");
constexpr QLatin1StringView desktop("/org/freedesktop/portal/desktop");
constexpr QLatin1StringView requests("/org/freedesktop/portal/desktop/request");
constexpr QLatin1StringView sessions("/org/freedesktop/portal/desktop/session");
constexpr QLatin1StringView inhibit("org.freedesktop.impl.portal.Inhibit");
constexpr QLatin1StringView request("org.freedesktop.impl.portal.Request");
constexpr QLatin1StringView session("org.freedesktop.impl.portal.Session");
constexpr QLatin1StringView closeMethod("Close");
constexpr uint local = 4 | 8;
constexpr int limit = 1024;
constexpr int snapshotLimit = 1024 * 1024;

struct Handle {
    quint64 serial = 0;
    uint flags = 0;
    QString client;
    QString monitor;
    QDBusMessage pending;
    bool delegated() const { return !(flags & local); }
};

class Handles final : public QDBusVirtualObject {
public:
    std::function<void(const QDBusMessage&)> close;

    QString introspect(const QString& path) const override
    {
        return path.startsWith(sessions)
            ? QStringLiteral("<interface name=\"org.freedesktop.impl.portal.Session\"><method name=\"Close\"/>"
                             "<signal name=\"Closed\"/></interface>")
            : QStringLiteral(
                  "<interface name=\"org.freedesktop.impl.portal.Request\"><method name=\"Close\"/></interface>");
    }

    bool handleMessage(const QDBusMessage& call, const QDBusConnection&) override
    {
        if (call.member() != closeMethod || !call.signature().isEmpty()
            || call.interface() != (call.path().startsWith(sessions) ? session : request)) {
            return false;
        }
        close(call);
        return true;
    }
};

class Portal final : public QObject, public QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.impl.portal.Inhibit")
public:
    bool start()
    {
        if (!bus.isConnected()) return false;
        // Match Vela's previous generic route, including KDE-only installs.
        const auto available = bus.interface()->activatableServiceNames().value();
        for (const auto& name : { QStringLiteral("org.freedesktop.impl.portal.desktop.gtk"),
                 QStringLiteral("org.freedesktop.impl.portal.desktop.kde") }) {
            if (available.contains(name) || bus.interface()->isServiceRegistered(name).value()) {
                delegate = name;
                owners.addWatchedService(name);
                delegateOwner = bus.interface()->serviceOwner(name).value();
                bus.connect(name, desktop, inhibit, QStringLiteral("StateChanged"), this,
                    SLOT(stateChanged(QDBusObjectPath, QVariantMap, QDBusMessage)));
                bus.connect(name, {}, session, QStringLiteral("Closed"), this, SLOT(closed(QDBusMessage)));
                break;
            }
        }
        connect(&owners, &QDBusServiceWatcher::serviceOwnerChanged, this, &Portal::ownerChanged);
        owner = bus.interface()->serviceOwner(frontend).value();
        const QDBusReply<QString> id = bus.interface()->call(QStringLiteral("GetId"));
        if (!id.isValid() || id.value().isEmpty()) return false;
        busId = id.value();
        bus.connect({}, QStringLiteral("/org/freedesktop/DBus/Local"), QStringLiteral("org.freedesktop.DBus.Local"),
            QStringLiteral("Disconnected"), qApp, SLOT(quit()));
        objects.close = [this](const QDBusMessage& call) {
            if (!authorized(call)) return;
            const QString key = call.interface() == session ? monitors.value(call.path()) : call.path();
            const auto it = handles.constFind(key);
            if (it == handles.cend()) {
                fail(call, QStringLiteral("Unknown handle"));
                return;
            }
            // Never acknowledge Close while the next backend would
            // restore this request. A failed write keeps the hold live.
            if (!it->delegated() && it->pending.type() != QDBusMessage::MethodCallMessage && !save(0, key)) {
                fail(call, QStringLiteral("Could not record release"));
                return;
            }
            release(key);
            bus.send(call.createReply());
        };
        retry.setSingleShot(true);
        retry.setInterval(1000);
        timeout.setSingleShot(true);
        timeout.setInterval(3000);
        connect(&retry, &QTimer::timeout, this, &Portal::sync);
        connect(&timeout, &QTimer::timeout, &connection, &CompositorConnection::drop);
        connect(&connection, &CompositorConnection::connected, this, [this] {
            timeout.stop();
            sync();
        });
        connect(&connection, &CompositorConnection::line, this, &Portal::receive);
        connect(&connection, &CompositorConnection::disconnected, this, &Portal::lost);
        connect(&connection, &CompositorConnection::unavailable, this, &Portal::lost);
        if (!restore()
            || !bus.registerObject(
                desktop, this, QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals)
            || !bus.registerVirtualObject(requests, &objects, QDBusConnection::SubPath)
            || !bus.registerVirtualObject(sessions, &objects, QDBusConnection::SubPath)
            || !bus.registerService(backend))
            return false;
        sync();
        return true;
    }

signals:
    Q_SCRIPTABLE void StateChanged(const QDBusObjectPath& handle, const QVariantMap& state);

public slots:
    Q_SCRIPTABLE void Inhibit(const QDBusObjectPath& handle, const QString& app, const QString& window, uint flags,
        const QVariantMap& options)
    {
        const auto call = message();
        setDelayedReply(true);
        if (!authorized(call)) return;
        // Never split a mixed request between two owners. The generic
        // portal retains Logout and User Switch where supported.
        if (!flags || (flags & ~15u) || ((flags & local) && (flags & 3u))) {
            fail(call, QStringLiteral("Unsupported combination of inhibition flags"));
            return;
        }
        if (!add(call, handle.path(), flags, {})) return;
        if (flags & local) {
            routed = true;
            sync();
        } else {
            forward(handle.path(), call, { QVariant::fromValue(handle), app, window, flags, options });
        }
    }

    Q_SCRIPTABLE uint CreateMonitor(
        const QDBusObjectPath& handle, const QDBusObjectPath& monitor, const QString& app, const QString& window)
    {
        const auto call = message();
        setDelayedReply(true);
        if (authorized(call) && add(call, handle.path(), 0, monitor.path())) {
            forward(handle.path(), call, { QVariant::fromValue(handle), QVariant::fromValue(monitor), app, window });
        }
        return 2;
    }

    Q_SCRIPTABLE void QueryEndResponse(const QDBusObjectPath& monitor)
    {
        const auto call = message();
        setDelayedReply(true);
        if (!authorized(call)) return;
        if (!monitors.contains(monitor.path())) {
            fail(call, QStringLiteral("Unknown monitor"));
            return;
        }
        auto query = QDBusMessage::createMethodCall(delegateOwner, desktop, inhibit, call.member());
        query << QVariant::fromValue(monitor);
        auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(query), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, call] {
            watcher->deleteLater();
            if (watcher->isError())
                bus.send(call.createErrorReply(watcher->error()));
            else
                bus.send(call.createReply());
        });
    }

private slots:
    void stateChanged(const QDBusObjectPath& monitor, const QVariantMap& state, const QDBusMessage& signal)
    {
        if (signal.service() == delegateOwner && monitors.contains(monitor.path())) {
            auto change = QDBusMessage::createTargetedSignal(owner, desktop, inhibit, QStringLiteral("StateChanged"));
            change << QVariant::fromValue(monitor) << state;
            bus.send(change);
        }
    }

    void closed(const QDBusMessage& signal)
    {
        if (signal.service() == delegateOwner && monitors.contains(signal.path())) {
            release(monitors.value(signal.path()), true);
        }
    }

private:
    // The frontend keeps public requests across a backend crash. Journal
    // only accepted local paths and flags in the display's runtime directory.
    // Unique names are meaningful only on the same bus and frontend instance.
    bool save(quint64 through, const QString& closing = {})
    {
        QJsonObject entries;
        for (auto it = handles.cbegin(); it != handles.cend(); ++it) {
            if (it.key() == closing || it->delegated()
                || (it->serial > through && it->pending.type() == QDBusMessage::MethodCallMessage))
                continue;
            entries.insert(it.key(), int(it->flags));
        }
        if (entries.isEmpty()) return !QFile::exists(journal) || QFile::remove(journal);
        const QJsonObject state { { "bus", busId }, { "owner", owner }, { "requests", entries } };
        const QByteArray bytes = QJsonDocument(state).toJson(QJsonDocument::Compact);
        QSaveFile file(journal);
        return bytes.size() <= snapshotLimit && vela::openPrivateFile(file) && file.write(bytes) == bytes.size()
            && file.commit();
    }

    bool restore()
    {
        if (owner.isEmpty() || !QFile::exists(journal)) return true;
        QFile file(journal);
        if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly)) return false;
        const auto bytes = file.read(snapshotLimit + 1);
        if (bytes.size() > snapshotLimit || file.error() != QFile::NoError) return false;
        const auto state = QJsonDocument::fromJson(bytes).object();
        if (!state.value("bus").isString() || !state.value("owner").isString() || !state.value("requests").isObject())
            return false;
        if (state.value("bus").toString() != busId || state.value("owner").toString() != owner) return true;
        const auto entries = state.value("requests").toObject();
        for (auto it = entries.begin(); it != entries.end(); ++it) {
            const uint flags = it.value().toInt();
            // add() watches the original client and checks NameHasOwner
            // so clients that exited during downtime also release the hold.
            if (!flags || (flags & ~local) || !add({}, it.key(), flags, {})) return false;
        }
        routed = !handles.isEmpty();
        return true;
    }

    bool authorized(const QDBusMessage& call)
    {
        if (!owner.isEmpty() && call.service() == owner) return true;
        bus.send(call.createErrorReply(
            QDBusError::AccessDenied, QStringLiteral("Only the desktop portal may call this interface")));
        return false;
    }

    void fail(const QDBusMessage& call, const QString& reason)
    {
        if (call.type() == QDBusMessage::MethodCallMessage) {
            bus.send(call.createErrorReply(QDBusError::Failed, reason));
        }
    }

    bool add(const QDBusMessage& call, const QString& path, uint flags, const QString& monitor)
    {
        // The frontend constructs /request/SENDER/TOKEN from the client's
        // unique name. Track that lifetime independently of the frontend.
        const QString sender = path.section(u'/', -2, -2);
        if (!path.startsWith(requests + u'/' + sender + u'/') || !sender.contains(u'_') || handles.size() >= limit
            || handles.contains(path)
            || (!monitor.isEmpty()
                && (!monitor.startsWith(sessions + u'/' + sender + u'/') || monitors.contains(monitor)))
            || (!(flags & local) && delegate.isEmpty())) {
            fail(call, QStringLiteral("Invalid, duplicate or unsupported request"));
            return false;
        }
        const QString client = u':' + QString(sender).replace(u'_', u'.');
        if (!owners.watchedServices().contains(client)) {
            owners.addWatchedService(client);
            // The application may already have vanished when the frontend's
            // queued call reaches us. Cover that gap after subscribing.
            auto check = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.DBus"),
                QStringLiteral("/org/freedesktop/DBus"), QStringLiteral("org.freedesktop.DBus"),
                QStringLiteral("NameHasOwner"));
            check << client;
            auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(check), this);
            connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, client] {
                watcher->deleteLater();
                const QDBusPendingReply<bool> result = *watcher;
                if (result.isError() || !result.value()) ownerChanged(client, client, {});
            });
        }
        handles.insert(path, { ++serial, flags, client, monitor, call });
        if (!monitor.isEmpty()) monitors.insert(monitor, path);
        return true;
    }

    void ownerChanged(const QString& name, const QString& previous, const QString& next)
    {
        if (name == frontend) {
            if (!owner.isEmpty() && owner != next) {
                if (routed) QFile::remove(journal);
                routed = false;
                connection.close();
                lost();
                // release() removes entries and can resynchronize the socket.
                // Keep no iterator into handles across that call.
                const auto keys = handles.keys();
                for (const auto& key : keys) release(key);
                QCoreApplication::quit(); // activation inherits the next session's display
            }
            owner = next;
        } else if (name == delegate) {
            delegateOwner = next;
            if (!previous.isEmpty()) {
                ++delegateGeneration;
                const auto keys = handles.keys();
                for (const auto& key : keys) {
                    if (handles.value(key).delegated()) release(key, true);
                }
            }
        } else if (next.isEmpty()) {
            const auto keys = handles.keys();
            bool localRemoved = false;
            for (const auto& key : keys) {
                const auto handle = handles.value(key);
                if (handle.client == name) {
                    localRemoved |= !handle.delegated();
                    release(key);
                }
            }
            // A stale entry for a disconnected client is harmless on
            // recovery. NameHasOwner will drop it on the next activation.
            if (localRemoved && !save(0)) qWarning("Vela portal: could not record client exit");
        }
    }

    void closeDelegate(const QString& path, bool isSession)
    {
        if (!delegateOwner.isEmpty()) {
            bus.asyncCall(
                QDBusMessage::createMethodCall(delegateOwner, path, isSession ? session : request, closeMethod));
        }
    }

    void release(const QString& key, bool remoteClosed = false)
    {
        const auto handle = handles.take(key);
        fail(handle.pending, QStringLiteral("Request closed"));
        if (!handle.monitor.isEmpty()) {
            monitors.remove(handle.monitor);
            if (remoteClosed) {
                bus.send(QDBusMessage::createTargetedSignal(owner, handle.monitor, session, QStringLiteral("Closed")));
            }
        }
        if (handle.delegated() && !remoteClosed) {
            if (handle.monitor.isEmpty() || handle.pending.type() == QDBusMessage::MethodCallMessage) {
                closeDelegate(key, false);
            }
            if (!handle.monitor.isEmpty()) closeDelegate(handle.monitor, true);
        }
        if (std::none_of(
                handles.cbegin(), handles.cend(), [&](const Handle& h) { return h.client == handle.client; })) {
            owners.removeWatchedService(handle.client);
        }
        if (!handle.delegated()) sync();
    }

    void forward(const QString& key, const QDBusMessage& call, const QVariantList& arguments)
    {
        auto method = QDBusMessage::createMethodCall(delegate, desktop, inhibit, call.member());
        method.setArguments(arguments);
        const auto record = handles.value(key);
        const auto generation = delegateGeneration;
        auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(method), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, call, key, record, generation] {
            watcher->deleteLater();
            auto it = handles.find(key);
            if (it == handles.end() || it->serial != record.serial) {
                // A close may have raced backend activation and export.
                if (!watcher->isError() && it == handles.end() && generation == delegateGeneration) {
                    closeDelegate(record.monitor.isEmpty() ? key : record.monitor, !record.monitor.isEmpty());
                }
                return;
            }
            if (watcher->isError() || generation != delegateGeneration) {
                if (watcher->isError())
                    bus.send(call.createErrorReply(watcher->error()));
                else
                    fail(call, QStringLiteral("Generic portal unavailable"));
                it->pending = {};
                release(key);
                return;
            }
            it->pending = {};
            const auto args = watcher->reply().arguments();
            bus.send(call.createReply(args));
            if (!record.monitor.isEmpty() && (args.size() != 1 || args.first().toUInt() != 0)) release(key);
        });
    }

    void sync()
    {
        if (!routed || waiting || retry.isActive()) return;
        if (!connection.isConnected()) {
            if (!timeout.isActive()) timeout.start();
            connection.open(path);
            return;
        }
        // Even a second holder of an existing flag needs an acknowledgement:
        // the compositor may have committed to sleep since the first one.
        uint flags = 0;
        bool acquiring = false;
        for (const auto& handle : std::as_const(handles)) {
            if (handle.delegated()) continue;
            flags |= handle.flags;
            acquiring |= handle.pending.type() == QDBusMessage::MethodCallMessage;
        }
        if (registered && flags == applied && !acquiring) return;
        waiting = true;
        sent = serial;
        requested = flags;
        timeout.start();
        connection.send("power-portal " + QByteArray::number(flags));
    }

    void complete(quint64 through, bool ok)
    {
        // Write before acknowledging. Never restore additions still waiting
        // for the next socket round trip or acquisitions refused as busy.
        bool saved = false;
        QStringList failed;
        for (auto it = handles.begin(); it != handles.end(); ++it) {
            if (it->delegated() || it->serial > through || it->pending.type() != QDBusMessage::MethodCallMessage)
                continue;
            const auto call = it->pending;
            if (ok && !saved) saved = ok = save(through);
            it->pending = {};
            if (ok) {
                bus.send(call.createReply());
            } else {
                fail(call, QStringLiteral("Inhibition unavailable"));
                failed.append(it.key());
            }
        }
        for (const auto& key : std::as_const(failed)) release(key);
    }

    void receive(const QByteArray& reply)
    {
        if (!waiting) return;
        timeout.stop();
        if (reply == "ok") {
            registered = true;
            applied = requested;
            complete(sent, true);
        } else if (reply == "busy") {
            retry.start();
            complete(sent, false);
        } else {
            connection.drop();
            return;
        }
        waiting = false;
        sync(); // apply closes and additions received during the round trip
    }

    void lost()
    {
        registered = waiting = false;
        // The connection tries again by itself. A silent attempt ends too.
        if (routed)
            timeout.start();
        else
            timeout.stop();
        complete(serial, false); // committed handles survive for reconciliation
    }

    QDBusConnection bus = QDBusConnection::sessionBus();
    QDBusServiceWatcher owners { frontend, bus };
    QString owner, delegate, delegateOwner;
    Handles objects;
    QHash<QString, Handle> handles;
    QHash<QString, QString> monitors;
    const QString path = compositor::socketPath();
    const QString journal = path + QStringLiteral(".inhibit");
    QString busId;
    CompositorConnection connection;
    QTimer retry, timeout;
    bool routed = false, registered = false, waiting = false;
    uint applied = 0, requested = 0;
    quint64 serial = 0, sent = 0, delegateGeneration = 0;
};
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if (!qEnvironmentVariable("XDG_CURRENT_DESKTOP").split(u':').contains(QStringLiteral("Vela"), Qt::CaseInsensitive)
        || qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY"))
        return 1;
    Portal portal;
    if (!portal.start()) return 1;
    return app.exec();
}

#include "inhibit.moc"
