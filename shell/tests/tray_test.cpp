// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The notification area (src/tray.h) on the private bus of dbus-run-session:
// the shell's own StatusNotifierWatcher, and fake items that register with it
// from connections of their own, as apps do. What the taskbar reads from it:
// each icon's key, its state, and the right click's menu.

#include "tray.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMetaType>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusVirtualObject>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QSignalSpy>
#include <QTest>

#include "sniproperties.h"

// A com.canonical.dbusmenu entry: (id, properties, children as variants).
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

const QString watcherService = QStringLiteral("org.kde.StatusNotifierWatcher");
const QString watcherPath = QStringLiteral("/StatusNotifierWatcher");
const QString itemInterface = QStringLiteral("org.kde.StatusNotifierItem");

// An app's StatusNotifierItem: GetAll answers `properties`. Its menu, at
// the Menu path, answers GetLayout with `menu`; without one, it fails.
class FakeItem : public QDBusVirtualObject {
public:
    FakeItem(const QString& name, const QVariantMap& properties, const QList<MenuNode>& menu = {})
        : m_name(name)
        , m_connection(QDBusConnection::connectToBus(QDBusConnection::SessionBus, name))
        , m_properties(properties)
        , m_menu(menu)
    {
        m_connection.registerVirtualObject(QStringLiteral("/StatusNotifierItem"), this);
        m_connection.registerVirtualObject(QStringLiteral("/MenuBar"), this);
    }
    ~FakeItem() override
    {
        m_connection.unregisterObject(QStringLiteral("/StatusNotifierItem"));
        m_connection.unregisterObject(QStringLiteral("/MenuBar"));
        QDBusConnection::disconnectFromBus(m_name);
    }

    // As libappindicator (only the path) or as KDE apps (the bus name).
    void registerWith(const QString& what)
    {
        QDBusMessage call = QDBusMessage::createMethodCall(
            watcherService, watcherPath, watcherService, QStringLiteral("RegisterStatusNotifierItem"));
        call << what;
        m_connection.asyncCall(call);
    }
    QString unique() const { return m_connection.baseService(); }
    void set(const QString& name, const QVariant& value)
    {
        m_properties.insert(name, value);
        m_connection.send(QDBusMessage::createSignal(
                              QStringLiteral("/StatusNotifierItem"), itemInterface, QStringLiteral("NewStatus"))
            << m_properties.value(QStringLiteral("Status")).toString());
    }

