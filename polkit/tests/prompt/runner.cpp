// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "accessibleprobe.h"
#include "controls.h"
#include "quicktest.h"

#include <QAccessible>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QtQml/QQmlExtensionPlugin>

Q_IMPORT_QML_PLUGIN(Vela_ControlsPlugin)

// Exercise the actual prompt QML. No agent, authentication stack, input
// service, desktop clipboard or network connection is involved.
class Setup : public QObject {
    Q_OBJECT

public slots:
    void qmlEngineAvailable(QQmlEngine* engine)
    {
        QAccessible::setActive(true);
        vela::controls::Application::start(QStringLiteral("prompt-test"), Appearance::Mode::Shell).attach(*engine);
        QQmlComponent component(engine, QUrl::fromLocalFile(QStringLiteral(QUICK_TEST_SOURCE_DIR "/FakeRequest.qml")));
        auto* session = component.create();
        if (!session) {
            qFatal("%s", qPrintable(component.errorString()));
        }
        session->setParent(engine);
        engine->rootContext()->setContextProperty(QStringLiteral("Request"), session);
    }
};

int main(int argc, char** argv)
{
    vela::test::AccessibleProbe::install();
    Setup setup;
    return vela::test::quickTestMain(argc, argv, "prompt", QUICK_TEST_SOURCE_DIR, &setup);
}

#include "runner.moc"
