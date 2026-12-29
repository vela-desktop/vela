// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "fakebluez.h"

#include <QDBusPendingCallWatcher>
#include <QDBusServiceWatcher>
#include <QTimer>

QString FakeBluez::adapterPath(const QString& name)
{
    return QStringLiteral("/org/bluez/") + name;
}

QString FakeBluez::devicePath(const QString& adapter, const QString& address)
{
    return adapterPath(adapter) + QStringLiteral("/dev_") + QString(address).replace(u':', u'_');
}

void FakeBluez::run(const std::function<void()>& work)
{
    QMetaObject::invokeMethod(this, work, Qt::BlockingQueuedConnection);
}

bool FakeBluez::handleMessage(const QDBusMessage& message, const QDBusConnection&)
{
    const QString path = message.path();
    const QString interface = message.interface();
    const QString member = message.member();
    if (interface == QLatin1String("org.freedesktop.DBus.ObjectManager")
        && member == QLatin1String("GetManagedObjects")) {
        calls << QStringLiteral("GetManagedObjects");
        if (managedErrors > 0) {
            --managedErrors;
            send(message.createErrorReply(
                QStringLiteral("org.bluez.Error.Failed"), QStringLiteral("snapshot temporarily failed")));
            return true;
        }
        if (managedMalformed > 0) {
            --managedMalformed;
            send(message.createReply(QStringLiteral("not an object tree")));
            return true;
        }
        FakeObjects objects;
        for (auto it = adapters.cbegin(); it != adapters.cend(); ++it) {
            objects[QDBusObjectPath(adapterPath(it.key()))] = adapterInterfaces(it.key());
        }
        for (auto it = devices.cbegin(); it != devices.cend(); ++it) {
            objects[QDBusObjectPath(it.key())] = deviceInterfaces(it.key());
        }
        send(message.createReply(QVariant::fromValue(objects)));
        return true;
    }
    if (interface == QLatin1String("org.freedesktop.DBus.Properties")) {
        return properties(message);
    }
    if (interface == QLatin1String("org.bluez.AgentManager1") && path == QLatin1String("/org/bluez")) {
        return agentManager(message);
    }
    if (interface == QLatin1String("org.bluez.Adapter1") && adapters.contains(path.section(u'/', 3, 3))
        && (member == QLatin1String("StartDiscovery") || member == QLatin1String("StopDiscovery")
            || member == QLatin1String("SetDiscoveryFilter"))) {
        discovery(message, path.section(u'/', 3, 3));
        return true;
    }
    if (interface == QLatin1String("org.bluez.Adapter1") && member == QLatin1String("RemoveDevice")) {
        const QString device = message.arguments().value(0).value<QDBusObjectPath>().path();
        calls << QStringLiteral("RemoveDevice ") + device;
        if (!devices.contains(device) || removeDoesNotExist) {
            send(message.createErrorReply(
                QStringLiteral("org.bluez.Error.DoesNotExist"), QStringLiteral("Does Not Exist")));
            return true;
        }
        send(message.createReply());
        QTimer::singleShot(20, this, [this, device] { removeDevice(device); });
        return true;
    }
    if (interface == QLatin1String("org.bluez.Device1") && devices.contains(path)) {
        calls << member + u' ' + path;
        if (member == QLatin1String("Pair")) {
            pair(message);
        } else if (member == QLatin1String("CancelPairing")) {
            send(message.createReply());
            cancelRequestOn(path);
            if (pending.contains(path)) {
                send(pending.take(path).createErrorReply(QStringLiteral("org.bluez.Error.AuthenticationCanceled"),
                    QStringLiteral("Authentication Canceled")));
            }
        } else if (member == QLatin1String("Connect")) {
            connectDevice(message);
        } else if (member == QLatin1String("Disconnect")) {
            if (!devices[path].connected) {
                send(message.createErrorReply(
                    QStringLiteral("org.bluez.Error.NotConnected"), QStringLiteral("Not Connected")));
            } else {
                setDevice(path, QStringLiteral("Connected"), false);
                send(message.createReply());
            }
        } else {
            return false;
        }
        return true;
    }
    return false;
}

void FakeBluez::addAdapter(const QString& name, const Adapter& adapter)
{
    adapters[name] = adapter;
    interfacesAdded(adapterPath(name), adapterInterfaces(name));
}

