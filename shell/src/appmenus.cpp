// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "appmenus.h"

#include "../../common/dbuscall.h"
#include "compositorsocket.h"
#include "dbusmenu.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusServiceWatcher>
#include <QDBusVariant>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>

#include <algorithm>
#include <optional>
#include <utility>

namespace {

constexpr QLatin1StringView registrarService("com.canonical.AppMenu.Registrar");
constexpr QLatin1StringView registrarPath("/com/canonical/AppMenu/Registrar");

// Any app can register, as many times as it likes. What fits is also what the
// compositor takes, and all of it in the connection's queue.
constexpr int maxRegistrations = 256;
constexpr int maxRegistrationsPerApp = 64;
constexpr int maxPath = 128;
// What the compositor takes (command_parse.h): entries, and bytes on a line,
// the newline included.
constexpr int maxEntries = 33; // the last says that there are more
constexpr qsizetype maxLine = 4095;
constexpr int refreshMs = 50; // changes come in bursts: a menu bar being filled
constexpr int answerMs = 2000;
constexpr int prepareMs = 300; // an app that fills a menu slowly shows what it had
constexpr int maxPrepared = 64; // submenus asked to fill themselves at once
constexpr int clickMs = 1000;
constexpr int more = 0; // the "…": VELA_APP_MENU_MORE

// Any app names the service, sandboxed ones too: one that isn't running stays so.
QDBusMessage call(const QString& service, const QString& path, const char* method, const QVariantList& arguments)
{
    QDBusMessage message =
        QDBusMessage::createMethodCall(service, path, dbusmenu::interface, QString::fromLatin1(method));
    message.setAutoStartService(false);
    message.setArguments(arguments);
    return message;
}

QDBusMessage busCall(const char* method)
{
    return QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.DBus"),
        QStringLiteral("/org/freedesktop/DBus"), QStringLiteral("org.freedesktop.DBus"), QString::fromLatin1(method));
}

QByteArray activeLine(const QString& window, uint serial, const QByteArray& entry)
{
    return "app-menu-active " + window.toLatin1() + ' ' + QByteArray::number(serial) + ' ' + entry;
}

void sendEvent(const QString& service, const QString& path, int entry, const QString& event)
{
    QDBusConnection::sessionBus().asyncCall(call(service, path, "Event",
        { entry, event, QVariant::fromValue(QDBusVariant(QVariant(0))), uint(QDateTime::currentSecsSinceEpoch()) }));
}

std::optional<QVariantMap> layoutOf(const QDBusPendingCall& finished)
{
    const QDBusMessage reply = finished.reply();
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().size() < 2
        || !reply.arguments().at(1).canConvert<QDBusArgument>()) {
        return std::nullopt;
    }
    const auto root = reply.arguments().at(1).value<QDBusArgument>();
    if (root.currentSignature() != QLatin1String("(ia{sv}av)")) {
        return std::nullopt;
    }
    return dbusmenu::parseEntry(root);
}

// What a line can't hold as it is: separators, control characters and "%".
QByteArray encoded(const QString& label)
{
    QByteArray out;
    const QByteArray utf8 = label.toUtf8();
    for (const char c : utf8) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte <= 0x20 || byte == '%' || byte == 0x7f) {
            out += '%' + QByteArray::number(byte, 16).rightJustified(2, '0');
        } else {
            out += c;
        }
    }
    return out;
}

QString shortened(const QString& label, qsizetype length)
{
    if (label.size() <= length) {
        return label;
    }
    QString cut = label.first(length - 1);
    if (cut.back().isHighSurrogate()) {
        cut.chop(1);
    }
    return cut + u'…';
}

void submenus(const QVariantList& entries, const QSet<int>& known, QList<int>& out)
{
    for (const QVariant& value : entries) {
        const QVariantMap entry = value.toMap();
        if (!entry.value(QStringLiteral("submenu")).toBool()) {
            continue;
        }
        const int id = entry.value(QStringLiteral("id")).toInt();
        if (!known.contains(id) && out.size() < maxPrepared) {
            out.append(id);
        }
        submenus(entry.value(QStringLiteral("children")).toList(), known, out);
    }
}

} // namespace

// ------------------------------------------------------------- registrar --

