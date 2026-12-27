// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "portalprobe.h"

#include <QCoreApplication>
#include <QTimer>

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    PortalProbe probe;
    probe.setActive(true);
    probe.setActive(true);
    QTimer::singleShot(10000, &app, &QCoreApplication::quit);
    return app.exec();
}