void FakeBluez::removeAdapter(const QString& name)
{
    const QStringList paths = devices.keys(); // removing changes the map
    for (const QString& path : paths) {
        if (devices[path].adapter == name) {
            removeDevice(path);
        }
    }
    adapters.remove(name);
    QDBusMessage signal = QDBusMessage::createSignal(
        QStringLiteral("/"), QStringLiteral("org.freedesktop.DBus.ObjectManager"), QStringLiteral("InterfacesRemoved"));
    signal << QVariant::fromValue(QDBusObjectPath(adapterPath(name)))
           << QStringList { QStringLiteral("org.bluez.Adapter1") };
    send(signal);
}

QString FakeBluez::addDevice(const Device& device)
{
    const QString path = devicePath(device.adapter, device.address);
    devices[path] = device;
    interfacesAdded(path, deviceInterfaces(path));
    return path;
}

void FakeBluez::removeDevice(const QString& path)
{
    if (!devices.contains(path)) {
        return;
    }
    devices.remove(path);
    if (pending.contains(path)) {
        send(pending.take(path).createErrorReply(
            QStringLiteral("org.freedesktop.DBus.Error.UnknownObject"), QStringLiteral("gone")));
    }
    QDBusMessage signal = QDBusMessage::createSignal(
        QStringLiteral("/"), QStringLiteral("org.freedesktop.DBus.ObjectManager"), QStringLiteral("InterfacesRemoved"));
    signal << QVariant::fromValue(QDBusObjectPath(path))
           << QStringList { QStringLiteral("org.bluez.Device1"), QStringLiteral("org.bluez.Battery1") };
    send(signal);
    // Its request goes after it.
    cancelRequestOn(path);
}

void FakeBluez::setPowered(const QString& name, bool on)
{
    Adapter& adapter = adapters[name];
    adapter.powered = on;
    QVariantMap values { { QStringLiteral("Powered"), on },
        { QStringLiteral("PowerState"), on ? QStringLiteral("on") : QStringLiteral("off") } };
    if (!on) {
        if (!adapter.discovering.isEmpty()) {
            adapter.discovering.clear();
            values[QStringLiteral("Discovering")] = false;
        }
        if (adapter.discoverable) {
            adapter.discoverable = adapter.visibleByFilter = false;
            values[QStringLiteral("Discoverable")] = false;
        }
    }
    changed(adapterPath(name), QStringLiteral("org.bluez.Adapter1"), values);
}

void FakeBluez::completePendingPower(const QString& name)
{
    if (!adapters.contains(name) || !adapters[name].powerPending) {
        return;
    }
    Adapter& adapter = adapters[name];
    const bool on = adapter.pendingOn;
    adapter.powerPending = false;
    setPowered(name, on);
}

void FakeBluez::stopDiscoveryOutside(const QString& name)
{
    Adapter& adapter = adapters[name];
    adapter.discovering.clear();
    QVariantMap values { { QStringLiteral("Discovering"), false } };
    if (adapter.visibleByFilter) {
        adapter.discoverable = adapter.visibleByFilter = false;
        values[QStringLiteral("Discoverable")] = false;
    }
    changed(adapterPath(name), QStringLiteral("org.bluez.Adapter1"), values);
}

void FakeBluez::setDiscoverableOutside(const QString& name, bool on)
{
    adapters[name].discoverable = on;
    adapters[name].visibleByFilter = false;
    changed(adapterPath(name), QStringLiteral("org.bluez.Adapter1"), { { QStringLiteral("Discoverable"), on } });
}

bool FakeBluez::discovers(const QString& name, const QString& client) const
{
    return adapters.value(name).discovering.contains(client);
}

void FakeBluez::setDevice(const QString& path, const QString& name, const QVariant& value)
{
    Device& device = devices[path];
    if (name == QLatin1String("Paired")) {
        device.paired = value.toBool();
    } else if (name == QLatin1String("Trusted")) {
        device.trusted = value.toBool();
    } else if (name == QLatin1String("Connected")) {
        device.connected = value.toBool();
    } else if (name == QLatin1String("Alias")) {
        device.alias = value.toString();
    }
    changed(path, QStringLiteral("org.bluez.Device1"), { { name, value } });
}