AppMenuRegistrar::AppMenuRegistrar(QObject* parent)
    : QObject(parent)
    , m_owners(new QDBusServiceWatcher(this))
{
    m_owners->setConnection(QDBusConnection::sessionBus());
    m_owners->setWatchMode(QDBusServiceWatcher::WatchForUnregistration);
    connect(m_owners, &QDBusServiceWatcher::serviceUnregistered, this, [this](const QString& service) {
        m_owners->removeWatchedService(service);
        const auto all = m_registrations.values();
        for (const Registration& registration : all) {
            if (registration.service == service) {
                remove(registration.window, service);
            }
        }
    });
}

bool AppMenuRegistrar::registerService()
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.registerObject(
            registrarPath, this, QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals)) {
        return false;
    }
    if (!bus.registerService(registrarService)) {
        bus.unregisterObject(registrarPath);
        return false;
    }
    return true;
}

QList<AppMenuRegistrar::Registration> AppMenuRegistrar::registrations() const
{
    return m_registrations.values();
}

void AppMenuRegistrar::RegisterWindow(uint windowId, const QDBusObjectPath& menuObjectPath)
{
    const QString service = message().service();
    const std::pair key { service, windowId };
    if (menuObjectPath.path().isEmpty() || menuObjectPath.path().size() > maxPath) {
        sendErrorReply(QDBusError::InvalidArgs, QStringLiteral("Not a usable object path"));
        return;
    }
    const auto mine = std::count_if(m_registrations.cbegin(), m_registrations.cend(),
        [&service](const Registration& registration) { return registration.service == service; });
    if (!m_registrations.contains(key)
        && (m_registrations.size() >= maxRegistrations || mine >= maxRegistrationsPerApp)) {
        sendErrorReply(QDBusError::LimitsExceeded, QStringLiteral("Too many menus"));
        return;
    }
    m_left.remove(key);
    m_registrations.insert(key, { windowId, 0, service, menuObjectPath.path() });
    m_owners->addWatchedService(service);
    Q_EMIT WindowRegistered(windowId, service, menuObjectPath);
    askProcess(key);
}

// Whose it is, without making the app wait for the answer.
void AppMenuRegistrar::askProcess(const std::pair<QString, uint>& key)
{
    QDBusMessage who = busCall("GetConnectionUnixProcessID");
    who << key.first;
    vela::dbus::call(QDBusConnection::sessionBus(), who, this, [this, key](const QDBusPendingReply<uint>& reply) {
        const auto found = m_registrations.find(key);
        if (found != m_registrations.end()) {
            found->pid = reply.isError() ? 0 : reply.value();
            Q_EMIT registered(found->window, found->pid, found->service, found->path);
        }
    });
}

void AppMenuRegistrar::adopt(const Registration& registration)
{
    const std::pair key { registration.service, registration.window };
    if (m_registrations.contains(key) || m_left.contains(key)) {
        return;
    }
    // First: the app may leave or unregister while the bus answers.
    m_registrations.insert(key, registration);
    m_owners->addWatchedService(registration.service);
    if (registration.pid == 0) {
        askProcess(key); // the previous shell went before it knew
    }
    QDBusMessage alive = busCall("NameHasOwner");
    alive << registration.service;
    vela::dbus::call(QDBusConnection::sessionBus(), alive, this, [this, key](const QDBusPendingReply<bool>& reply) {
        if (reply.isError() || !reply.value()) {
            remove(key.second, key.first);
        }
    });
}

void AppMenuRegistrar::adopted()
{
    m_adopted = true;
    m_left.clear();
}

void AppMenuRegistrar::UnregisterWindow(uint windowId)
{
    const QString service = message().service();
    // Perhaps one a previous shell took, which this one hasn't heard of yet.
    if (!m_adopted && m_left.size() < maxRegistrations) {
        m_left.insert({ service, windowId });
    }
    remove(windowId, service);
}

void AppMenuRegistrar::remove(uint window, const QString& service)
{
    if (m_registrations.remove({ service, window })) {
        Q_EMIT WindowUnregistered(window);
        Q_EMIT unregistered(window, service);
    }
}