    QString introspect(const QString&) const override { return {}; }
    bool handleMessage(const QDBusMessage& message, const QDBusConnection&) override
    {
        if (message.member() == QLatin1String("GetAll")) {
            ++m_getAllCount;
            if (m_holdFirstGetAll && m_getAllCount == 1) {
                m_firstGetAll = message;
                return true;
            }
            m_connection.send(message.createReply(QVariant::fromValue(m_properties)));
            return true;
        }
        if (message.member() == QLatin1String("GetLayout") && !m_menu.isEmpty()) {
            const MenuNode root { 0, {}, m_menu };
            if (m_delayLayout) {
                m_pendingLayout.append(message);
                return true;
            }
            m_connection.send(message.createReply(QVariantList { 1u, QVariant::fromValue(root) }));
            return true;
        }
        if (message.member() == QLatin1String("AboutToShow")) {
            if (m_ignoreAboutToShow) {
                message.setDelayedReply(true);
                return true;
            }
            m_connection.send(message.createReply(false));
            return true;
        }
        if (message.member() == QLatin1String("Activate")) {
            if (m_delayActivateError) {
                m_pendingActivate.append(message);
                return true;
            }
            m_connection.send(message.createErrorReply(QDBusError::UnknownMethod, message.member()));
            return true;
        }
        if (message.member() == QLatin1String("Event")) {
            m_chosen.append(message.arguments().value(0).toInt());
            m_connection.send(message.createReply());
            return true;
        }
        m_connection.send(message.createErrorReply(QDBusError::UnknownMethod, message.member()));
        return true;
    }
    void holdFirstGetAll() { m_holdFirstGetAll = true; }
    int getAllCount() const { return m_getAllCount; }
    void refuseFirstGetAll()
    {
        m_connection.send(m_firstGetAll.createErrorReply(QDBusError::Failed, QStringLiteral("Unavailable")));
    }
    // The menu entries clicked, by id.
    QList<int> chosen() const { return m_chosen; }
    void setIgnoreAboutToShow(bool ignore) { m_ignoreAboutToShow = ignore; }
    void setDelayLayout(bool delay) { m_delayLayout = delay; }
    int pendingLayoutCount() const { return m_pendingLayout.size(); }
    void setDelayActivateError(bool delay) { m_delayActivateError = delay; }
    int pendingActivateCount() const { return m_pendingActivate.size(); }
    void flushActivateErrors()
    {
        const auto queued = std::exchange(m_pendingActivate, {});
        for (const QDBusMessage& message : queued) {
            m_connection.send(message.createErrorReply(QDBusError::UnknownMethod, message.member()));
        }
    }
    void flushLayouts()
    {
        const MenuNode root { 0, {}, m_menu };
        const auto queued = std::exchange(m_pendingLayout, {});
        for (const QDBusMessage& message : queued) {
            m_connection.send(message.createReply(QVariantList { 1u, QVariant::fromValue(root) }));
        }
    }

private:
    QString m_name;
    QDBusConnection m_connection;
    QVariantMap m_properties;
    QList<MenuNode> m_menu;
    QList<int> m_chosen;
    int m_getAllCount = 0;
    bool m_holdFirstGetAll = false;
    QDBusMessage m_firstGetAll;
    bool m_ignoreAboutToShow = false;
    bool m_delayLayout = false;
    QList<QDBusMessage> m_pendingLayout;
    bool m_delayActivateError = false;
    QList<QDBusMessage> m_pendingActivate;
};

QVariantMap properties(const QString& id, const QString& title, const QString& status = QStringLiteral("Active"))
{
    return {
        { QStringLiteral("Id"), id },
        { QStringLiteral("Title"), title },
        { QStringLiteral("Status"), status },
        { QStringLiteral("IconName"), QStringLiteral("dialog-information") },
        { QStringLiteral("Menu"), QVariant::fromValue(QDBusObjectPath(QStringLiteral("/MenuBar"))) },
    };
}

QVariantMap entryFor(const TrayModel& tray, const QString& key)
{
    for (const QVariant& entry : tray.entries()) {
        if (entry.toMap().value(QStringLiteral("key")) == key) {
            return entry.toMap();
        }
    }
    return {};
}

} // namespace

class TrayTest : public QObject {
    Q_OBJECT

    // One for the whole test: the watcher's bus name stays taken.
    TrayModel* m_tray = nullptr;

private slots:
    void initTestCase()
    {
        qDBusRegisterMetaType<Picture>();
        qDBusRegisterMetaType<QList<Picture>>();
        qDBusRegisterMetaType<ToolTip>();
        qDBusRegisterMetaType<MenuNode>();
        m_tray = new TrayModel(this);
        m_tray->start();
    }
    // Each case's fake apps have quit: the list is empty again.
    void cleanup() { QTRY_COMPARE_WITH_TIMEOUT(m_tray->entries().size(), 0, 3000); }

