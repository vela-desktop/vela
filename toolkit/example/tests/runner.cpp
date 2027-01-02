// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "controls.h"
#include "look.h"
#include "accessibleprobe.h"
#include "quicktest.h"

#include <QAccessible>
#include <QQmlEngine>
#include <QtQml/QQmlExtensionPlugin>

Q_IMPORT_QML_PLUGIN(Vela_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(Vela_JournalPlugin)

class Setup : public QObject {
    Q_OBJECT

public slots:
    void qmlEngineAvailable(QQmlEngine* engine)
    {
        QAccessible::setActive(true);
        vela::controls::Application::start(QStringLiteral("vela-notebook")).attach(*engine);
    }
};

int main(int argc, char** argv)
{
    qmlRegisterType<vela::test::Look>("Vela.Test", 1, 0, "TestLook");
    vela::test::AccessibleProbe::install();
    Setup setup;
    return vela::test::quickTestMain(argc, argv, "notebook", QUICK_TEST_SOURCE_DIR, &setup);
}

#include "runner.moc"