QString AppMenuRegistrar::GetMenuForWindow(uint windowId, QDBusObjectPath& menuObjectPath)
{
    for (const Registration& registration : std::as_const(m_registrations)) {
        if (registration.window == windowId) {
            menuObjectPath = QDBusObjectPath(registration.path);
            return registration.service;
        }
    }
    menuObjectPath = QDBusObjectPath(QStringLiteral("/"));
    return {};
}

// -------------------------------------------------------------- the menus --

// Hears that a menu changed; without a slot of its own per menu, one app's
// signals would refresh every window's.
class MenuChanges : public QObject {
    Q_OBJECT
public:
    MenuChanges(const QString& service, const QString& path)
    {
        for (const char* name : { "LayoutUpdated", "ItemsPropertiesUpdated" }) {
            QDBusConnection::sessionBus().connect(
                service, path, dbusmenu::interface, QString::fromLatin1(name), this, SLOT(heard()));
        }
    }
public Q_SLOTS:
    void heard() { Q_EMIT changed(); }
Q_SIGNALS:
    void changed();
};

struct AppMenus::Window {
    QString service; // a connection's own name: it doesn't pass to another
    QString path;
    bool active = false;
    QVariantList entries; // of the bar
    QByteArray sent;
    uint serial = 0; // the compositor's, of this association
    int failures = 0;
    bool asking = false; // a GetLayout hasn't come back
    bool stale = false; // and the menu has changed since
    std::unique_ptr<MenuChanges> changes;
    QTimer refresh;
};

struct AppMenus::Popup {
    QString window;
    std::weak_ptr<Window> association;
    uint serial = 0; // the association's
    QString service;
    QString path;
    int id = -1; // the entry, which may be one the "…" holds
    int anchor = -1; // the entry of the bar it opens under
    QString screen;
    int top = 0;
    int bottom = 0;
    bool keyboard = false;
    int shown = 0; // the serial of the menu on screen, 0 without one
    QVariantList bar; // [{ id, x, width }]
    QSet<int> prepared; // told that they are about to show
};

AppMenus::AppMenus(QObject* parent, const QString& socketPath)
    : QObject(parent)
    , m_connection(CompositorConnection::Lines::Newest)
{
    connect(&m_connection, &CompositorConnection::connected, this, [this] {
        if (m_registrar) {
            m_connection.send("app-menu-registrar");
        }
        m_subscribed = true;
        m_connection.send("watch app-menus");
    });
    connect(&m_connection, &CompositorConnection::line, this, &AppMenus::apply);
    // Queued: a send() that fails says so at once, from within whatever sent.
    connect(
        &m_connection, &CompositorConnection::disconnected, this,
        [this] {
            m_windows.clear();
            m_clicks.clear();
            close(true);
        },
        Qt::QueuedConnection);
    m_connection.open(socketPath.isEmpty() ? compositor::socketPath() : socketPath);
}

AppMenus::~AppMenus()
{
    disconnect(&m_connection, nullptr, this, nullptr);
}

void AppMenus::setEnabled(bool on)
{
    m_wanted = on;
    if (on) {
        own();
    }
}

void AppMenus::own()
{
    if (m_registrar || !m_wanted) {
        return;
    }
    // Another desktop's, around a nested Vela: its apps' menus are its own until it
    // goes. Watched before trying, or it could go in between.
    if (!m_otherRegistrar && QDBusConnection::sessionBus().isConnected()) {
        m_otherRegistrar = new QDBusServiceWatcher(
            registrarService, QDBusConnection::sessionBus(), QDBusServiceWatcher::WatchForUnregistration, this);
        connect(m_otherRegistrar, &QDBusServiceWatcher::serviceUnregistered, this, &AppMenus::own);
    }
    auto registrar = std::make_unique<AppMenuRegistrar>();
    if (!registrar->registerService()) {
        return;
    }
    // Late: what the previous shell took has gone by.
    if (!m_adopted && !m_subscribed) {
        m_subscribed = m_connection.send("watch app-menus");
    }
    m_registrar = registrar.release();
    m_registrar->setParent(this);
    connect(m_registrar, &AppMenuRegistrar::registered, this,
        [this](uint window, uint pid, const QString& service, const QString& path) {
            sendRegistration({ window, pid, service, path });
        });
    connect(m_registrar, &AppMenuRegistrar::unregistered, this, [this](uint window, const QString& service) {
        m_connection.send("app-menu-unregister " + QByteArray::number(window) + ' ' + service.toLatin1());
    });
    m_connection.send("app-menu-registrar");
}