    void keysAndStates()
    {
        TrayModel& tray = *m_tray;
        QSignalSpy entries(&tray, &TrayModel::entriesChanged);

        // Id is the key; without one, the Title, even when the tooltip
        // names it otherwise.
        FakeItem steam(QStringLiteral("steam"), properties(QStringLiteral("steam"), QStringLiteral("Steam")));
        QVariantMap discord = properties(QString(), QStringLiteral("Discord"));
        discord.insert(QStringLiteral("ToolTip"), QVariant::fromValue(ToolTip { QStringLiteral("Discord: 3 unread") }));
        FakeItem untitled(QStringLiteral("untitled"), discord);
        FakeItem quiet(QStringLiteral("quiet"),
            properties(QStringLiteral("updates"), QStringLiteral("Updates"), QStringLiteral("Passive")));
        steam.registerWith(QStringLiteral("/StatusNotifierItem"));
        untitled.registerWith(untitled.unique());
        quiet.registerWith(quiet.unique() + QStringLiteral("/StatusNotifierItem"));
        QTRY_COMPARE_WITH_TIMEOUT(tray.entries().size(), 3, 3000);
        QVERIFY(entries.count() > 0);

        const QVariantMap first = entryFor(tray, QStringLiteral("steam"));
        QCOMPARE(first.value(QStringLiteral("title")).toString(), QStringLiteral("Steam"));
        QVERIFY(!first.value(QStringLiteral("attention")).toBool());
        QVERIFY(!first.value(QStringLiteral("passive")).toBool());
        QCOMPARE(entryFor(tray, QStringLiteral("Discord")).value(QStringLiteral("title")).toString(),
            QStringLiteral("Discord: 3 unread"));
        // A passive icon is listed, for the drawer to leave out.
        const QVariantMap passive = entryFor(tray, QStringLiteral("updates"));
        QVERIFY(passive.value(QStringLiteral("passive")).toBool());
        // The apps register from their own connections, in no set order.
        const int passiveRow = passive.value(QStringLiteral("row")).toInt();
        QCOMPARE(tray.data(tray.index(passiveRow), TrayModel::IconRole).toString(), QString());

        // Its state follows the app.
        steam.set(QStringLiteral("Status"), QStringLiteral("NeedsAttention"));
        QTRY_VERIFY_WITH_TIMEOUT(
            entryFor(tray, QStringLiteral("steam")).value(QStringLiteral("attention")).toBool(), 3000);
        // Each entry's row is the model's.
        for (const QVariant& entry : tray.entries()) {
            const int row = entry.toMap().value(QStringLiteral("row")).toInt();
            QCOMPARE(tray.data(tray.index(row), TrayModel::TitleRole), entry.toMap().value(QStringLiteral("title")));
        }
    }

    void anAppGoingAwayLeavesTheList()
    {
        TrayModel& tray = *m_tray;
        {
            FakeItem item(QStringLiteral("brief"), properties(QStringLiteral("brief"), QStringLiteral("Brief")));
            item.registerWith(QStringLiteral("/StatusNotifierItem"));
            QTRY_COMPARE_WITH_TIMEOUT(tray.entries().size(), 1, 3000);
        }
        QSignalSpy entries(&tray, &TrayModel::entriesChanged);
        QTRY_COMPARE_WITH_TIMEOUT(tray.entries().size(), 0, 3000);
        QVERIFY(entries.count() > 0);
    }

    void aBurstDuringAFailedRefreshStillGetsTheLatestState()
    {
        const auto id = QStringLiteral("burst");
        FakeItem mail(id, properties(id, id));
        mail.holdFirstGetAll();
        mail.registerWith(QStringLiteral("/StatusNotifierItem"));
        QTRY_COMPARE(mail.getAllCount(), 1);
        // All these signals precede the reply on the same connection.
        for (int i = 1; i <= 20; ++i) {
            mail.set(QStringLiteral("Title"), QString::number(i));
        }
        mail.refuseFirstGetAll();
        QTRY_COMPARE(entryFor(*m_tray, id).value(QStringLiteral("title")), QStringLiteral("20"));
        QCOMPARE(mail.getAllCount(), 2);
    }

