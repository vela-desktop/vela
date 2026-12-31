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
#include <QtDebug>

#include <utility>

namespace {

const QString registrarService = QStringLiteral("com.canonical.AppMenu.Registrar");
const QString registrarPath = QStringLiteral("/com/canonical/AppMenu/Registrar");

// Any app can register, as many times as it likes.
constexpr int maxRegistrations = 256;
// What the compositor takes (command_parse.h): entries, and bytes on a line,
// the newline included.
constexpr int maxEntries = 32;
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
    if (!bus.registerObject(registrarPath, this,
            QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals)) {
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
    if (!m_registrations.contains(key) && m_registrations.size() >= maxRegistrations) {
        sendErrorReply(QDBusError::LimitsExceeded, QStringLiteral("Too many menus"));
        return;
    }
    m_registrations.insert(key, { windowId, 0, service, menuObjectPath.path() });
    m_owners->addWatchedService(service);
    Q_EMIT WindowRegistered(windowId, service, menuObjectPath);
    // Whose it is, without making the app wait for the answer.
    QDBusMessage who = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.DBus"),
        QStringLiteral("/org/freedesktop/DBus"), QStringLiteral("org.freedesktop.DBus"),
        QStringLiteral("GetConnectionUnixProcessID"));
    who << service;
    vela::dbus::call(QDBusConnection::sessionBus(), who, this, [this, key](const QDBusPendingReply<uint>& reply) {
        const auto found = m_registrations.find(key);
        if (found != m_registrations.end()) {
            found->pid = reply.isError() ? 0 : reply.value();
            Q_EMIT registered(*found);
        }
    });
}

void AppMenuRegistrar::UnregisterWindow(uint windowId)
{
    remove(windowId, message().service());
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
    QString service;
    QString path;
    bool active = false;
    QVariantList entries; // of the bar
    QByteArray sent;
    int failures = 0;
    int serial = 0; // of the last GetLayout
    std::unique_ptr<MenuChanges> changes;
    QTimer refresh;
};

struct AppMenus::Popup {
    QString window;
    QString service;
    QString path;
    int id = -1; // the entry, which may be one the "…" holds
    int anchor = -1; // the entry of the bar it opens under
    QString screen;
    int top = 0;
    int bottom = 0;
    bool keyboard = false;
    bool shown = false;
    QVariantList bar; // [{ id, x, width }]
    QSet<int> prepared; // told that they are about to show
};

AppMenus::AppMenus(QObject* parent, const QString& socketPath)
    : QObject(parent)
    , m_connection(CompositorConnection::Lines::Newest)
{
    connect(&m_connection, &CompositorConnection::connected, this, [this] {
        // The compositor may have restarted, and the apps not.
        if (m_registrar) {
            const auto all = m_registrar->registrations();
            for (const AppMenuRegistrar::Registration& registration : all) {
                sendRegistration(registration);
            }
        }
        m_connection.send("watch app-menus");
    });
    connect(&m_connection, &CompositorConnection::line, this, &AppMenus::apply);
    connect(&m_connection, &CompositorConnection::disconnected, this, [this] {
        m_windows.clear();
        m_click.reset();
        close(true);
    });
    m_clickTimeout.setSingleShot(true);
    m_clickTimeout.setInterval(clickMs);
    connect(&m_clickTimeout, &QTimer::timeout, this, &AppMenus::run);
    m_connection.open(socketPath.isEmpty() ? compositor::socketPath() : socketPath);
}

AppMenus::~AppMenus()
{
    disconnect(&m_connection, nullptr, this, nullptr);
}

void AppMenus::setEnabled(bool on)
{
    if (on) {
        own();
    }
}

