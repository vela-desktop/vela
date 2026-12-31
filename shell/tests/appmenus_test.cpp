// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The apps' menu bars (src/appmenus.h) on the private bus of dbus-run-session,
// between a fake app with a com.canonical.dbusmenu and a fake compositor: who
// registers, what the title bar is given, and what the app hears of its menus.

#include "appmenus.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusReply>
#include <QDBusVirtualObject>
#include <QGuiApplication>
#include <QLocalServer>
#include <QLocalSocket>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

struct MenuNode {
    int id = 0;
    QVariantMap properties;
    QList<MenuNode> children;
};
Q_DECLARE_METATYPE(MenuNode)

QDBusArgument& operator<<(QDBusArgument& argument, const MenuNode& node)
{
    argument.beginStructure();
    argument << node.id << node.properties;
    argument.beginArray(QMetaType::fromType<QDBusVariant>());
    for (const MenuNode& child : node.children) {
        argument << QDBusVariant(QVariant::fromValue(child));
    }
    argument.endArray();
    argument.endStructure();
    return argument;
}
const QDBusArgument& operator>>(const QDBusArgument& argument, MenuNode&)
{
    return argument;
}

namespace {

const QString registrar = QStringLiteral("com.canonical.AppMenu.Registrar");
const QString registrarPath = QStringLiteral("/com/canonical/AppMenu/Registrar");
const QString menuPath = QStringLiteral("/MenuBar/1");

MenuNode item(int id, const QString& label, const QList<MenuNode>& children = {}, const QVariantMap& more = {})
{
    QVariantMap properties = more;
    properties.insert(QStringLiteral("label"), label);
    if (!children.isEmpty()) {
        properties.insert(QStringLiteral("children-display"), QStringLiteral("submenu"));
    }
    return { id, properties, children };
}

// An app with a menu bar, on a connection of its own.
class FakeApp : public QDBusVirtualObject {
public:
    explicit FakeApp(const QString& name, const QList<MenuNode>& bar)
        : m_name(name)
        , m_connection(QDBusConnection::connectToBus(QDBusConnection::SessionBus, name))
        , root { 0, {}, bar }
    {
        m_connection.registerVirtualObject(menuPath, this);
    }
    ~FakeApp() override
    {
        m_connection.unregisterObject(menuPath);
        QDBusConnection::disconnectFromBus(m_name);
    }

    QString unique() const { return m_connection.baseService(); }
    QDBusMessage registrarCall(const QString& method, const QVariantList& arguments)
    {
        QDBusMessage message = QDBusMessage::createMethodCall(registrar, registrarPath, registrar, method);
        message.setArguments(arguments);
        // Not blocking: the registrar is in this process.
        const QDBusPendingCall call = m_connection.asyncCall(message);
        QDBusPendingCallWatcher watcher(call);
        QSignalSpy finished(&watcher, &QDBusPendingCallWatcher::finished);
        if (!watcher.isFinished()) {
            finished.wait(3000);
        }
        return watcher.reply();
    }
    void changed()
    {
        QDBusMessage signal = QDBusMessage::createSignal(
            menuPath, QStringLiteral("com.canonical.dbusmenu"), QStringLiteral("LayoutUpdated"));
        signal << 2u << 0;
        m_connection.send(signal);
    }

    QString introspect(const QString&) const override { return {}; }
    bool handleMessage(const QDBusMessage& message, const QDBusConnection&) override
    {
        const int id = message.arguments().value(0).toInt();
        if (message.member() == QLatin1String("GetLayout")) {
            ++layouts;
            if (mute) {
                m_connection.send(message.createErrorReply(QDBusError::Failed, QStringLiteral("Not yet")));
                return true;
            }
            MenuNode node = find(root, id);
            if (message.arguments().value(1).toInt() == 1) {
                for (MenuNode& child : node.children) {
                    child.children.clear();
                }
            }
            m_connection.send(message.createReply(QVariantList { 1u, QVariant::fromValue(node) }));
        } else if (message.member() == QLatin1String("AboutToShow")) {
            events.append(QStringLiteral("show %1").arg(id));
            if (fill.contains(id)) {
                find(root, id).children = fill.take(id);
            }
            m_connection.send(message.createReply(true));
        } else if (message.member() == QLatin1String("Event")) {
            events.append(QStringLiteral("%1 %2").arg(message.arguments().value(1).toString()).arg(id));
            m_connection.send(message.createReply());
        } else {
            m_connection.send(message.createErrorReply(QDBusError::UnknownMethod, message.member()));
        }
        return true;
    }