void AppMenus::sendRegistration(const AppMenuRegistrar::Registration& registration)
{
    m_connection.send("app-menu-register " + QByteArray::number(registration.window) + ' '
        + QByteArray::number(registration.pid) + ' ' + registration.service.toLatin1() + ' '
        + registration.path.toLatin1());
}

// The registrations the compositor has and the registrar's, made the same at each
// connection: either may have restarted, and the apps not.
void AppMenus::reconcile(const QJsonArray& registrations)
{
    if (!m_registrar) {
        return;
    }
    QHash<std::pair<QString, uint>, std::pair<QString, uint>> theirs;
    for (const QJsonValue& value : registrations) {
        const QJsonObject object = value.toObject();
        const AppMenuRegistrar::Registration registration { uint(object.value(QStringLiteral("window")).toDouble()),
            uint(object.value(QStringLiteral("pid")).toDouble()), object.value(QStringLiteral("service")).toString(),
            object.value(QStringLiteral("path")).toString() };
        theirs.insert({ registration.service, registration.window }, { registration.path, registration.pid });
        if (!m_adopted) {
            m_registrar->adopt(registration);
        }
    }
    m_adopted = true;
    m_registrar->adopted();
    const auto ours = m_registrar->registrations();
    for (const AppMenuRegistrar::Registration& registration : ours) {
        const std::pair key { registration.service, registration.window };
        if (theirs.take(key) != std::pair { registration.path, registration.pid }) {
            sendRegistration(registration);
        }
    }
    for (auto it = theirs.cbegin(); it != theirs.cend(); ++it) {
        m_connection.send(
            "app-menu-unregister " + QByteArray::number(it.key().second) + ' ' + it.key().first.toLatin1());
    }
}

// The compositor's windows with a menu, all of them at every change.
void AppMenus::apply(const QByteArray& line)
{
    const QJsonDocument document = QJsonDocument::fromJson(line);
    if (!document.isObject()) {
        return;
    }
    if (m_subscribed) {
        // A shell that restarts with the setting off, in a session that began
        // with it on: its apps still count on the registrar (setEnabled).
        if (document.object().value(QStringLiteral("registrar")).toBool()) {
            m_wanted = true;
            own();
        }
        m_subscribed = false;
        reconcile(document.object().value(QStringLiteral("registrations")).toArray());
    }
    QSet<QString> present;
    const QJsonArray windows = document.object().value(QStringLiteral("menus")).toArray();
    for (const QJsonValue& value : windows) {
        const QJsonObject object = value.toObject();
        const QString id = object.value(QStringLiteral("window")).toString();
        const auto serial = uint(object.value(QStringLiteral("serial")).toDouble());
        if (id.isEmpty()) {
            continue;
        }
        present.insert(id);
        std::shared_ptr<Window> window = m_windows.value(id);
        if (!window || window->serial != serial) {
            window = std::make_shared<Window>();
            window->serial = serial;
            window->service = object.value(QStringLiteral("service")).toString();
            window->path = object.value(QStringLiteral("path")).toString();
            window->changes = std::make_unique<MenuChanges>(window->service, window->path);
            window->refresh.setSingleShot(true);
            connect(&window->refresh, &QTimer::timeout, this, [this, id] { refresh(id); });
            // Not restarted by the next change: a menu that keeps changing is
            // still read.
            connect(window->changes.get(), &MenuChanges::changed, this, [timer = &window->refresh] {
                if (!timer->isActive()) {
                    timer->start(refreshMs);
                }
            });
            m_windows.insert(id, window);
            // A highlight a shell that crashed left on.
            m_connection.send(activeLine(id, serial, "none"));
            refresh(id);
        }
        const bool active = object.value(QStringLiteral("active")).toBool();
        // Before its menu came, the user went elsewhere. Once it shows, the
        // keyboard is the menu's.
        if (window->active && !active && m_popup && m_popup->window == id && !m_popup->shown) {
            close(true);
        }
        window->active = active;
    }
    m_windows.removeIf([&present](auto it) { return !present.contains(it.key()); });
    if (m_popup && m_popup->association.expired()) {
        close(true); // the window is gone, or its menu is another one
    }
    // In order, those whose window has the keyboard. Without its window, never.
    const QList<Click> clicks = std::exchange(m_clicks, {});
    for (const Click& click : clicks) {
        const std::shared_ptr<Window> window = click.window.lock();
        if (window && window->active) {
            sendEvent(window->service, window->path, click.entry, QStringLiteral("clicked"));
        } else if (window) {
            m_clicks.append(click);
        }
    }
}