void AppMenus::own()
{
    if (m_registrar) {
        return;
    }
    auto registrar = std::make_unique<AppMenuRegistrar>();
    if (!registrar->registerService()) {
        // Another desktop's, around a nested Vela: its apps' menus are its own.
        if (!m_otherRegistrar && QDBusConnection::sessionBus().isConnected()) {
            m_otherRegistrar = new QDBusServiceWatcher(registrarService, QDBusConnection::sessionBus(),
                QDBusServiceWatcher::WatchForUnregistration, this);
            connect(m_otherRegistrar, &QDBusServiceWatcher::serviceUnregistered, this, &AppMenus::own);
        }
        return;
    }
    m_registrar = registrar.release();
    m_registrar->setParent(this);
    connect(m_registrar, &AppMenuRegistrar::registered, this, &AppMenus::sendRegistration);
    connect(m_registrar, &AppMenuRegistrar::unregistered, this, [this](uint window, const QString& service) {
        m_connection.send("app-menu-unregister " + QByteArray::number(window) + ' ' + service.toLatin1());
    });
}

void AppMenus::sendRegistration(const AppMenuRegistrar::Registration& registration)
{
    m_connection.send("app-menu-register " + QByteArray::number(registration.window) + ' '
        + QByteArray::number(registration.pid) + ' ' + registration.service.toLatin1() + ' '
        + registration.path.toLatin1());
}

// The compositor's windows with a menu, all of them at every change.
void AppMenus::apply(const QByteArray& line)
{
    const QJsonDocument document = QJsonDocument::fromJson(line);
    if (!document.isArray()) {
        return;
    }
    QSet<QString> present;
    const QJsonArray windows = document.array();
    for (const QJsonValue& value : windows) {
        const QJsonObject object = value.toObject();
        const QString id = object.value(QStringLiteral("window")).toString();
        const QString service = object.value(QStringLiteral("service")).toString();
        const QString path = object.value(QStringLiteral("path")).toString();
        if (id.isEmpty()) {
            continue;
        }
        present.insert(id);
        std::shared_ptr<Window>& window = m_windows[id];
        if (!window || window->service != service || window->path != path) {
            window = std::make_shared<Window>();
            window->service = service;
            window->path = path;
            window->changes = std::make_unique<MenuChanges>(service, path);
            window->refresh.setSingleShot(true);
            connect(&window->refresh, &QTimer::timeout, this, [this, id] { refresh(id); });
            // Not restarted by the next change: a menu that keeps changing is
            // still read.
            connect(window->changes.get(), &MenuChanges::changed, this, [timer = &window->refresh] {
                if (!timer->isActive()) {
                    timer->start(refreshMs);
                }
            });
            // A highlight a shell that crashed left on.
            m_connection.send("app-menu-active " + id.toLatin1() + " none");
            refresh(id);
        }
        window->active = object.value(QStringLiteral("active")).toBool();
    }
    m_windows.removeIf([&present](auto it) { return !present.contains(it.key()); });
    // A session that started with the setting on and whose shell restarted with
    // it off: its apps still count on the registrar (setEnabled).
    if (!m_windows.isEmpty()) {
        own();
    }
    if (m_popup) {
        const std::shared_ptr<Window> window = m_windows.value(m_popup->window);
        if (!window || window->service != m_popup->service || window->path != m_popup->path) {
            close(true);
        }
    }
    if (m_click) {
        const std::shared_ptr<Window> window = m_windows.value(m_click->window);
        if (!window || window->active) {
            run();
        }
    }
}