    static MenuNode& find(MenuNode& node, int id)
    {
        static MenuNode none;
        if (node.id == id) {
            return node;
        }
        for (MenuNode& child : node.children) {
            if (MenuNode& found = find(child, id); &found != &none) {
                return found;
            }
        }
        return none;
    }

private:
    QString m_name;
    QDBusConnection m_connection;

public:
    MenuNode root;
    QHash<int, QList<MenuNode>> fill; // what a menu has once it's about to show
    QStringList events;
    int layouts = 0;
    bool mute = false;
};

// The compositor's end of the command socket.
class FakeCompositor {
public:
    explicit FakeCompositor(const QString& path)
    {
        QObject::connect(&m_server, &QLocalServer::newConnection, &m_server, [this] {
            m_socket = m_server.nextPendingConnection();
            QObject::connect(m_socket, &QLocalSocket::readyRead, &m_server, [this] {
                while (m_socket->canReadLine()) {
                    lines.append(m_socket->readLine().chopped(1));
                }
            });
        });
        QLocalServer::removeServer(path);
        m_server.listen(path);
    }
    void send(const QByteArray& line)
    {
        m_socket->write(line + '\n');
        m_socket->flush();
    }
    void window(const FakeApp& app, bool active = true)
    {
        send(QStringLiteral("[{\"window\":\"w1\",\"service\":\"%1\",\"path\":\"%2\",\"active\":%3}]")
                .arg(app.unique(), menuPath, active ? QStringLiteral("true") : QStringLiteral("false"))
                .toUtf8());
    }
    void hangUp() { m_socket->disconnectFromServer(); }
    QByteArray last(const QByteArray& verb) const
    {
        for (auto it = lines.crbegin(); it != lines.crend(); ++it) {
            if (it->startsWith(verb + ' ')) {
                return *it;
            }
        }
        return {};
    }
    QList<QByteArray> lines;

private:
    QLocalServer m_server;
    QLocalSocket* m_socket = nullptr;
};

QList<MenuNode> menuBar()
{
    return {
        item(1, QStringLiteral("_File"),
            {
                item(11, QStringLiteral("_Open…")),
                { 12, { { QStringLiteral("type"), QStringLiteral("separator") } }, {} },
                item(13, QStringLiteral("Recent"), { item(131, QStringLiteral("a.txt")) }),
            }),
        item(2, QStringLiteral("_Edit"), { item(21, QStringLiteral("Copy")) }),
        item(3, QStringLiteral("Off"), { item(31, QStringLiteral("x")) }, { { QStringLiteral("enabled"), false } }),
        item(4, QStringLiteral("Run 100%")),
        item(5, QStringLiteral("Hidden"), {}, { { QStringLiteral("visible"), false } }),
        item(6, QStringLiteral("_Help"), { item(61, QStringLiteral("About")) }),
    };
}

const QByteArray opened = "w1 DP-1 %1 %2 100 132 1:50:40 2:90:40 4:130:50 0:180:26";

QByteArray opening(int id, bool keyboard = false)
{
    return QByteArray(opened).replace("%1", QByteArray::number(id)).replace("%2", keyboard ? "1" : "0");
}

QStringList texts(const QVariant& entries)
{
    QStringList out;
    const QVariantList list = entries.toList();
    for (const QVariant& entry : list) {
        out.append(entry.toMap().value(QStringLiteral("separator")).toBool()
                ? QStringLiteral("|")
                : entry.toMap().value(QStringLiteral("text")).toString());
    }
    return out;
}

} // namespace

class AppMenusTest : public QObject {
    Q_OBJECT

    QTemporaryDir m_directory;
    std::unique_ptr<FakeCompositor> m_compositor;
    std::unique_ptr<AppMenus> m_menus;
    std::unique_ptr<FakeApp> m_app;
    std::unique_ptr<QSignalSpy> m_ready;
    std::unique_ptr<QSignalSpy> m_dismissed;

