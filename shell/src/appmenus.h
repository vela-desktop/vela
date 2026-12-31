// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// The apps' menu bars in the title bar (docs/renderer.md §9.7). The compositor
// knows which window has which menu and draws its entries; everything on D-Bus
// is here: the registrar that makes apps export their menu bar, what the entries
// are, and the menus they open, which ContextMenu.qml shows.

#include "compositorconnection.h"

#include <QDBusContext>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QVariantList>
#include <QVariantMap>

#include <memory>

class QDBusServiceWatcher;
class QJsonArray;

// com.canonical.AppMenu.Registrar. Qt apps export their menu bar, and hide it
// from their window, if somebody owns this name when they start.
class AppMenuRegistrar : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "com.canonical.AppMenu.Registrar")

public:
    explicit AppMenuRegistrar(QObject* parent = nullptr);
    // False if there's another registrar already, or no bus.
    bool registerService();

    struct Registration {
        uint window = 0;
        uint pid = 0;
        QString service;
        QString path;
    };
    QList<Registration> registrations() const;
    // One a previous shell took, if its app is still there.
    void adopt(const Registration& registration);
    // Those were all.
    void adopted();

public Q_SLOTS:
    Q_SCRIPTABLE void RegisterWindow(uint windowId, const QDBusObjectPath& menuObjectPath);
    Q_SCRIPTABLE void UnregisterWindow(uint windowId);
    Q_SCRIPTABLE QString GetMenuForWindow(uint windowId, QDBusObjectPath& menuObjectPath);

Q_SIGNALS:
    Q_SCRIPTABLE void WindowRegistered(uint windowId, const QString& service, const QDBusObjectPath& menuObjectPath);
    Q_SCRIPTABLE void WindowUnregistered(uint windowId);
    // For AppMenus: `pid` is the app's, as the bus says.
    void registered(uint window, uint pid, const QString& service, const QString& path);
    void unregistered(uint window, const QString& service);

private:
    void remove(uint window, const QString& service);
    void askProcess(const std::pair<QString, uint>& key);

    // Window numbers are only unique among X11 apps: Wayland ones make them up.
    QHash<std::pair<QString, uint>, Registration> m_registrations;
    QDBusServiceWatcher* m_owners;
    bool m_adopted = false;
    QSet<std::pair<QString, uint>> m_left; // unregistered before adopted()
};

class AppMenus : public QObject {
    Q_OBJECT

public:
    // `socketPath`: the compositor's command socket, the session's by default.
    explicit AppMenus(QObject* parent = nullptr, const QString& socketPath = {});
    ~AppMenus() override;

    // The setting. Turning it off counts from the next session: a running app
    // can't take its menu bar back into its window, and one that opens another
    // window without a registrar loses that window's menu.
    void setEnabled(bool on);

    // "<window> <serial> <output> <id> <from keyboard> <top> <bottom> <id>:<x>:<width>..."
    // from the compositor (vela_app_menu_open): opens an entry's menu.
    void open(const QByteArray& arguments);

    // The session is locked: a menu still loading must not open behind it.
    void cancel();

    // From QML, about the menu open now. Another entry of the same bar: the
    // pointer is on it, or the arrows went `step` entries on.
    Q_INVOKABLE void select(int id);
    Q_INVOKABLE void step(int direction);
    Q_INVOKABLE void closed();
    // An entry was chosen, `menu` being menuReady's. After closed(), and only from
    // the menu that was showing: not from one another was about to replace.
    Q_INVOKABLE void choose(const QVariantMap& menu, int entry);

Q_SIGNALS:
    // menu: { serial, id (the entry on the bar it opens under),
    // screen, x, top, bottom, keyboard, bar: [{ id, x, width }] }
    // entries: dbusmenu::parseEntry's.
    void menuReady(const QVariantMap& menu, const QVariantList& entries);
    // The menu shown has nothing more to show: its window is gone.
    void dismissed();

private:
    struct Window;
    struct Popup;
    struct Click {
        int number = 0;
        std::weak_ptr<Window> window; // gone with its menu: the click too
        int entry = 0;
    };

    void own();
    void apply(const QByteArray& line);
    void refresh(const QString& id);
    void publish(const QString& id, Window& window);
    void reconcile(const QJsonArray& registrations);
    static QVariantMap barEntry(const Window& window, int id);
    void show(int id, bool keyboard);
    void load(int serial, int rounds);
    void loaded(int serial, const QVariantMap& root, int rounds);
    void close(bool dismiss);
    void deliver(const std::shared_ptr<Window>& window, int entry);
    void sendRegistration(const AppMenuRegistrar::Registration& registration);

    CompositorConnection m_connection;
    bool m_wanted = false; // the setting, or a session that began with it on
    bool m_subscribed = false; // the first line of this connection hasn't come
    bool m_adopted = false; // the previous shell's registrations
    AppMenuRegistrar* m_registrar = nullptr; // if it's ours
    QDBusServiceWatcher* m_otherRegistrar = nullptr;
    QHash<QString, std::shared_ptr<Window>> m_windows; // by toplevel identifier
    std::unique_ptr<Popup> m_popup;
    int m_serial = 0; // of the last menu asked for: older answers don't count
    int m_closedSerial = 0; // of the last menu that closed showing its own entries
    std::weak_ptr<Window> m_closedWindow;
    QList<Click> m_clicks; // waiting for their window to have the keyboard
    int m_clickNumber = 0;
};