void AppMenus::refresh(const QString& id)
{
    const std::shared_ptr<Window> window = m_windows.value(id);
    if (!window) {
        return;
    }
    const int serial = ++window->serial;
    vela::dbus::call(
        QDBusConnection::sessionBus(), call(window->service, window->path, "GetLayout", { 0, 1, QStringList() }), this,
        [this, id, serial, weak = std::weak_ptr(window)](const QDBusPendingCall& finished) {
            const std::shared_ptr<Window> asked = weak.lock();
            if (!asked || asked != m_windows.value(id) || serial != asked->serial) {
                return;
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
            const QVariantList children = root->value(QStringLiteral("children")).toList();
            for (const QVariant& child : children) {
                const QVariantMap entry = child.toMap();
                if (!entry.value(QStringLiteral("separator")).toBool()
                    && !entry.value(QStringLiteral("label")).toString().trimmed().isEmpty()
                    && entry.value(QStringLiteral("id")).toInt() > 0) {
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
        line = "app-menu " + id.toLatin1();
        for (const QVariant& value : std::as_const(window.entries).first(qMin(window.entries.size(), maxEntries))) {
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
    if (parts.size() < 6 || !m_windows.contains(QString::fromLatin1(parts.at(0)))) {
        return;
    }
    close(true);
    const std::shared_ptr<Window> window = m_windows.value(QString::fromLatin1(parts.at(0)));
    m_popup = std::make_unique<Popup>();
    m_popup->window = QString::fromLatin1(parts.at(0));
    m_popup->service = window->service;
    m_popup->path = window->path;
    m_popup->screen = QString::fromUtf8(parts.at(1));
    m_popup->top = parts.at(4).toInt();
    m_popup->bottom = parts.at(5).toInt();
    for (const QByteArray& part : parts.sliced(6)) {
        const QList<QByteArray> entry = part.split(':');
        if (entry.size() == 3) {
            m_popup->bar.append(QVariantMap { { QStringLiteral("id"), entry.at(0).toInt() },
                { QStringLiteral("x"), entry.at(1).toInt() }, { QStringLiteral("width"), entry.at(2).toInt() } });
        }
    }
    show(parts.at(2).toInt(), parts.at(3) == "1");
}

void AppMenus::show(int id, bool keyboard)
{
    const std::shared_ptr<Window> window = m_windows.value(m_popup->window);
    if (id != more) {
        QVariantMap entry;
        for (const QVariant& value : std::as_const(window->entries)) {
            if (value.toMap().value(QStringLiteral("id")).toInt() == id) {
                entry = value.toMap();
            }
        }
        if (!entry.value(QStringLiteral("enabled")).toBool()) {
            close(true);
            return;
        }
        if (!entry.value(QStringLiteral("submenu")).toBool()) {
            // A command right on the bar.
            sendEvent(m_popup->service, m_popup->path, id, QStringLiteral("clicked"));
            close(true);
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
    m_connection.send("app-menu-active " + m_popup->window.toLatin1() + ' ' + QByteArray::number(m_popup->anchor));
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
    m_popup->shown = true;
    Q_EMIT menuReady({ { QStringLiteral("window"), m_popup->window }, { QStringLiteral("service"), m_popup->service },
                         { QStringLiteral("path"), m_popup->path }, { QStringLiteral("id"), m_popup->anchor },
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
        const bool opens = window
            && std::any_of(window->entries.cbegin(), window->entries.cend(), [id](const QVariant& value) {
                   const QVariantMap entry = value.toMap();
                   return entry.value(QStringLiteral("id")).toInt() == id
                       && entry.value(QStringLiteral("enabled")).toBool()
                       && entry.value(QStringLiteral("submenu")).toBool();
               });
        if (!opens) {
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

void AppMenus::close(bool dismiss)
{
    if (!m_popup) {
        return;
    }
    const std::unique_ptr<Popup> popup = std::move(m_popup);
    ++m_serial;
    m_connection.send("app-menu-active " + popup->window.toLatin1() + " none");
    for (const int id : std::as_const(popup->prepared)) {
        sendEvent(popup->service, popup->path, id, QStringLiteral("closed"));
    }
    if (dismiss && popup->shown) {
        Q_EMIT dismissed();
    }
}

void AppMenus::choose(const QVariantMap& menu, int entry)
{
    run(); // an earlier one, still waiting
    m_click = { menu.value(QStringLiteral("window")).toString(), menu.value(QStringLiteral("service")).toString(),
        menu.value(QStringLiteral("path")).toString(), entry };
    const std::shared_ptr<Window> window = m_windows.value(m_click->window);
    if (!window || window->active) {
        run();
    } else {
        m_clickTimeout.start();
    }
}

void AppMenus::run()
{
    m_clickTimeout.stop();
    if (const std::optional<Click> click = std::exchange(m_click, std::nullopt)) {
        sendEvent(click->service, click->path, click->entry, QStringLiteral("clicked"));
    }
}

#include "appmenus.moc"

#include "moc_appmenus.cpp"