    QString socket() const { return m_directory.filePath(QStringLiteral("commands.sock")); }
    static bool owned()
    {
        return QDBusConnection::sessionBus().interface()->isServiceRegistered(registrar).value();
    }
    void openWindow()
    {
        QTRY_VERIFY(m_compositor->lines.contains("watch app-menus"));
        m_compositor->window(*m_app);
        QTRY_VERIFY(!m_compositor->last("app-menu").isEmpty());
    }

private slots:
    void initTestCase() { qDBusRegisterMetaType<MenuNode>(); }
    void init()
    {
        m_compositor = std::make_unique<FakeCompositor>(socket());
        m_app = std::make_unique<FakeApp>(QStringLiteral("app"), menuBar());
        m_menus = std::make_unique<AppMenus>(nullptr, socket());
        m_ready = std::make_unique<QSignalSpy>(m_menus.get(), &AppMenus::menuReady);
        m_dismissed = std::make_unique<QSignalSpy>(m_menus.get(), &AppMenus::dismissed);
    }
    void cleanup()
    {
        m_ready.reset();
        m_dismissed.reset();
        m_menus.reset();
        m_app.reset();
        m_compositor.reset();
        QDBusConnection::sessionBus().unregisterService(registrar);
    }

    void theBarGoesToTheCompositor()
    {
        openWindow();
        // A leftover highlight goes first; hidden entries and separators don't.
        QVERIFY(m_compositor->lines.contains("app-menu-active w1 none"));
        QCOMPARE(m_compositor->last("app-menu"),
            QByteArray("app-menu w1 1:e:66:File 2:e:65:Edit 3:d:0:Off 4:e:0:Run%20100%25 6:e:68:Help"));

        // It follows the app; an answer that says the same isn't sent again.
        const qsizetype lines = m_compositor->lines.size();
        const int layouts = m_app->layouts;
        m_app->changed();
        QTRY_VERIFY(m_app->layouts > layouts);
        QTest::qWait(100);
        QCOMPARE(m_compositor->lines.size(), lines);
        m_app->root.children.removeLast();
        // A burst is read once.
        const int before = m_app->layouts;
        for (int i = 0; i < 20; ++i) {
            m_app->changed();
        }
        QTRY_COMPARE(m_compositor->last("app-menu"),
            QByteArray("app-menu w1 1:e:66:File 2:e:65:Edit 3:d:0:Off 4:e:0:Run%20100%25"));
        QTest::qWait(150);
        QCOMPARE(m_app->layouts, before + 1);
    }

    void aSlowAppIsAskedAgain()
    {
        m_app->mute = true;
        QTRY_VERIFY(m_compositor->lines.contains("watch app-menus"));
        m_compositor->window(*m_app);
        QTRY_COMPARE(m_app->layouts, 1);
        QVERIFY(m_compositor->last("app-menu").isEmpty());
        m_app->mute = false;
        QTRY_VERIFY(m_compositor->last("app-menu").startsWith("app-menu w1 1:e:66:File"));
    }

    void aLongBarFitsTheLine()
    {
        m_app->root.children.clear();
        for (int i = 1; i <= 40; ++i) {
            m_app->root.children.append(item(i, QString(200, QChar(0x4e2d))));
        }
        openWindow();
        const QByteArray line = m_compositor->last("app-menu");
        QVERIFY2(line.size() < 4096, QByteArray::number(line.size()).constData());
        QCOMPARE(line.count(' '), 33); // the verb's, and one per entry
        QVERIFY(line.endsWith("…"));
    }

    void aMenuOpensAndRuns()
    {
        openWindow();
        m_app->fill.insert(1,
            { item(14, QStringLiteral("New")),
                item(13, QStringLiteral("Recent"), { item(131, QStringLiteral("a.txt")) }) });
        m_menus->open(opening(1));
        QTRY_COMPARE(m_ready->count(), 1);
        const QVariantMap menu = m_ready->at(0).at(0).toMap();
        const QVariantList entries = m_ready->at(0).at(1).toList();
        QCOMPARE(m_compositor->last("app-menu-active"), QByteArray("app-menu-active w1 1"));
        // What it has now, not before the app heard it was about to show.
        QCOMPARE(texts(entries), (QStringList { QStringLiteral("New"), QStringLiteral("Recent") }));
        QCOMPARE(m_app->events,
            (QStringList { QStringLiteral("opened 1"), QStringLiteral("show 1"), QStringLiteral("show 13") }));
        QCOMPARE(menu.value(QStringLiteral("screen")).toString(), QStringLiteral("DP-1"));
        QCOMPARE(menu.value(QStringLiteral("x")).toInt(), 50);
        QCOMPARE(menu.value(QStringLiteral("top")).toInt(), 100);
        QCOMPARE(menu.value(QStringLiteral("bottom")).toInt(), 132);
        QCOMPARE(menu.value(QStringLiteral("bar")).toList().size(), 4);

        // The keyboard is the popup's until it goes: the app would answer about
        // a window without focus, so it hears of the click once it has it.
        m_compositor->window(*m_app, false);
        QTest::qWait(50);
        m_app->events.clear();
        m_menus->closed();
        m_menus->choose(menu, 14);
        QCOMPARE(m_compositor->last("app-menu-active"), QByteArray("app-menu-active w1 1"));
        QTRY_COMPARE(m_compositor->last("app-menu-active"), QByteArray("app-menu-active w1 none"));
        QTest::qWait(100);
        QVERIFY(!m_app->events.contains(QStringLiteral("clicked 14")));
        m_compositor->window(*m_app, true);
        QTRY_COMPARE(m_app->events.value(m_app->events.size() - 1), QStringLiteral("clicked 14"));
        QVERIFY(m_app->events.contains(QStringLiteral("closed 1")));
        QCOMPARE(m_app->events.count(QStringLiteral("clicked 14")), 1);
        QCOMPARE(m_dismissed->count(), 0);
    }

