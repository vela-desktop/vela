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
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <memory>
#include <optional>

class QDBusServiceWatcher;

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

public Q_SLOTS:
    Q_SCRIPTABLE void RegisterWindow(uint windowId, const QDBusObjectPath& menuObjectPath);
    Q_SCRIPTABLE void UnregisterWindow(uint windowId);
    Q_SCRIPTABLE QString GetMenuForWindow(uint windowId, QDBusObjectPath& menuObjectPath);

Q_SIGNALS:
    Q_SCRIPTABLE void WindowRegistered(uint windowId, const QString& service, const QDBusObjectPath& menuObjectPath);
    Q_SCRIPTABLE void WindowUnregistered(uint windowId);
    // For AppMenus: `pid` is the app's, as the bus says.
    void registered(const AppMenuRegistrar::Registration& registration);
    void unregistered(uint window, const QString& service);

private:
    void remove(uint window, const QString& service);

    // Window numbers are only unique among X11 apps: Wayland ones make them up.
    QHash<std::pair<QString, uint>, Registration> m_registrations;
    QDBusServiceWatcher* m_owners;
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

    // "<window> <output> <id> <from keyboard> <top> <bottom> <id>:<x>:<width>..."
    // from the compositor (vela_app_menu_open): opens an entry's menu.
    void open(const QByteArray& arguments);

    // From QML, about the menu open now. Another entry of the same bar: the
    // pointer is on it, or the arrows went `step` entries on.
    Q_INVOKABLE void select(int id);
    Q_INVOKABLE void step(int direction);
    Q_INVOKABLE void closed();
    // An entry was chosen, `menu` being menuReady's.
    Q_INVOKABLE void choose(const QVariantMap& menu, int entry);

Q_SIGNALS:
    // menu: { window, service, path, id (the entry on the bar it opens under),
    // screen, x, top, bottom, keyboard, bar: [{ id, x, width }] }
    // entries: dbusmenu::parseEntry's.
    void menuReady(const QVariantMap& menu, const QVariantList& entries);
    // The menu shown has nothing more to show: its window is gone.
    void dismissed();

private:
    struct Window;
    struct Popup;
    struct Click {
        QString window;
        QString service;
        QString path;
        int entry = 0;
    };

    void own();
    void apply(const QByteArray& line);
    void refresh(const QString& id);
    void publish(const QString& id, Window& window);
    void show(int id, bool keyboard);
    void load(int serial, int rounds);
    void loaded(int serial, const QVariantMap& root, int rounds);
    void close(bool dismiss);
    void run();
    void sendRegistration(const AppMenuRegistrar::Registration& registration);

    CompositorConnection m_connection;
    AppMenuRegistrar* m_registrar = nullptr; // if it's ours
    QDBusServiceWatcher* m_otherRegistrar = nullptr;
    QHash<QString, std::shared_ptr<Window>> m_windows; // by toplevel identifier
    std::unique_ptr<Popup> m_popup;
    int m_serial = 0; // of the last menu asked for: older answers don't count
    std::optional<Click> m_click; // waiting for its window to have the keyboard
    QTimer m_clickTimeout;
};
