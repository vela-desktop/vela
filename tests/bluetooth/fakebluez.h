// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// A fake BlueZ for the Bluetooth tests (docs/bluetooth.md §11), on a private
// system bus. It serves the ObjectManager, Adapter1, Device1, Battery1 and
// AgentManager1, and each device follows a script: how it pairs (which
// agent request it makes), how pairing ends and after how long, whether
// Connect and Set Trusted work. Agents are kept as BlueZ keeps them: a
// default-agent stack, and one open request per agent, a second one
// refused as busy. Devices can also ask by themselves, through the default
// agent. Discovery is per client, with the Discoverable filter as BlueZ
// 5.86 applies it (§6.6). It records the calls it gets, every property
// written, and what each agent answered, so the tests can check what
// vela-bluetooth did.
//
// FakeLogind is the logind session the daemon follows (§6.7), with Active
// and LockedHint.
//
// Both live in a thread of their own (the daemon under test calls them
// while the test waits); the test reaches them through run().

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusVariant>
#include <QDBusVirtualObject>
#include <QMap>
#include <QMetaObject>
#include <QStringList>
#include <QThread>

#include <functional>

using FakeInterfaces = QMap<QString, QVariantMap>;
using FakeObjects = QMap<QDBusObjectPath, FakeInterfaces>;
Q_DECLARE_METATYPE(FakeInterfaces)
Q_DECLARE_METATYPE(FakeObjects)

class FakeBluez : public QDBusVirtualObject {
public:
    struct Adapter {
        Adapter() = default;
        Adapter(const QString& address, const QString& alias)
            : address(address)
            , alias(alias)
        {
        }

        QString address;
        QString alias;
        bool powered = true;
        // How Set Powered goes: done 50 ms later, refused, or accepted and
        // never done. Tests may hold an accepted change and reject another
        // Set as Busy until completePendingPower() applies it.
        enum { Works, Refuses, Never } power = Works;
        bool busyWhilePending = false;
        bool powerPending = false;
        bool pendingOn = false;
        int powerDelayMs = 50; // negative: finish explicitly in the test
        bool discoverable = false;
        // The clients discovering, by unique name, and each client's
        // Discoverable filter.
        QStringList discovering;
        QMap<QString, bool> filters;
        // The adapter is visible because of a filter (not a write): it
        // stops being so with the last discovering client.
        bool visibleByFilter = false;
        // StartDiscovery fails, this many times.
        int startErrors = 0;
        int stopErrors = 0;
        int filterDelayMs = 0; // in-flight SetDiscoveryFilter test
    };

    struct Device {
        QString adapter; // "hci0"
        QString address;
        QString alias;
        QString icon;
        // How it pairs: Just Works (no request), a passkey to confirm, a
        // passkey typed on this PC, a passkey shown here and typed on the
        // device, a legacy PIN typed here (it accepts `pin`, any if empty),
        // or a PIN BlueZ makes and the agent shows (DisplayPinCode).
        enum { JustWorks, Confirm, EnterPasskey, ShowPasskey, LegacyPin, ShowPin } method = JustWorks;
        quint32 passkey = 123456;
        QString pin;
        bool paired = false;
        bool trusted = false;
        bool connected = false;
        int battery = -1;
        int rssi = 0; // 0: none
        // Pair: replied after `pairDelay` ms with `pairError` (empty: it
        // works), or never (`pairHangs`) until CancelPairing.
        QString pairError;
        int pairDelay = 20;
        bool pairHangs = false;
        QString trustError;
        QString connectError;
        QString connectMessage;
        int connectDelay = 20;
    };

    QMap<QString, Adapter> adapters; // by name: "hci0"
    QMap<QString, Device> devices; // by path
    QStringList calls; // "Pair /org/bluez/hci0/dev_...", "RegisterAgent KeyboardDisplay"
    QStringList writes; // "/org/bluez/hci0 Powered=true"
    // What the agents were asked and answered:
    // "RequestConfirmation /org/bluez/hci0/dev_... -> ok", "... -> busy".
    QStringList agentLog;
    // The default-agent stack, as "owner path": the last is the default.
    QStringList defaults;
    QString bus;
    int managedErrors = 0;
    int managedMalformed = 0;
    int registerErrors = 0;
    int defaultErrors = 0;
    bool removeDoesNotExist = false;

    QString defaultAgent() const { return defaults.isEmpty() ? QString() : defaults.last(); }

    static QString adapterPath(const QString& name);
    static QString devicePath(const QString& adapter, const QString& address);

    QDBusConnection connection() const { return QDBusConnection(bus); }

    // Runs `work` in the fake's thread and waits for it.
    void run(const std::function<void()>& work);

    // ---------------------------------------------------- the bus (D-Bus) --

    QString introspect(const QString&) const override { return {}; }

    bool handleMessage(const QDBusMessage& message, const QDBusConnection&) override;

    // ------------------------------------------ what the test changes --

    void addAdapter(const QString& name, const Adapter& adapter);
    void removeAdapter(const QString& name);
    QString addDevice(const Device& device);
    void removeDevice(const QString& path);

    // Outside Vela: a hardware key, another desktop. Turning off ends
    // every discovery and the visibility.
    void setPowered(const QString& name, bool on);
    void completePendingPower(const QString& name);