void AppMenus::refresh(const QString& id)
{
    const std::shared_ptr<Window> window = m_windows.value(id);
    if (!window) {
        return;
    }
    // One at a time: an app slower than its own changes would never be done.
    if (window->asking) {
        window->stale = true;
        return;
    }
    window->asking = true;
    vela::dbus::call(
        QDBusConnection::sessionBus(), call(window->service, window->path, "GetLayout", { 0, 1, QStringList() }), this,
        [this, id, weak = std::weak_ptr(window)](const QDBusPendingCall& finished) {
            const std::shared_ptr<Window> asked = weak.lock();
            if (!asked || asked != m_windows.value(id)) {
                return;
            }
            asked->asking = false;
            if (std::exchange(asked->stale, false)) {
                asked->refresh.start(refreshMs);
            }
            const std::optional<QVariantMap> root = layoutOf(finished);
            if (!root) {
                // It may announce the menu before it can answer for it, or be
                // busy starting. The last entries stay until it does.
                if (asked->failures < 6) {
                    asked->refresh.start(200 << asked->failures++);
                }
                return;
            }
            asked->failures = 0;
            asked->entries.clear();
            QSet<int> ids;
            const QVariantList children = root->value(QStringLiteral("children")).toList();
            for (const QVariant& child : children) {
                const QVariantMap entry = child.toMap();
                const int number = entry.value(QStringLiteral("id")).toInt();
                if (!entry.value(QStringLiteral("separator")).toBool()
                    && !entry.value(QStringLiteral("label")).toString().trimmed().isEmpty() && number > 0
                    && !ids.contains(number)) {
                    ids.insert(number);
                    asked->entries.append(entry);
                }
            }
            publish(id, *asked);
        },
        answerMs);
}

// The bar's entries, for the compositor to draw.
void AppMenus::publish(const QString& id, Window& window)
{
    QByteArray line;
    // A long line would end the connection: shorter labels then.
    for (const qsizetype length : { 60, 20, 8 }) {
        line = "app-menu " + id.toLatin1() + ' ' + QByteArray::number(window.serial);
        const QVariantList entries = window.entries.first(qMin(window.entries.size(), maxEntries));
        for (const QVariant& value : entries) {
            const QVariantMap entry = value.toMap();
            line += ' ' + QByteArray::number(entry.value(QStringLiteral("id")).toInt())
                + (entry.value(QStringLiteral("enabled")).toBool() ? ":e:" : ":d:")
                + QByteArray::number(entry.value(QStringLiteral("accessKey")).toUInt(), 16) + ':'
                + encoded(shortened(entry.value(QStringLiteral("label")).toString().trimmed(), length));
        }
        if (line.size() <= maxLine - 1) {
            break;
        }
    }
    if (line != window.sent && m_connection.send(line)) {
        window.sent = line;
    }
}

// ------------------------------------------------------------ an open menu --

void AppMenus::open(const QByteArray& arguments)
{
    const QList<QByteArray> parts = arguments.split(' ');
    if (parts.size() < 7) {
        return;
    }
    const QString id = QString::fromLatin1(parts.at(0));
    // Asked of the menu the window had before, whose entries were others.
    const std::shared_ptr<Window> window = m_windows.value(id);
    if (!window || window->serial != parts.at(1).toUInt()) {
        return;
    }
    close(true);
    m_popup = std::make_unique<Popup>();
    m_popup->window = id;
    m_popup->association = window;
    m_popup->serial = window->serial;
    m_popup->service = window->service;
    m_popup->path = window->path;
    m_popup->screen = QString::fromUtf8(parts.at(2));
    m_popup->top = parts.at(5).toInt();
    m_popup->bottom = parts.at(6).toInt();
    const QList<QByteArray> bar = parts.sliced(7);
    for (const QByteArray& part : bar) {
        const QList<QByteArray> entry = part.split(':');
        if (entry.size() == 3) {
            m_popup->bar.append(QVariantMap { { QStringLiteral("id"), entry.at(0).toInt() },
                { QStringLiteral("x"), entry.at(1).toInt() }, { QStringLiteral("width"), entry.at(2).toInt() } });
        }
    }
    show(parts.at(3).toInt(), parts.at(4) == "1");
}