    void presentationChangesReachOnlyTheirOwnProjection()
    {
        TrayModel& tray = *m_tray;
        QObject owner;
        auto* shown = qobject_cast<TrayProjection*>(tray.createProjection(&owner));
        auto* hidden = qobject_cast<TrayProjection*>(tray.createProjection(&owner));
        QVERIFY(shown && hidden);
        FakeItem mail(QStringLiteral("mail"), properties(QStringLiteral("mail"), QStringLiteral("Inbox")));
        FakeItem chat(QStringLiteral("chat"), properties(QStringLiteral("chat"), QStringLiteral("Chat")));
        mail.registerWith(QStringLiteral("/StatusNotifierItem"));
        QTRY_COMPARE(tray.entries().size(), 1);
        chat.registerWith(QStringLiteral("/StatusNotifierItem"));
        QTRY_COMPARE(tray.entries().size(), 2);
        shown->setEntries({ tray.entryAt(0) });
        hidden->setEntries({ tray.entryAt(1) });
        QSignalSpy layout(&tray, &TrayModel::placementsChanged);
        QSignalSpy shownChanges(shown, &QAbstractItemModel::dataChanged);
        QSignalSpy hiddenChanges(hidden, &QAbstractItemModel::dataChanged);
        QSignalSpy resets(shown, &QAbstractItemModel::modelReset);
        QSignalSpy moves(shown, &QAbstractItemModel::rowsMoved);
        QPersistentModelIndex first(shown->index(0));
        mail.set(QStringLiteral("Title"), QStringLiteral("New mail"));
        QTRY_COMPARE(shownChanges.count(), 1);
        QCOMPARE(first.data(Qt::UserRole).toMap().value(QStringLiteral("title")), QStringLiteral("New mail"));
        QCOMPARE(hiddenChanges.count(), 0);
        QCOMPARE(layout.count(), 0);
        shown->setEntries(tray.entries());
        shown->setEntries({ tray.entryAt(1), tray.entryAt(0) });
        QCOMPARE(moves.count(), 1);
        QCOMPARE(first.row(), 1);
        QCOMPARE(resets.count(), 0);
        QCOMPARE(shownChanges.count(), 1);
        mail.set(QStringLiteral("IconName"), QStringLiteral("dialog-warning"));
        QTRY_COMPARE(shownChanges.count(), 2);
        QCOMPARE(shownChanges.last().at(0).toModelIndex(), shown->index(1));
        QCOMPARE(layout.count(), 0);
        mail.set(QStringLiteral("Status"), QStringLiteral("Passive"));
        QTRY_COMPARE(layout.count(), 1);
        QVERIFY(tray.placements().constFirst().toMap().value(QStringLiteral("passive")).toBool());
    }

    void onlyTheDisplayedPixmapIsRetained()
    {
        auto pictures = [](char value) {
            return QVariant::fromValue(QList<Picture> { { 32, 32, QByteArray(32 * 32 * 4, value) } });
        };
        const QString id = QStringLiteral("pixmap-test");
        auto props = properties(id, id);
        props.remove(QStringLiteral("IconName"));
        props.insert(QStringLiteral("IconPixmap"), pictures('a'));
        auto key = [&] { return entryFor(*m_tray, id).value(QStringLiteral("icon")).toString().section(u'/', -1); };
        QString lastKey;
        {
            FakeItem item(id, props);
            item.registerWith(QStringLiteral("/StatusNotifierItem"));
            QTRY_VERIFY(!m_tray->pixmap(key()).isNull());
            const QString first = key();
            item.set(QStringLiteral("Title"), QStringLiteral("Changed title"));
            QTRY_COMPARE(entryFor(*m_tray, id).value(QStringLiteral("title")), QStringLiteral("Changed title"));
            QCOMPARE(key(), first);
            item.set(QStringLiteral("IconPixmap"), pictures('b'));
            QTRY_VERIFY(key() != first);
            QCOMPARE(m_tray->pixmap(key()).pixel(0, 0), QRgb(0x62626262));
            QVERIFY(m_tray->pixmap(first).isNull());
            const QString second = key();
            item.set(QStringLiteral("IconName"), QStringLiteral("dialog-information"));
            QTRY_VERIFY(m_tray->pixmap(second).isNull());
            item.set(QStringLiteral("IconName"), QString());
            QTRY_VERIFY(!m_tray->pixmap(key()).isNull());
            lastKey = key();
        }
        QTRY_VERIFY(m_tray->pixmap(lastKey).isNull());
    }

