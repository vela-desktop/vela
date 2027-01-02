// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "accessibleprobe.h"
#include "controls.h"
#include "fixtures.h"
#include "quicktest.h"

#include <QAccessible>
#include <QQmlEngine>
#include <QtQml/QQmlExtensionPlugin>

Q_IMPORT_QML_PLUGIN(Vela_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(Vela_GalleryPlugin)

class Setup : public QObject {
    Q_OBJECT

public slots:
    void qmlEngineAvailable(QQmlEngine* engine)
    {
        QAccessible::setActive(true);
        const auto mode =
            qEnvironmentVariableIsSet("VELA_TEST_SHELL") ? Appearance::Mode::Shell : Appearance::Mode::Apps;
        vela::controls::Application::start(QStringLiteral("vela-gallery"), mode).attach(*engine);
    }
};

int main(int argc, char** argv)
{
    Fixtures::setShellMode(qEnvironmentVariableIsSet("VELA_TEST_SHELL"));
    vela::test::AccessibleProbe::install();
    Setup setup;
    return vela::test::quickTestMain(argc, argv, "gallery", QUICK_TEST_SOURCE_DIR, &setup);
}

#include "runner.moc"
