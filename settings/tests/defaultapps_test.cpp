// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Settings > Default apps offers for a type what "Open with" does
// (shell/tests/open_with.cpp): NoDisplay apps too, by the parents' other names.

#include "appmodel.h"
#include "defaultapps.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

namespace {

bool write(const QString& path, const QByteArray& text)
{
    const QString full = qEnvironmentVariable("XDG_DATA_HOME") + u'/' + path;
    QDir().mkpath(QFileInfo(full).absolutePath());
    QFile file(full);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(text) == text.size();
}

QStringList names(const QVariantList& apps)
{
    QStringList out;
    for (const QVariant& app : apps) {
        out.append(app.toMap().value(QStringLiteral("name")).toString());
    }
    return out;
}

} // namespace

class DefaultAppsTest : public QObject {
    Q_OBJECT

private slots:
    void aNoDisplayAppCanBeTheDefault()
    {
        QVERIFY(write(QStringLiteral("applications/wine.desktop"),
            "[Desktop Entry]\nType=Application\nName=Wine\nExec=true %f\nNoDisplay=true\n"
            "MimeType=application/x-test-dos;\n"));
        QVERIFY(write(QStringLiteral("applications/runner.desktop"),
            "[Desktop Entry]\nType=Application\nName=Runner\nExec=true %f\nMimeType=application/x-test-pe;\n"));
        AppModel apps;
        DefaultApps defaults(&apps);
        const QString type = QStringLiteral("application/x-test-pe");
        QVariantMap found = defaults.lookup(QStringLiteral(".tpe"));
        QCOMPARE(found.value(QStringLiteral("mime")).toString(), type);
        QCOMPARE(names(found.value(QStringLiteral("candidates")).toList()), (QStringList { "Runner", "Wine" }));
        QVERIFY(found.value(QStringLiteral("current")).toMap().isEmpty());

        defaults.setDefaultForType(type, QStringLiteral("wine.desktop"));
        found = defaults.lookup(QStringLiteral(".tpe"));
        QCOMPARE(found.value(QStringLiteral("current")).toMap().value(QStringLiteral("name")).toString(),
            QStringLiteral("Wine"));
        QCOMPARE(names(found.value(QStringLiteral("candidates")).toList()), (QStringList { "Wine", "Runner" }));
        // The list of apps stays the menu's.
        QCOMPARE(names(defaults.apps({})), QStringList { "Runner" });
    }
};

int main(int argc, char* argv[])
{
    QTemporaryDir sandbox;
    if (!sandbox.isValid()) {
        return 1;
    }
    qputenv("XDG_DATA_HOME", QFile::encodeName(sandbox.filePath(QStringLiteral("user"))));
    qputenv("XDG_DATA_DIRS", QFile::encodeName(sandbox.filePath(QStringLiteral("system"))));
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(sandbox.filePath(QStringLiteral("config"))));
    qputenv("XDG_CONFIG_DIRS", QFile::encodeName(sandbox.filePath(QStringLiteral("etc"))));
    qputenv("FLATPAK_SYSTEM_DIR", QFile::encodeName(sandbox.filePath(QStringLiteral("flatpak"))));
    qunsetenv("FLATPAK_USER_DIR");
    qunsetenv("XDG_CURRENT_DESKTOP");
    // Before the first MIME database reads them.
    if (!write(QStringLiteral("mime/packages/vela-test.xml"),
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<mime-info xmlns=\"http://www.freedesktop.org/standards/shared-mime-info\">\n"
            "<mime-type type=\"application/x-test-program\"><alias type=\"application/x-test-dos\"/></mime-type>\n"
            "<mime-type type=\"application/x-test-pe\"><sub-class-of type=\"application/x-test-program\"/>"
            "<glob pattern=\"*.tpe\"/></mime-type>\n</mime-info>\n")) {
        return 1;
    }
    QCoreApplication app(argc, argv);
    DefaultAppsTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "defaultapps_test.moc"