    void theRightClickMenu()
    {
        TrayModel& tray = *m_tray;
        QVariantMap noMenu = properties(QStringLiteral("plain"), QStringLiteral("Plain"));
        noMenu.remove(QStringLiteral("Menu"));
        FakeItem plain(QStringLiteral("plain"), noMenu);
        FakeItem broken(QStringLiteral("broken"), properties(QStringLiteral("broken"), QStringLiteral("Broken")));
        plain.registerWith(QStringLiteral("/StatusNotifierItem"));
        QTRY_COMPARE_WITH_TIMEOUT(tray.entries().size(), 1, 3000);
        broken.registerWith(QStringLiteral("/StatusNotifierItem"));
        QTRY_COMPARE_WITH_TIMEOUT(tray.entries().size(), 2, 3000);
        QSignalSpy menus(&tray, &TrayModel::menuReady);

        // No menu of the app's: only a right click asks for one anyway, and
        // gets it at once, empty, for the shell's own entries.
        tray.requestMenu(0, 40);
        QTest::qWait(200);
        QCOMPARE(menus.count(), 0);
        tray.requestMenu(0, 40, true);
        QCOMPARE(menus.count(), 1);
        QCOMPARE(menus.at(0).at(0), entryFor(tray, QStringLiteral("plain")).value(QStringLiteral("item")));
        QCOMPARE(menus.at(0).at(1).toInt(), 40);
        QCOMPARE(menus.at(0).at(2).toList(), QVariantList());

        // A menu that fails to load: the same.
        tray.requestMenu(1, 80);
        QTest::qWait(300);
        QCOMPARE(menus.count(), 1);
        tray.requestMenu(1, 80, true);
        QTRY_COMPARE_WITH_TIMEOUT(menus.count(), 2, 3000);
        QCOMPARE(menus.at(1).at(0), entryFor(tray, QStringLiteral("broken")).value(QStringLiteral("item")));
        QCOMPARE(menus.at(1).at(2).toList(), QVariantList());

        // No such icon: nothing.
        tray.requestMenu(7, 0, true);
        QTest::qWait(100);
        QCOMPARE(menus.count(), 2);
    }

    // The app's own menu, as it sends it, with or without a right click.
    void theAppsMenu()
    {
        TrayModel& tray = *m_tray;
        const QList<MenuNode> menu {
            { 1, { { QStringLiteral("label"), QStringLiteral("_Open") } }, {} },
            { 2, { { QStringLiteral("type"), QStringLiteral("separator") } }, {} },
            { 3, { { QStringLiteral("label"), QStringLiteral("Hidden") }, { QStringLiteral("visible"), false } }, {} },
            { 4, { { QStringLiteral("label"), QStringLiteral("Status") } },
                { { 5,
                    { { QStringLiteral("label"), QStringLiteral("Away") },
                        { QStringLiteral("toggle-type"), QStringLiteral("radio") },
                        { QStringLiteral("toggle-state"), 1 } },
                    {} } } },
        };
        FakeItem app(QStringLiteral("menu-app"), properties(QStringLiteral("menu-app"), QStringLiteral("App")), menu);
        app.registerWith(QStringLiteral("/StatusNotifierItem"));
        QTRY_COMPARE_WITH_TIMEOUT(tray.entries().size(), 1, 3000);
        QSignalSpy menus(&tray, &TrayModel::menuReady);
        for (const bool always : { false, true }) {
            menus.clear();
            tray.requestMenu(0, 10, always);
            QTRY_COMPARE_WITH_TIMEOUT(menus.count(), 1, 3000);
            const QVariantList entries = menus.at(0).at(2).toList();
            QCOMPARE(entries.size(), 3); // the hidden one left out
            QCOMPARE(entries.at(0).toMap().value(QStringLiteral("label")).toString(), QStringLiteral("Open"));
            QVERIFY(entries.at(1).toMap().value(QStringLiteral("separator")).toBool());
            const QVariantList status = entries.at(2).toMap().value(QStringLiteral("children")).toList();
            QCOMPARE(status.size(), 1);
            QVERIFY(status.at(0).toMap().value(QStringLiteral("radio")).toBool());
            QVERIFY(status.at(0).toMap().value(QStringLiteral("checked")).toBool());
        }
    }

