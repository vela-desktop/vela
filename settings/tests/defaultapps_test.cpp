// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Settings > Default apps offers for a type what "Open with" does
// (shell/tests/open_with.cpp): NoDisplay apps too, by the parents' other names.

#include "appmodel.h"
#include "defaultapps.h"
#include "filetypes.h"

#include <QCoreApplication>
#include <QTest>

namespace {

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
        QVERIFY(FileTypes::install(
            QStringLiteral("wine.desktop"), "A helper", "application/x-test-dos;", "NoDisplay=true\n"));
        QVERIFY(FileTypes::install(QStringLiteral("runner.desktop"), "Z runner", "application/x-test-pe;"));
        QVERIFY(FileTypes::install(
            QStringLiteral("twin.desktop"), "Z runner", "application/x-test-pe;", "NoDisplay=true\n"));
        AppModel apps;
        DefaultApps defaults(&apps);
        const QString type = QStringLiteral("application/x-test-pe");
        QVariantMap found = defaults.lookup(QStringLiteral(".tpe"));
        QCOMPARE(found.value(QStringLiteral("mime")).toString(), type);
        // NoDisplay helpers stay after menu apps even when sorted alphabetically earlier.
        QCOMPARE(names(found.value(QStringLiteral("candidates")).toList()), (QStringList { "Z runner", "A helper" }));
        QVERIFY(found.value(QStringLiteral("current")).toMap().isEmpty());

        defaults.setDefaultForType(type, QStringLiteral("wine.desktop"));
        found = defaults.lookup(QStringLiteral(".tpe"));
        QCOMPARE(found.value(QStringLiteral("current")).toMap().value(QStringLiteral("name")).toString(),
            QStringLiteral("A helper"));
        QCOMPARE(names(found.value(QStringLiteral("candidates")).toList()), (QStringList { "A helper", "Z runner" }));
        // Setting a NoDisplay app that shares Name= with a menu app must not duplicate the name.
        defaults.setDefaultForType(type, QStringLiteral("twin.desktop"));
        found = defaults.lookup(QStringLiteral(".tpe"));
        QCOMPARE(names(found.value(QStringLiteral("candidates")).toList()), (QStringList { "Z runner", "A helper" }));
        // The list of apps stays the menu's.
        QCOMPARE(names(defaults.apps({})), QStringList { "Z runner" });
    }
};

int main(int argc, char* argv[])
{
    QTemporaryDir sandbox;
    if (!FileTypes::enter(sandbox)) {
        return 1;
    }
    QCoreApplication app(argc, argv);
    DefaultAppsTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "defaultapps_test.moc"