QVariantMap AppMenus::barEntry(const Window& window, int id)
{
    for (const QVariant& value : window.entries) {
        if (value.toMap().value(QStringLiteral("id")).toInt() == id) {
            return value.toMap();
        }
    }
    return {};
}

void AppMenus::show(int id, bool keyboard)
{
    if (id != more) {
        const std::shared_ptr<Window> window = m_windows.value(m_popup->window);
        const QVariantMap entry = window ? barEntry(*window, id) : QVariantMap();
        const bool enabled = entry.value(QStringLiteral("enabled")).toBool();
        if (!enabled || !entry.value(QStringLiteral("submenu")).toBool()) {
            close(true);
            if (enabled) {
                deliver(window, id); // a command right on the bar
            }
            return;
        }
    }
    for (const int prepared : std::as_const(m_popup->prepared)) {
        sendEvent(m_popup->service, m_popup->path, prepared, QStringLiteral("closed"));
    }
    m_popup->id = id;
    m_popup->keyboard = keyboard;
    m_popup->prepared.clear();
    // An entry the bar has no room for opens under the "…".
    const bool onBar = std::any_of(m_popup->bar.cbegin(), m_popup->bar.cend(),
        [id](const QVariant& entry) { return entry.toMap().value(QStringLiteral("id")).toInt() == id; });
    m_popup->anchor = onBar ? id : more;
    m_connection.send(activeLine(m_popup->window, m_popup->serial, QByteArray::number(m_popup->anchor)));
    const int serial = ++m_serial;
    if (id == more) {
        load(serial, 0);
        return;
    }
    // Apps fill a menu when it's about to show.
    m_popup->prepared.insert(id);
    sendEvent(m_popup->service, m_popup->path, id, QStringLiteral("opened"));
    vela::dbus::call(
        QDBusConnection::sessionBus(), call(m_popup->service, m_popup->path, "AboutToShow", { id }), this,
        [this, serial](const QDBusPendingCall&) { load(serial, 0); }, prepareMs);
}

void AppMenus::load(int serial, int rounds)
{
    if (!m_popup || serial != m_serial) {
        return;
    }
    vela::dbus::call(
        QDBusConnection::sessionBus(),
        call(m_popup->service, m_popup->path, "GetLayout", { m_popup->id, -1, QStringList() }), this,
        [this, serial, rounds](const QDBusPendingCall& finished) {
            if (!m_popup || serial != m_serial) {
                return;
            }
            if (const std::optional<QVariantMap> root = layoutOf(finished)) {
                loaded(serial, *root, rounds);
            } else {
                close(true); // the app doesn't answer
            }
        },
        answerMs);
}

void AppMenus::loaded(int serial, const QVariantMap& root, int rounds)
{
    QVariantList entries = root.value(QStringLiteral("children")).toList();
    if (m_popup->id == more) {
        // Those of the bar that it doesn't show.
        entries.removeIf([this](const QVariant& entry) {
            const int id = entry.toMap().value(QStringLiteral("id")).toInt();
            return entry.toMap().value(QStringLiteral("separator")).toBool()
                || std::any_of(m_popup->bar.cbegin(), m_popup->bar.cend(),
                    [id](const QVariant& shown) { return shown.toMap().value(QStringLiteral("id")).toInt() == id; });
        });
    }
    // Its submenus too: they open without asking the app again. Filling one can
    // bring others.
    QList<int> waiting;
    submenus(entries, m_popup->prepared, waiting);
    if (!waiting.isEmpty() && rounds < 3) {
        const auto left = std::make_shared<qsizetype>(waiting.size());
        for (const int id : std::as_const(waiting)) {
            m_popup->prepared.insert(id);
            vela::dbus::call(
                QDBusConnection::sessionBus(), call(m_popup->service, m_popup->path, "AboutToShow", { id }), this,
                [this, serial, rounds, left](const QDBusPendingCall&) {
                    if (--*left == 0) {
                        load(serial, rounds + 1);
                    }
                },
                prepareMs);
        }
        return;
    }
    int x = 0;
    for (const QVariant& value : std::as_const(m_popup->bar)) {
        if (value.toMap().value(QStringLiteral("id")).toInt() == m_popup->anchor) {
            x = value.toMap().value(QStringLiteral("x")).toInt();
        }
    }
    m_popup->shown = serial;
    Q_EMIT menuReady({ { QStringLiteral("serial"), serial }, { QStringLiteral("id"), m_popup->anchor },
                         { QStringLiteral("screen"), m_popup->screen }, { QStringLiteral("x"), x },
                         { QStringLiteral("top"), m_popup->top }, { QStringLiteral("bottom"), m_popup->bottom },
                         { QStringLiteral("keyboard"), m_popup->keyboard }, { QStringLiteral("bar"), m_popup->bar } },
        entries);
}