    void aWindowThatStaysInactiveStillGetsTheClick()
    {
        openWindow();
        m_menus->open(opening(2));
        QTRY_COMPARE(m_ready->count(), 1);
        m_compositor->window(*m_app, false);
        QTest::qWait(50);
        m_menus->closed();
        m_menus->choose(m_ready->at(0).at(0).toMap(), 21);
        QTRY_VERIFY_WITH_TIMEOUT(m_app->events.contains(QStringLiteral("clicked 21")), 3000);
    }

    void alongTheBar()
    {
        openWindow();
        m_menus->open(opening(1));
        QTRY_COMPARE(m_ready->count(), 1);
        m_menus->select(1); // where it is
        m_menus->select(4); // a command: passing over it doesn't run it
        QTest::qWait(100);
        QCOMPARE(m_ready->count(), 1);
        m_menus->select(2);
        QTRY_COMPARE(m_ready->count(), 2);
        QCOMPARE(m_ready->at(1).at(0).toMap().value(QStringLiteral("x")).toInt(), 90);
        QVERIFY(!m_ready->at(1).at(0).toMap().value(QStringLiteral("keyboard")).toBool());
        QVERIFY(m_app->events.contains(QStringLiteral("closed 1")));
        // The arrows skip the command, and go around.
        m_menus->step(1);
        QTRY_COMPARE(m_ready->count(), 3);
        QCOMPARE(m_ready->at(2).at(0).toMap().value(QStringLiteral("id")).toInt(), 0);
        QVERIFY(m_ready->at(2).at(0).toMap().value(QStringLiteral("keyboard")).toBool());
        m_menus->step(1);
        QTRY_COMPARE(m_ready->count(), 4);
        QCOMPARE(m_ready->at(3).at(0).toMap().value(QStringLiteral("id")).toInt(), 1);
        m_menus->step(-1);
        QTRY_COMPARE(m_ready->count(), 5);
        QCOMPARE(m_ready->at(4).at(0).toMap().value(QStringLiteral("id")).toInt(), 0);
        QVERIFY(!m_app->events.contains(QStringLiteral("clicked 4")));
        QCOMPARE(m_dismissed->count(), 0);

        // Fast: only the last one asked for shows.
        m_menus->select(1);
        m_menus->select(2);
        QTRY_COMPARE(m_ready->count(), 6);
        QTest::qWait(100);
        QCOMPARE(m_ready->count(), 6);
        QCOMPARE(m_ready->at(5).at(0).toMap().value(QStringLiteral("id")).toInt(), 2);
    }

    void whatTheBarHasNoRoomFor()
    {
        openWindow();
        m_menus->open(opening(0));
        QTRY_COMPARE(m_ready->count(), 1);
        QCOMPARE(texts(m_ready->at(0).at(1)), (QStringList { QStringLiteral("Off"), QStringLiteral("&Help") }));
        QCOMPARE(m_ready->at(0).at(0).toMap().value(QStringLiteral("x")).toInt(), 180);
        m_menus->closed();
        // Alt and its letter: the same place.
        m_menus->open(opening(6, true));
        QTRY_COMPARE(m_ready->count(), 2);
        QCOMPARE(texts(m_ready->at(1).at(1)), QStringList { QStringLiteral("About") });
        QCOMPARE(m_ready->at(1).at(0).toMap().value(QStringLiteral("x")).toInt(), 180);
        QCOMPARE(m_compositor->last("app-menu-active"), QByteArray("app-menu-active w1 0"));
    }