    // An app that never says it's ready doesn't hold the shell, and its menu
    // still comes.
    void aStuckAppDoesNotHoldTheMenu()
    {
        TrayModel& tray = *m_tray;
        const QList<MenuNode> menu { { 1, { { QStringLiteral("label"), QStringLiteral("Open") } }, {} } };
        FakeItem app(QStringLiteral("stuck"), properties(QStringLiteral("stuck"), QStringLiteral("Stuck")), menu);
        app.setIgnoreAboutToShow(true);
        app.registerWith(QStringLiteral("/StatusNotifierItem"));
        QTRY_COMPARE_WITH_TIMEOUT(tray.entries().size(), 1, 3000);
        QSignalSpy menus(&tray, &TrayModel::menuReady);
        QElapsedTimer waited;
        waited.start();
        tray.requestMenu(0, 10);
        QVERIFY2(waited.elapsed() < 100, "the shell waited for the app"); // it would for 200
        QTRY_COMPARE_WITH_TIMEOUT(menus.count(), 1, 3000);
        QCOMPARE(menus.at(0).at(2).toList().size(), 1);
    }

    // With another registry in charge (Plasma's), the icons already there.
    void theIconsOfAnotherRegistry()
    {
        FakeItem app(QStringLiteral("early"), properties(QStringLiteral("early"), QStringLiteral("Early")));
        app.registerWith(QStringLiteral("/StatusNotifierItem"));
        QTRY_COMPARE_WITH_TIMEOUT(m_tray->entries().size(), 1, 3000);
        TrayModel guest; // the name is taken: it reads m_tray's list
        guest.start();
        QTRY_COMPARE_WITH_TIMEOUT(guest.entries().size(), 1, 3000);
        QVERIFY(!entryFor(guest, QStringLiteral("early")).isEmpty());
    }

    // An app that quits while its menu is open leaves its row to the next
    // icon: the entry clicked in the old menu isn't that app's.
    void aMenuNeverActsOnAnotherApp()
    {
        TrayModel& tray = *m_tray;
        const QList<MenuNode> menu { { 7, { { QStringLiteral("label"), QStringLiteral("Quit") } }, {} } };
        const auto id = [&](const QString& key) { return entryFor(tray, key).value(QStringLiteral("item")).toInt(); };
        const QString firstName = QStringLiteral("first");
        const QString secondName = QStringLiteral("second");
        auto first = std::make_unique<FakeItem>(firstName, properties(firstName, firstName), menu);
        FakeItem second(secondName, properties(secondName, secondName), menu);
        first->registerWith(QStringLiteral("/StatusNotifierItem"));
        QTRY_COMPARE_WITH_TIMEOUT(tray.entries().size(), 1, 3000);
        second.registerWith(QStringLiteral("/StatusNotifierItem"));
        QTRY_COMPARE_WITH_TIMEOUT(tray.entries().size(), 2, 3000);
        QSignalSpy menus(&tray, &TrayModel::menuReady);
        tray.requestMenu(0, 10);
        QTRY_COMPARE_WITH_TIMEOUT(menus.count(), 1, 3000);
        const int opened = menus.at(0).at(0).toInt();
        QCOMPARE(opened, id(firstName));
        tray.activateMenuEntry(opened, 7);
        QTRY_COMPARE_WITH_TIMEOUT(first->chosen(), QList<int> { 7 }, 3000);

        first.reset();
        QTRY_COMPARE_WITH_TIMEOUT(tray.entries().size(), 1, 3000);
        QCOMPARE(entryFor(tray, secondName).value(QStringLiteral("row")).toInt(), 0);
        tray.activateMenuEntry(opened, 7);
        QTest::qWait(200);
        QCOMPARE(second.chosen(), QList<int>());

        // Back again, it is another icon: the old menu isn't its menu.
        first = std::make_unique<FakeItem>(firstName, properties(firstName, firstName), menu);
        first->registerWith(QStringLiteral("/StatusNotifierItem"));
        QTRY_COMPARE_WITH_TIMEOUT(tray.entries().size(), 2, 3000);
        QVERIFY(id(firstName) != opened);
        tray.activateMenuEntry(opened, 7);
        QTest::qWait(200);
        QCOMPARE(first->chosen(), QList<int>());
        QCOMPARE(second.chosen(), QList<int>());

        // Quitting while its menu loads, no menu opens as another icon's.
        menus.clear();
        const int leaving = entryFor(tray, firstName).value(QStringLiteral("row")).toInt();
        tray.requestMenu(leaving, 10, true);
        first.reset();
        QTRY_COMPARE_WITH_TIMEOUT(tray.entries().size(), 1, 3000);
        QTest::qWait(200);
        for (const QList<QVariant>& ready : std::as_const(menus)) {
            QVERIFY(ready.at(0).toInt() != id(secondName));
        }
        tray.activateMenuEntry(id(secondName), 7);
        QTRY_COMPARE_WITH_TIMEOUT(second.chosen(), QList<int> { 7 }, 3000);
    }