bool FakeBluez::leave()
{
    for (auto it = agents.keyBegin(); it != agents.keyEnd(); ++it) {
        const QString& agent = *it;
        QDBusMessage release = QDBusMessage::createMethodCall(agent.section(u' ', 0, 0), agent.section(u' ', 1),
            QStringLiteral("org.bluez.Agent1"), QStringLiteral("Release"));
        send(release);
    }
    agents.clear();
    defaults.clear();
    requests.clear();
    return connection().unregisterService(QStringLiteral("org.bluez"));
}

void FakeBluez::forgetAgents()
{
    agents.clear();
    defaults.clear();
    requests.clear();
    agentLog.clear();
}

FakeBluez::Device FakeBluez::resetToMouse(QString& path)
{
    forgetAgents();
    // Copies of the keys: removing changes the maps.
    const QStringList paths = devices.keys();
    for (const QString& device : paths) {
        removeDevice(device);
    }
    const QStringList names = adapters.keys();
    for (const QString& name : names) {
        removeAdapter(name);
    }
    addAdapter(QStringLiteral("hci0"), { QStringLiteral("AA:AA:AA:AA:AA:00"), QStringLiteral("vela-pc") });
    Device mouse;
    mouse.adapter = QStringLiteral("hci0");
    mouse.address = QStringLiteral("00:11:22:33:44:01");
    mouse.alias = QStringLiteral("Mouse");
    mouse.icon = QStringLiteral("input-mouse");
    mouse.rssi = -50;
    path = addDevice(mouse);
    return mouse;
}

void FakeBluez::ask(const QString& path, const QString& method, const QVariantList& extra)
{
    const QString agent = defaultAgent();
    if (agent.isEmpty()) {
        agentLog << method + u' ' + path + QStringLiteral(" -> no agent");
        return;
    }
    QVariantList arguments { QVariant::fromValue(QDBusObjectPath(path)) };
    arguments += extra;
    if (method == QLatin1String("DisplayPasskey")) {
        display(agent, path, arguments);
        return;
    }
    askAgent(agent, path, method, arguments, [this, path, method](const QDBusMessage& reply) {
        if (reply.type() != QDBusMessage::ErrorMessage && method != QLatin1String("AuthorizeService")
            && devices.contains(path)) {
            setDevice(path, QStringLiteral("Paired"), true);
        }
    });
}

void FakeBluez::cancelRequestOn(const QString& path)
{
    for (auto it = requests.begin(); it != requests.end(); ++it) {
        if (it->device == path) {
            const QString agent = it.key();
            agentLog << it->method + u' ' + path + QStringLiteral(" -> cancelled");
            requests.erase(it);
            send(QDBusMessage::createMethodCall(agent.section(u' ', 0, 0), agent.section(u' ', 1),
                QStringLiteral("org.bluez.Agent1"), QStringLiteral("Cancel")));
            return;
        }
    }
}

QString FakeBluez::callAgent(const QString& agent, const QString& method, const QVariantList& arguments)
{
    QDBusMessage call = QDBusMessage::createMethodCall(
        agent.section(u' ', 0, 0), agent.section(u' ', 1), QStringLiteral("org.bluez.Agent1"), method);
    call.setArguments(arguments);
    const QDBusMessage reply = connection().call(call, QDBus::Block, 5000);
    return reply.type() == QDBusMessage::ErrorMessage ? reply.errorName() : QStringLiteral("ok");
}

void FakeBluez::send(const QDBusMessage& message)
{
    connection().send(message);
}

FakeInterfaces FakeBluez::adapterInterfaces(const QString& name) const
{
    const Adapter& adapter = adapters[name];
    return { { QStringLiteral("org.bluez.Adapter1"),
        QVariantMap { { QStringLiteral("Address"), adapter.address }, { QStringLiteral("Alias"), adapter.alias },
            { QStringLiteral("Name"), adapter.alias }, { QStringLiteral("Powered"), adapter.powered },
            { QStringLiteral("PowerState"), adapter.powered ? QStringLiteral("on") : QStringLiteral("off") },
            { QStringLiteral("Discoverable"), adapter.discoverable },
            { QStringLiteral("Discovering"), !adapter.discovering.isEmpty() },
            { QStringLiteral("Pairable"), true } } } };
}

