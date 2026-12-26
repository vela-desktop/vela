// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Lets the app of a clicked notification raise its window. The compositor
// keeps background apps from taking the focus (docs/configuration.md, "Window
// activation"), so the click has to be handed on: to a Wayland app as an
// xdg-activation token, to an X11 one, which can't use a token, by naming its
// process to the compositor.

#include "qwayland-xdg-activation-v1.h"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QtWaylandClient/QWaylandClientExtensionTemplate>

#include <functional>

class QWindow;

class NotificationActivation : public QWaylandClientExtensionTemplate<NotificationActivation>,
                               public QtWayland::xdg_activation_v1 {
    Q_OBJECT

public:
    // An app hears of the click at the latest after this long, ready or not.
    static constexpr int timeoutMs = 300;

    NotificationActivation();
    ~NotificationActivation() override;

    void watch(QWindow* window, bool popups);

    // Called from the click itself: `sender` is the app's name on the bus,
    // `clicked` the shell's window. `done` is called once, later, with the
    // token, empty when there is none (NotificationServer::Activator).
    void prepare(const QString& sender, QWindow* clicked, std::function<void(const QString& token)> done);

private:
    bool eventFilter(QObject* window, QEvent* event) override;
    struct Input {
        QHash<int, uint> contacts;
        uint touchSerial = 0;
        bool fromTouch = false;
    };
    QPointer<QObject> m_popups;
    Input m_popupInput;
    Input m_centerInput;
};