    // BlueZ stops discovering by itself (an adapter reset): every client's
    // session goes, as does the visibility a filter gave.
    void stopDiscoveryOutside(const QString& name);

    // Visible by someone else's doing (another desktop's setting).
    void setDiscoverableOutside(const QString& name, bool on);

    // Whether `client` (a unique name) discovers on `name`.
    bool discovers(const QString& name, const QString& client) const;
    void setDevice(const QString& path, const QString& name, const QVariant& value);

    // bluetoothd stops (`leave`), releasing its agents, and starts again
    // (`come back`) without any.
    bool leave();
    bool comeBack() { return connection().registerService(QStringLiteral("org.bluez")); }

    // Forgets every agent, as when each test starts.
    void forgetAgents();

    // As each test starts: no agents, and no adapter but hci0 (on, "vela-pc")
    // with a mouse nearby, whose path goes to `path`. The mouse, for the
    // test's other devices to start from.
    Device resetToMouse(QString& path);

    // The device asks by itself, through the default agent: `method`
    // ("RequestConfirmation", "RequestAuthorization", "AuthorizeService",
    // "RequestPinCode", "RequestPasskey", "DisplayPasskey") with `extra`
    // after the device. Accepting a pairing request pairs the device.
    void ask(const QString& path, const QString& method, const QVariantList& extra = {});

    // BlueZ gives up on the agent's open request about `path` (its
    // timeout, the device going): Cancel goes to the agent.
    void cancelRequestOn(const QString& path);

    // Calls the agent at `owner path` as BlueZ would, for a test that
    // pretends to be BlueZ's impostor. The reply, or the error name.
    QString callAgent(const QString& agent, const QString& method, const QVariantList& arguments);

private:
    QMap<QString, QDBusMessage> pending; // Pair waiting for its reply, by device
    QMap<QString, QString> agents; // "owner path" -> capability

    // The one open request of an agent, by "owner path" (§6.5).
    struct Request {
        QString device;
        QString method;
        quint64 serial = 0;
    };
    QMap<QString, Request> requests;
    quint64 serial = 0;

    void send(const QDBusMessage& message);
    FakeInterfaces adapterInterfaces(const QString& name) const;
    FakeInterfaces deviceInterfaces(const QString& path) const;
    void interfacesAdded(const QString& path, const FakeInterfaces& interfaces);
    void changed(const QString& path, const QString& interface, const QVariantMap& values);
    bool properties(const QDBusMessage& message);
    bool agentManager(const QDBusMessage& message);

    // ---------------------------------------------------- discovery --

    // StartDiscovery, StopDiscovery and SetDiscoveryFilter of one client,
    // as src/adapter.c does them: the Discoverable filter makes the adapter
    // visible only if it isn't already (set_discovery_discoverable), and
    // that visibility ends with the last discovering client
    // (discovery_stop).
    void discovery(const QDBusMessage& message, const QString& name);
    void applyFilter(const QString& name, const QString& client);
    void stopClient(const QString& name, const QString& client);

    // The previous default agent is default again (remove_default_agent).
    void forget(const QString& agent);

    // The agent of Pair's caller, else the default one (agent_get).
    QString agentFor(const QString& caller) const;

    // One request to `agent`; `done` gets its reply. Refused at once if the
    // agent has one open already (-EBUSY in src/agent.c).
    bool askAgent(const QString& agent, const QString& path, const QString& method, const QVariantList& arguments,
        const std::function<void(const QDBusMessage&)>& done);

    // DisplayPasskey expects no reply.
    void display(const QString& agent, const QString& path, const QVariantList& arguments);

    // Pair's reply: `error` empty, paired.
    void finishPair(const QString& path, const QString& error);

    // Pair after the agent's reply: a refusal of the agent's is the
    // pairing's (AuthenticationRejected, AuthenticationCanceled).
    void pairAfter(const QString& path, const QDBusMessage& reply, bool accepted);
    void pair(const QDBusMessage& message);
    void connectDevice(const QDBusMessage& message);
};

// logind's Manager.GetSession and one session, with Active and LockedHint
// (docs/bluetooth.md §6.7). Every session id names it.
class FakeLogind : public QDBusVirtualObject {
public:
    static constexpr const char* sessionPath = "/org/freedesktop/login1/session/fake";
    bool active = true;
    bool locked = false;
    int getAllErrors = 0;
    int getAllMalformed = 0;
    QString bus;

    QDBusConnection connection() const { return QDBusConnection(bus); }

    // The user switches to another console or user (`active` false), or
    // the lock screen comes up (`locked`).
    void set(bool nowActive, bool nowLocked);

    QString introspect(const QString&) const override { return {}; }

    bool handleMessage(const QDBusMessage& message, const QDBusConnection&) override;
};

// The fake BlueZ and logind in `thread`, on the system bus at `address` as
// org.bluez and org.freedesktop.login1. False when they couldn't take their
// names.
bool startFakes(QThread& thread, const QString& address, FakeBluez*& fake, FakeLogind*& logind);

// Off the bus and deleted, in their thread (still running).
void stopFakes(FakeBluez*& fake, FakeLogind*& logind);