FakeInterfaces FakeBluez::deviceInterfaces(const QString& path) const
{
    const Device& device = devices[path];
    QVariantMap properties { { QStringLiteral("Address"), device.address }, { QStringLiteral("Alias"), device.alias },
        { QStringLiteral("Name"), device.alias }, { QStringLiteral("Icon"), device.icon },
        { QStringLiteral("Class"), quint32(0) }, { QStringLiteral("Paired"), device.paired },
        { QStringLiteral("Bonded"), device.paired }, { QStringLiteral("Trusted"), device.trusted },
        { QStringLiteral("Connected"), device.connected }, { QStringLiteral("Blocked"), false },
        { QStringLiteral("Adapter"), QVariant::fromValue(QDBusObjectPath(adapterPath(device.adapter))) } };
    if (device.rssi) {
        properties[QStringLiteral("RSSI")] = QVariant::fromValue(qint16(device.rssi));
    }
    FakeInterfaces interfaces { { QStringLiteral("org.bluez.Device1"), properties } };
    if (device.battery >= 0) {
        interfaces[QStringLiteral("org.bluez.Battery1")] =
            QVariantMap { { QStringLiteral("Percentage"), QVariant::fromValue(uchar(device.battery)) } };
    }
    return interfaces;
}

void FakeBluez::interfacesAdded(const QString& path, const FakeInterfaces& interfaces)
{
    QDBusMessage signal = QDBusMessage::createSignal(
        QStringLiteral("/"), QStringLiteral("org.freedesktop.DBus.ObjectManager"), QStringLiteral("InterfacesAdded"));
    signal << QVariant::fromValue(QDBusObjectPath(path)) << QVariant::fromValue(interfaces);
    send(signal);
}

void FakeBluez::changed(const QString& path, const QString& interface, const QVariantMap& values)
{
    QDBusMessage signal = QDBusMessage::createSignal(
        path, QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("PropertiesChanged"));
    signal << interface << values << QStringList();
    send(signal);
}

bool FakeBluez::properties(const QDBusMessage& message)
{
    const QString path = message.path();
    const QString name = message.arguments().value(1).toString();
    const QString adapter = path.section(u'/', 3, 3);
    if (message.member() == QLatin1String("Get")) {
        QVariant value;
        if (adapters.contains(adapter) && path == adapterPath(adapter) && name == QLatin1String("Powered")) {
            value = adapters[adapter].powered;
        }
        send(message.createReply(QVariant::fromValue(QDBusVariant(value))));
        return true;
    }
    if (message.member() != QLatin1String("Set")) {
        return false;
    }
    const QVariant value = message.arguments().value(2).value<QDBusVariant>().variant();
    writes << QStringLiteral("%1 %2=%3").arg(path, name, value.toString());
    if (adapters.contains(adapter) && path == adapterPath(adapter)) {
        Adapter& target = adapters[adapter];
        if (name == QLatin1String("Powered") && target.busyWhilePending && target.powerPending) {
            send(message.createErrorReply(
                QStringLiteral("org.bluez.Error.Busy"), QStringLiteral("Power change pending")));
            return true;
        }
        if (name == QLatin1String("Powered") && target.power == Adapter::Refuses) {
            send(message.createErrorReply(QStringLiteral("org.bluez.Error.Failed"), QStringLiteral("Failed")));
            return true;
        }
        send(message.createReply());
        if (name == QLatin1String("Discoverable")) {
            // A write takes precedence over a filter's visibility.
            target.discoverable = value.toBool();
            target.visibleByFilter = false;
            changed(path, QStringLiteral("org.bluez.Adapter1"), { { name, value } });
        }
        if (name == QLatin1String("Powered") && target.power == Adapter::Works) {
            const bool on = value.toBool();
            const int delay = target.powerDelayMs;
            if (target.busyWhilePending) {
                target.powerPending = true;
                target.pendingOn = on;
            }
            if (delay >= 0) {
                QTimer::singleShot(delay, this, [this, adapter, on] {
                    if (adapters.contains(adapter)) {
                        adapters[adapter].powerPending = false;
                        setPowered(adapter, on);
                    }
                });
            }
        }
        return true;
    }
    if (!devices.contains(path)) {
        send(message.createErrorReply(QStringLiteral("org.freedesktop.DBus.Error.UnknownObject"), path));
        return true;
    }
    if (name == QLatin1String("Trusted") && !devices[path].trustError.isEmpty()) {
        send(message.createErrorReply(devices[path].trustError, QStringLiteral("no")));
        return true;
    }
    setDevice(path, name, value);
    send(message.createReply());
    return true;
}

