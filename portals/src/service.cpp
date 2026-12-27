// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "service.h"

#include "alloc/new_handler.h"
#include "filechooser.h"
#include "settings.h"

#include <QCoreApplication>
#include <QDBusError>

int vela::portal::run(int argc, char** argv, const QString& files)
{
    vela::install_new_handler("xdg-desktop-portal-vela-apps");
    QCoreApplication app(argc, argv);
    const auto desktops = qEnvironmentVariable("XDG_CURRENT_DESKTOP").split(u':');
    if (!desktops.contains(QStringLiteral("Vela"), Qt::CaseInsensitive)) {
        qWarning("xdg-desktop-portal-vela-apps: no Vela session");
        return 1;
    }

    auto bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        qCritical("xdg-desktop-portal-vela-apps: the session bus is unavailable");
        return 1;
    }
    QObject desktop;
    vela::portal::FileChooser chooser(&desktop, bus, files);
    vela::portal::Settings settings(&desktop, bus);
    if (!bus.registerObject(
            QStringLiteral("/org/freedesktop/portal/desktop"), &desktop, QDBusConnection::ExportAdaptors)
        || !chooser.registerRequests()
        || !bus.registerService(QStringLiteral("org.freedesktop.impl.portal.desktop.vela.apps"))) {
        qCritical(
            "xdg-desktop-portal-vela-apps: could not register on the session bus (%s)", qPrintable(bus.lastError().name()));
        return 1;
    }
    return app.exec();
}