    void entriesWithoutAMenu()
    {
        openWindow();
        m_menus->open(opening(3));
        m_menus->open(opening(4));
        QTRY_VERIFY(m_app->events.contains(QStringLiteral("clicked 4")));
        QVERIFY(!m_app->events.contains(QStringLiteral("clicked 3")));
        m_menus->open("gone DP-1 1 0 0 32 1:0:40");
        m_menus->open("w1 DP-1");
        QTest::qWait(100);
        QCOMPARE(m_ready->count(), 0);
        QVERIFY(!m_compositor->lines.contains("app-menu-active w1 3"));
    }

    void anEmptyMenuStillOpens()
    {
        m_app->root.children[1].children.clear();
        openWindow();
        m_menus->open(opening(2));
        QTRY_COMPARE(m_ready->count(), 1);
        QCOMPARE(m_ready->at(0).at(1).toList(), QVariantList());
    }

    void theWindowGoesWithItsMenu()
    {
        openWindow();
        m_menus->open(opening(1));
        QTRY_COMPARE(m_ready->count(), 1);
        m_compositor->send("[]");
        QTRY_COMPARE(m_dismissed->count(), 1);
        m_menus->closed(); // late, from the popup
        QCOMPARE(m_dismissed->count(), 1);
    }

    void anAppThatDoesNotAnswerLeavesNothingOpen()
    {
        openWindow();
        m_app->mute = true;
        m_menus->open(opening(1));
        QTRY_COMPARE(m_compositor->last("app-menu-active"), QByteArray("app-menu-active w1 none"));
        QCOMPARE(m_ready->count(), 0);
    }

    void registering()
    {
        m_menus->setEnabled(false);
        QTest::qWait(50);
        QVERIFY(!owned());
        m_menus->setEnabled(true);
        QVERIFY(owned());
        QTRY_VERIFY(m_compositor->lines.contains("watch app-menus"));
        QVERIFY(m_app->registrarCall(
                    QStringLiteral("RegisterWindow"), { 7u, QVariant::fromValue(QDBusObjectPath(menuPath)) })
                .type()
            == QDBusMessage::ReplyMessage);
        const QByteArray line = "app-menu-register 7 " + QByteArray::number(QCoreApplication::applicationPid()) + ' '
            + m_app->unique().toLatin1() + " /MenuBar/1";
        QTRY_COMPARE(m_compositor->last("app-menu-register"), line);
        const QDBusMessage found = m_app->registrarCall(QStringLiteral("GetMenuForWindow"), { 7u });
        QCOMPARE(found.arguments().value(0).toString(), m_app->unique());
        QCOMPARE(found.arguments().value(1).value<QDBusObjectPath>().path(), menuPath);

        // Off: from the next session, or an app that opens another window now
        // would have its menu nowhere.
        m_menus->setEnabled(false);
        QVERIFY(owned());

        // The compositor restarts, the apps don't.
        m_compositor->lines.clear();
        m_compositor->hangUp();
        QTRY_VERIFY_WITH_TIMEOUT(m_compositor->lines.contains("watch app-menus"), 5000);
        QCOMPARE(m_compositor->last("app-menu-register"), line);

        // One app can't take another's away; its own go with it.
        {
            FakeApp other(QStringLiteral("other"), {});
            other.registrarCall(QStringLiteral("UnregisterWindow"), { 7u });
        }
        QTest::qWait(100);
        QVERIFY(m_compositor->last("app-menu-unregister").isEmpty());
        const QByteArray gone = "app-menu-unregister 7 " + m_app->unique().toLatin1();
        m_app.reset();
        QTRY_COMPARE(m_compositor->last("app-menu-unregister"), gone);
    }

    // A shell that restarts with the setting off: the session's apps have no
    // menu bar of their own.
    void aRunningSessionKeepsItsRegistrar()
    {
        m_menus->setEnabled(false);
        openWindow();
        QVERIFY(owned());
    }

    void anotherRegistrar()
    {
        QDBusConnection other = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("desktop"));
        QVERIFY(other.registerService(registrar));
        m_menus->setEnabled(true);
        QCOMPARE(QDBusConnection::sessionBus().interface()->serviceOwner(registrar).value(), other.baseService());
        QVERIFY(other.unregisterService(registrar));
        QTRY_VERIFY(owned());
        other = QDBusConnection(QString());
        QDBusConnection::disconnectFromBus(QStringLiteral("desktop"));
    }
};

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    AppMenusTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "appmenus_test.moc"