bool FakeBluez::agentManager(const QDBusMessage& message)
{
    const QString member = message.member();
    const QString agent = message.service() + u' ' + message.arguments().value(0).value<QDBusObjectPath>().path();
    if (member == QLatin1String("RegisterAgent")) {
        if (registerErrors > 0) {
            --registerErrors;
            send(message.createErrorReply(
                QStringLiteral("org.bluez.Error.Failed"), QStringLiteral("retry registration")));
            return true;
        }
        const QString capability = message.arguments().value(1).toString();
        calls << QStringLiteral("RegisterAgent ") + capability;
        if (agents.contains(agent)) {
            send(message.createErrorReply(
                QStringLiteral("org.bluez.Error.AlreadyExists"), QStringLiteral("Already Exists")));
            return true;
        }
        agents[agent] = capability;
        // BlueZ forgets the agents of a client that leaves the bus.
        auto* watcher =
            new QDBusServiceWatcher(message.service(), connection(), QDBusServiceWatcher::WatchForUnregistration, this);
        connect(watcher, &QDBusServiceWatcher::serviceUnregistered, this, [this, watcher, owner = message.service()] {
            watcher->deleteLater();
            const QStringList keys = agents.keys(); // forgetting changes the map
            for (const QString& key : keys) {
                if (key.section(u' ', 0, 0) == owner) {
                    forget(key);
                }
            }
        });
    } else if (member == QLatin1String("UnregisterAgent")) {
        calls << QStringLiteral("UnregisterAgent");
        if (!agents.contains(agent)) {
            send(message.createErrorReply(
                QStringLiteral("org.bluez.Error.DoesNotExist"), QStringLiteral("Does Not Exist")));
            return true;
        }
        forget(agent);
        send(QDBusMessage::createMethodCall(
            message.service(), agent.section(u' ', 1), QStringLiteral("org.bluez.Agent1"), QStringLiteral("Release")));
    } else if (member == QLatin1String("RequestDefaultAgent")) {
        calls << QStringLiteral("RequestDefaultAgent");
        if (defaultErrors > 0) {
            --defaultErrors;
            send(message.createErrorReply(QStringLiteral("org.bluez.Error.Failed"), QStringLiteral("retry default")));
            return true;
        }
        if (!agents.contains(agent)) {
            send(message.createErrorReply(
                QStringLiteral("org.bluez.Error.DoesNotExist"), QStringLiteral("Does Not Exist")));
            return true;
        }
        defaults.removeAll(agent);
        defaults << agent;
    } else {
        return false;
    }
    send(message.createReply());
    return true;
}

void FakeBluez::discovery(const QDBusMessage& message, const QString& name)
{
    Adapter& adapter = adapters[name];
    const QString client = message.service();
    const QString member = message.member();
    if (member == QLatin1String("SetDiscoveryFilter")) {
        const QVariantMap filter = qdbus_cast<QVariantMap>(message.arguments().value(0));
        const bool discoverable = filter.value(QStringLiteral("Discoverable")).toBool();
        calls << QStringLiteral("SetDiscoveryFilter %1 Discoverable=%2")
                     .arg(adapterPath(name), discoverable ? QStringLiteral("true") : QStringLiteral("false"));
        const int delay = adapter.filterDelayMs;
        auto finish = [this, message, name, client, discoverable] {
            if (!adapters.contains(name)) {
                send(message.createErrorReply(
                    QStringLiteral("org.bluez.Error.DoesNotExist"), QStringLiteral("Adapter gone")));
                return;
            }
            Adapter& current = adapters[name];
            current.filters[client] = discoverable;
            send(message.createReply());
            if (current.discovering.contains(client)) {
                applyFilter(name, client);
            }
        };
        if (delay > 0) {
            QTimer::singleShot(delay, this, finish);
        } else {
            finish();
        }
        return;
    }
    calls << member + u' ' + adapterPath(name);
    if (member == QLatin1String("StartDiscovery")) {
        if (!adapter.powered) {
            send(message.createErrorReply(
                QStringLiteral("org.bluez.Error.NotReady"), QStringLiteral("Resource Not Ready")));
            return;
        }
        if (adapter.startErrors > 0) {
            --adapter.startErrors;
            send(message.createErrorReply(QStringLiteral("org.bluez.Error.Failed"), QStringLiteral("Failed")));
            return;
        }
        if (adapter.discovering.contains(client)) {
            send(message.createErrorReply(
                QStringLiteral("org.bluez.Error.InProgress"), QStringLiteral("Operation already in progress")));
            return;
        }
        const bool first = adapter.discovering.isEmpty();
        adapter.discovering << client;
        send(message.createReply());
        if (first) {
            changed(
                adapterPath(name), QStringLiteral("org.bluez.Adapter1"), { { QStringLiteral("Discovering"), true } });
        }
        applyFilter(name, client);
        // BlueZ forgets the session of a client that leaves the bus.
        auto* watcher =
            new QDBusServiceWatcher(client, connection(), QDBusServiceWatcher::WatchForUnregistration, this);
        connect(watcher, &QDBusServiceWatcher::serviceUnregistered, this, [this, watcher, name, client] {
            watcher->deleteLater();
            if (adapters.contains(name) && adapters[name].discovering.contains(client)) {
                stopClient(name, client);
            }
        });
        return;
    }
    if (adapter.stopErrors > 0) {
        --adapter.stopErrors;
        send(message.createErrorReply(QStringLiteral("org.bluez.Error.Failed"), QStringLiteral("Stop refused")));
        return;
    }
    if (!adapter.discovering.contains(client)) {
        send(
            message.createErrorReply(QStringLiteral("org.bluez.Error.Failed"), QStringLiteral("No discovery started")));
        return;
    }
    send(message.createReply());
    stopClient(name, client);
}