void AppMenus::select(int id)
{
    if (!m_popup || id == m_popup->anchor) {
        return;
    }
    // Only another menu: passing over a command doesn't run it.
    if (id != more) {
        const std::shared_ptr<Window> window = m_windows.value(m_popup->window);
        const QVariantMap entry = window ? barEntry(*window, id) : QVariantMap();
        if (!entry.value(QStringLiteral("enabled")).toBool() || !entry.value(QStringLiteral("submenu")).toBool()) {
            return;
        }
    }
    show(id, false);
}

void AppMenus::step(int direction)
{
    if (!m_popup) {
        return;
    }
    const qsizetype count = m_popup->bar.size();
    qsizetype at = 0;
    while (at < count && m_popup->bar.at(at).toMap().value(QStringLiteral("id")).toInt() != m_popup->anchor) {
        ++at;
    }
    const int before = m_popup->id;
    for (qsizetype i = 1; i < count; ++i) {
        const qsizetype next = ((at + direction * i) % count + count) % count;
        select(m_popup->bar.at(next).toMap().value(QStringLiteral("id")).toInt());
        if (!m_popup || m_popup->id != before) {
            if (m_popup) {
                m_popup->keyboard = true;
            }
            return;
        }
    }
}

void AppMenus::closed()
{
    close(false);
}

void AppMenus::cancel()
{
    close(true);
}

void AppMenus::close(bool dismiss)
{
    if (!m_popup) {
        return;
    }
    const std::unique_ptr<Popup> popup = std::move(m_popup);
    m_closedSerial = popup->shown == m_serial ? popup->shown : 0;
    m_closedWindow = popup->association;
    ++m_serial;
    m_connection.send(activeLine(popup->window, popup->serial, "none"));
    for (const int id : std::as_const(popup->prepared)) {
        sendEvent(popup->service, popup->path, id, QStringLiteral("closed"));
    }
    if (dismiss && popup->shown) {
        Q_EMIT dismissed();
    }
}

void AppMenus::choose(const QVariantMap& menu, int entry)
{
    const int serial = menu.value(QStringLiteral("serial")).toInt();
    if (serial == 0 || serial != m_closedSerial) {
        return;
    }
    m_closedSerial = 0;
    if (const std::shared_ptr<Window> window = m_closedWindow.lock()) {
        deliver(window, entry);
    }
}

// Once the window has the keyboard back: Copy asks what has the focus.
void AppMenus::deliver(const std::shared_ptr<Window>& window, int entry)
{
    if (window->active) {
        sendEvent(window->service, window->path, entry, QStringLiteral("clicked"));
        return;
    }
    const int number = ++m_clickNumber;
    m_clicks.append({ number, window, entry });
    // Something else may have taken the keyboard for good.
    QTimer::singleShot(clickMs, this, [this, number] {
        const auto it =
            std::find_if(m_clicks.cbegin(), m_clicks.cend(), [number](const Click& c) { return c.number == number; });
        if (it == m_clicks.cend()) {
            return;
        }
        const Click click = *it;
        m_clicks.erase(it);
        if (const std::shared_ptr<Window> waiting = click.window.lock()) {
            sendEvent(waiting->service, waiting->path, click.entry, QStringLiteral("clicked"));
        }
    });
}

#include "appmenus.moc"

#include "moc_appmenus.cpp"
