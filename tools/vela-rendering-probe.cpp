// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Exercise the real Qt Wayland registry and the environment prepared for
// external applications. No window or Vulkan device is needed for this check.
#include "processenvironment.h"
#include "renderingpolicy.h"

#include <QGuiApplication>

#include <cstdio>

int main(int argc, char **argv)
{
    constexpr auto variable = "QSG_RHI_PREFER_SOFTWARE_RENDERER";
    const bool inherited = qEnvironmentVariableIsSet(variable);
    const auto value = qgetenv(variable);
    vela::rendering::configureApplication();
    QGuiApplication app(argc, argv);
    if (argc != 2 || !app.platformName().startsWith(QLatin1String("wayland"))) {
        return 2;
    }
    const bool cpu = QByteArray(argv[1]) == "lavapipe";
    vela::rendering::selectVulkan();
    const auto external = vela::process::externalProcessEnvironment();
    const auto key = QString::fromLatin1(variable);
    if (qEnvironmentVariableIsSet(variable) != (inherited || cpu)
        || qgetenv(variable) != (inherited || !cpu ? value : QByteArray("1")) || external.contains(key) != inherited
        || external.value(key) != QString::fromLocal8Bit(value)) {
        std::fprintf(stderr, "Unexpected Qt Quick rendering preference or child environment\n");
        return 1;
    }
    return 0;
}