void FakeBluez::applyFilter(const QString& name, const QString& client)
{
    Adapter& adapter = adapters[name];
    if (adapter.filters.value(client) && !adapter.discoverable) {
        adapter.discoverable = adapter.visibleByFilter = true;
        changed(adapterPath(name), QStringLiteral("org.bluez.Adapter1"), { { QStringLiteral("Discoverable"), true } });
    }
}

void FakeBluez::stopClient(const QString& name, const QString& client)
{
    Adapter& adapter = adapters[name];
    adapter.discovering.removeAll(client);
    adapter.filters.remove(client);
    if (!adapter.discovering.isEmpty()) {
        return;
    }
    QVariantMap values { { QStringLiteral("Discovering"), false } };
    if (adapter.visibleByFilter) {
        adapter.discoverable = adapter.visibleByFilter = false;
        values[QStringLiteral("Discoverable")] = false;
    }
    changed(adapterPath(name), QStringLiteral("org.bluez.Adapter1"), values);
}

void FakeBluez::forget(const QString& agent)
{
    agents.remove(agent);
    defaults.removeAll(agent);
    requests.remove(agent);
}

QString FakeBluez::agentFor(const QString& caller) const
{
    for (auto it = agents.keyBegin(); it != agents.keyEnd(); ++it) {
        if (it->section(u' ', 0, 0) == caller) {
            return *it;
        }
    }
    return defaultAgent();
}

bool FakeBluez::askAgent(const QString& agent, const QString& path, const QString& method,
    const QVariantList& arguments, const std::function<void(const QDBusMessage&)>& done)
{
    if (agent.isEmpty()) {
        agentLog << method + u' ' + path + QStringLiteral(" -> no agent");
        return false;
    }
    if (requests.contains(agent)) {
        agentLog << method + u' ' + path + QStringLiteral(" -> busy");
        return false;
    }
    QDBusMessage call = QDBusMessage::createMethodCall(
        agent.section(u' ', 0, 0), agent.section(u' ', 1), QStringLiteral("org.bluez.Agent1"), method);
    call.setArguments(arguments);
    const quint64 id = ++serial;
    requests[agent] = Request { path, method, id };
    auto* watcher = new QDBusPendingCallWatcher(connection().asyncCall(call, 120000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, agent, path, method, id, done] {
        watcher->deleteLater();
        // Cancelled meanwhile: BlueZ ignores a late reply.
        if (!requests.contains(agent) || requests[agent].serial != id) {
            return;
        }
        requests.remove(agent);
        const QDBusMessage reply = watcher->reply();
        QString answer = QStringLiteral("ok");
        if (reply.type() == QDBusMessage::ErrorMessage) {
            answer = reply.errorName();
        } else if (!reply.arguments().isEmpty()) {
            answer = reply.arguments().value(0).toString();
        }
        agentLog << method + u' ' + path + QStringLiteral(" -> ") + answer;
        done(reply);
    });
    return true;
}