    // Neither an Id nor a Title: the tooltip's title is the key.
    void theTooltipNamesAnUntitledIcon()
    {
        TrayModel& tray = *m_tray;
        QVariantMap bare = properties(QString(), QString());
        bare.insert(QStringLiteral("ToolTip"), QVariant::fromValue(ToolTip { QStringLiteral("Backups") }));
        FakeItem item(QStringLiteral("bare"), bare);
        item.registerWith(QStringLiteral("/StatusNotifierItem"));
        QTRY_COMPARE_WITH_TIMEOUT(tray.entries().size(), 1, 3000);
        QCOMPARE(tray.entries().at(0).toMap().value(QStringLiteral("key")).toString(), QStringLiteral("Backups"));
    }

    // The key is trimmed, as the saved list is; one taken from a title
    // stays while the title counts messages; an Id, once there, wins.
    void keysStayWhatTheChoiceWasSavedBy()
    {
        TrayModel& tray = *m_tray;
        FakeItem padded(QStringLiteral("padded"), properties(QStringLiteral("  steam  "), QStringLiteral("Steam")));
        FakeItem inbox(QStringLiteral("inbox"), properties(QString(), QStringLiteral(" Inbox (3) ")));
        padded.registerWith(QStringLiteral("/StatusNotifierItem"));
        inbox.registerWith(QStringLiteral("/StatusNotifierItem"));
        QTRY_COMPARE_WITH_TIMEOUT(tray.entries().size(), 2, 3000);
        QVERIFY(!entryFor(tray, QStringLiteral("steam")).isEmpty());
        QVERIFY(!entryFor(tray, QStringLiteral("Inbox (3)")).isEmpty());

        inbox.set(QStringLiteral("Title"), QStringLiteral("Inbox (4)"));
        QTRY_COMPARE_WITH_TIMEOUT(entryFor(tray, QStringLiteral("Inbox (3)")).value(QStringLiteral("title")).toString(),
            QStringLiteral("Inbox (4)"), 3000);
        QVERIFY(entryFor(tray, QStringLiteral("Inbox (4)")).isEmpty());

        inbox.set(QStringLiteral("Id"), QStringLiteral("mail"));
        QTRY_VERIFY_WITH_TIMEOUT(!entryFor(tray, QStringLiteral("mail")).isEmpty(), 3000);
    }