void FakeBluez::display(const QString& agent, const QString& path, const QVariantList& arguments)
{
    if (agent.isEmpty()) {
        return;
    }
    QDBusMessage call = QDBusMessage::createMethodCall(agent.section(u' ', 0, 0), agent.section(u' ', 1),
        QStringLiteral("org.bluez.Agent1"), QStringLiteral("DisplayPasskey"));
    call.setArguments(arguments);
    send(call);
    agentLog << QStringLiteral("DisplayPasskey ") + path + u' ' + arguments.value(2).toString();
}

void FakeBluez::finishPair(const QString& path, const QString& error)
{
    if (!pending.contains(path)) {
        return;
    }
    const QDBusMessage message = pending.take(path);
    if (!error.isEmpty()) {
        send(message.createErrorReply(error, QStringLiteral("no")));
        return;
    }
    setDevice(path, QStringLiteral("Paired"), true);
    send(message.createReply());
}

void FakeBluez::pairAfter(const QString& path, const QDBusMessage& reply, bool accepted)
{
    if (reply.type() == QDBusMessage::ErrorMessage) {
        finishPair(path,
            reply.errorName() == QLatin1String("org.bluez.Error.Rejected")
                ? QStringLiteral("org.bluez.Error.AuthenticationRejected")
                : reply.errorName() == QLatin1String("org.bluez.Error.Canceled")
                ? QStringLiteral("org.bluez.Error.AuthenticationCanceled")
                : QStringLiteral("org.bluez.Error.AuthenticationFailed"));
    } else {
        finishPair(path, accepted ? QString() : QStringLiteral("org.bluez.Error.AuthenticationFailed"));
    }
}

void FakeBluez::pair(const QDBusMessage& message)
{
    const QString path = message.path();
    const Device& device = devices[path];
    if (device.paired) {
        send(message.createErrorReply(
            QStringLiteral("org.bluez.Error.AlreadyExists"), QStringLiteral("Already Exists")));
        return;
    }
    message.setDelayedReply(true);
    pending[path] = message;
    if (device.pairHangs) {
        return;
    }
    const QString agent = agentFor(message.service());
    const QVariant object = QVariant::fromValue(QDBusObjectPath(path));
    const quint32 passkey = device.passkey;
    const QString pin = device.pin;
    bool asked = true;
    switch (device.method) {
    case Device::JustWorks:
        QTimer::singleShot(device.pairDelay, this, [this, path] {
            if (devices.contains(path)) {
                finishPair(path, devices[path].pairError);
            }
        });
        return;
    case Device::Confirm:
        asked = askAgent(agent, path, QStringLiteral("RequestConfirmation"), { object, passkey },
            [this, path](const QDBusMessage& reply) { pairAfter(path, reply, true); });
        break;
    case Device::EnterPasskey:
        asked = askAgent(agent, path, QStringLiteral("RequestPasskey"), { object },
            [this, path, passkey](
                const QDBusMessage& reply) { pairAfter(path, reply, reply.arguments().value(0).toUInt() == passkey); });
        break;
    case Device::LegacyPin:
        asked = askAgent(
            agent, path, QStringLiteral("RequestPinCode"), { object }, [this, path, pin](const QDBusMessage& reply) {
                pairAfter(path, reply, pin.isEmpty() || reply.arguments().value(0).toString() == pin);
            });
        break;
    case Device::ShowPin:
        // BlueZ gives the PIN to the kernel once the agent replied; the
        // user then types it on the device.
        asked = askAgent(
            agent, path, QStringLiteral("DisplayPinCode"), { object, pin }, [this, path](const QDBusMessage& reply) {
                if (reply.type() == QDBusMessage::ErrorMessage) {
                    pairAfter(path, reply, false);
                } else if (devices.contains(path)) {
                    QTimer::singleShot(devices[path].pairDelay, this, [this, path] { finishPair(path, QString()); });
                }
            });
        break;
    case Device::ShowPasskey:
        // The user types it on the device: the digits arrive, then the
        // pairing ends.
        display(agent, path, { object, passkey, QVariant::fromValue(quint16(0)) });
        QTimer::singleShot(device.pairDelay / 2, this, [this, agent, path, object, passkey] {
            if (pending.contains(path)) {
                display(agent, path, { object, passkey, QVariant::fromValue(quint16(3)) });
            }
        });
        QTimer::singleShot(device.pairDelay, this, [this, path] { finishPair(path, QString()); });
        return;
    }
    if (!asked) {
        finishPair(path, QStringLiteral("org.bluez.Error.AuthenticationFailed"));
    }
}

void FakeBluez::connectDevice(const QDBusMessage& message)
{
    const QString path = message.path();
    message.setDelayedReply(true);
    QTimer::singleShot(devices[path].connectDelay, this, [this, message, path] {
        if (!devices.contains(path)) {
            return;
        }
        const Device& device = devices[path];
        if (!device.connectError.isEmpty()) {
            send(message.createErrorReply(device.connectError, device.connectMessage));
            return;
        }
        if (device.connected) {
            send(message.createErrorReply(
                QStringLiteral("org.bluez.Error.AlreadyConnected"), QStringLiteral("Already Connected")));
            return;
        }
        setDevice(path, QStringLiteral("Connected"), true);
        send(message.createReply());
    });
}

void FakeLogind::set(bool nowActive, bool nowLocked)
{
    QVariantMap changed;
    if (nowActive != active) {
        changed[QStringLiteral("Active")] = nowActive;
    }
    if (nowLocked != locked) {
        changed[QStringLiteral("LockedHint")] = nowLocked;
    }
    active = nowActive;
    locked = nowLocked;
    if (changed.isEmpty()) {
        return;
    }
    QDBusMessage signal = QDBusMessage::createSignal(QLatin1String(sessionPath),
        QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("PropertiesChanged"));
    signal << QStringLiteral("org.freedesktop.login1.Session") << changed << QStringList();
    connection().send(signal);
}

bool FakeLogind::handleMessage(const QDBusMessage& message, const QDBusConnection&)
{
    if (message.member() == QLatin1String("GetSession") && message.path() == QLatin1String("/org/freedesktop/login1")) {
        connection().send(message.createReply(QVariant::fromValue(QDBusObjectPath(QLatin1String(sessionPath)))));
        return true;
    }
    if (message.path() != QLatin1String(sessionPath)
        || message.interface() != QLatin1String("org.freedesktop.DBus.Properties")) {
        return false;
    }
    const QVariantMap properties { { QStringLiteral("Id"), QStringLiteral("fake") },
        { QStringLiteral("Active"), active }, { QStringLiteral("LockedHint"), locked } };
    if (message.member() == QLatin1String("GetAll")) {
        if (getAllErrors > 0) {
            --getAllErrors;
            connection().send(message.createErrorReply(
                QStringLiteral("org.freedesktop.DBus.Error.Failed"), QStringLiteral("temporary failure")));
            return true;
        }
        if (getAllMalformed > 0) {
            --getAllMalformed;
            connection().send(message.createReply(QStringLiteral("malformed")));
            return true;
        }
        connection().send(message.createReply(QVariant::fromValue(properties)));
        return true;
    }
    if (message.member() == QLatin1String("Get")) {
        connection().send(message.createReply(
            QVariant::fromValue(QDBusVariant(properties.value(message.arguments().value(1).toString())))));
        return true;
    }
    return false;
}

bool startFakes(QThread& thread, const QString& address, FakeBluez*& fake, FakeLogind*& logind)
{
    fake = new FakeBluez;
    fake->bus = QStringLiteral("fake-bluez");
    fake->moveToThread(&thread);
    logind = new FakeLogind;
    logind->bus = QStringLiteral("fake-logind");
    logind->moveToThread(&thread);
    bool ok = false;
    fake->run([&] {
        QDBusConnection bluez = QDBusConnection::connectToBus(address, fake->bus);
        ok = bluez.registerService(QStringLiteral("org.bluez"))
            && bluez.registerVirtualObject(QStringLiteral("/"), fake, QDBusConnection::SubPath);
        QDBusConnection login1 = QDBusConnection::connectToBus(address, logind->bus);
        ok = ok && login1.registerService(QStringLiteral("org.freedesktop.login1"))
            && login1.registerVirtualObject(
                QStringLiteral("/org/freedesktop/login1"), logind, QDBusConnection::SubPath);
    });
    return ok;
}

void stopFakes(FakeBluez*& fake, FakeLogind*& logind)
{
    fake->run([&] {
        QDBusConnection::disconnectFromBus(fake->bus);
        QDBusConnection::disconnectFromBus(logind->bus);
    });
    QMetaObject::invokeMethod(
        fake,
        [&] {
            delete logind;
            delete fake;
        },
        Qt::BlockingQueuedConnection);
    fake = nullptr;
    logind = nullptr;
}