    // A slow GetLayout reply for icon A must not replace a newer menu opened for icon B.
    void staleMenuReplyDoesNotReplaceNewerMenu()
    {
        TrayModel& tray = *m_tray;
        const QList<MenuNode> menuA { { 1, { { QStringLiteral("label"), QStringLiteral("From A") } }, {} } };
        const QList<MenuNode> menuB { { 2, { { QStringLiteral("label"), QStringLiteral("From B") } }, {} } };
        FakeItem slow(QStringLiteral("slowA"), properties(QStringLiteral("slowA"), QStringLiteral("Slow A")), menuA);
        FakeItem fast(QStringLiteral("fastB"), properties(QStringLiteral("fastB"), QStringLiteral("Fast B")), menuB);
        slow.setDelayLayout(true);
        slow.registerWith(QStringLiteral("/StatusNotifierItem"));
        fast.registerWith(QStringLiteral("/StatusNotifierItem"));
        QTRY_COMPARE_WITH_TIMEOUT(tray.entries().size(), 2, 3000);

        const QVariantMap a = entryFor(tray, QStringLiteral("slowA"));
        const QVariantMap b = entryFor(tray, QStringLiteral("fastB"));
        QSignalSpy menus(&tray, &TrayModel::menuReady);
        tray.requestMenu(a.value(QStringLiteral("row")).toInt(), 10, true);
        tray.requestMenu(b.value(QStringLiteral("row")).toInt(), 20, true);
        QTRY_COMPARE_WITH_TIMEOUT(menus.count(), 1, 3000);
        QCOMPARE(menus.at(0).at(0).toInt(), b.value(QStringLiteral("item")).toInt());

        // Ensure slow's GetLayout actually arrived before flushing the stale reply.
        QTRY_COMPARE_WITH_TIMEOUT(slow.pendingLayoutCount(), 1, 3000);
        slow.flushLayouts();
        QTest::qWait(150);
        QCOMPARE(menus.count(), 1);
    }

    // A stale Activate error fallback on icon A must not cancel a newer menu request on icon B.
    void staleActivateFallbackDoesNotCancelNewerMenu()
    {
        TrayModel& tray = *m_tray;
        const QList<MenuNode> menuB { { 2, { { QStringLiteral("label"), QStringLiteral("From B") } }, {} } };
        QVariantMap noMenuA = properties(QStringLiteral("actA"), QStringLiteral("Act A"));
        noMenuA.remove(QStringLiteral("Menu"));
        FakeItem appA(QStringLiteral("actA"), noMenuA);
        FakeItem appB(QStringLiteral("menuB"), properties(QStringLiteral("menuB"), QStringLiteral("Menu B")), menuB);
        appA.setDelayActivateError(true);
        appB.setDelayLayout(true);
        appA.registerWith(QStringLiteral("/StatusNotifierItem"));
        appB.registerWith(QStringLiteral("/StatusNotifierItem"));
        QTRY_COMPARE_WITH_TIMEOUT(tray.entries().size(), 2, 3000);

        const QVariantMap a = entryFor(tray, QStringLiteral("actA"));
        const QVariantMap b = entryFor(tray, QStringLiteral("menuB"));
        QSignalSpy menus(&tray, &TrayModel::menuReady);
        tray.activate(a.value(QStringLiteral("row")).toInt(), 10);
        tray.requestMenu(b.value(QStringLiteral("row")).toInt(), 20, true);
        QTRY_COMPARE_WITH_TIMEOUT(appA.pendingActivateCount(), 1, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(appB.pendingLayoutCount(), 1, 3000);

        // Deliver A's late Activate error before B's GetLayout reply arrives.
        appA.flushActivateErrors();
        QTest::qWait(50);
        appB.flushLayouts();
        QTRY_COMPARE_WITH_TIMEOUT(menus.count(), 1, 3000);
        QCOMPARE(menus.at(0).at(0).toInt(), b.value(QStringLiteral("item")).toInt());
    }
};

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    TrayTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tray_test.moc"
