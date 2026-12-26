// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// "Open with" (AppModel::appsForFile): the apps offered for a file, NoDisplay
// ones included, by every name of its type and of the types it descends from,
// and opening the file with one. The file types are filetypes.h's.
//
//   ctest --test-dir build -R shell-open-with

#include "appmodel.h"
#include "filetypes.h"
#include "mimeapps.h"

#include <QCoreApplication>
#include <QTest>

using FileTypes::home;
using FileTypes::install;
using FileTypes::write;

namespace {

QStringList offered(const AppModel& apps, const QString& file)
{
    QStringList out;
    const QVariantList found = apps.appsForFile(file);
    for (const QVariant& app : found) {
        const QVariantMap map = app.toMap();
        out.append(map.value(QStringLiteral("name")).toString()
            + (map.value(QStringLiteral("isDefault")).toBool() ? QStringLiteral("*") : QString()));
    }
    return out;
}

} // namespace

class OpenWithTest : public QObject {
    Q_OBJECT

private slots:
    void init()
    {
        QDir(home(QStringLiteral("applications"))).removeRecursively();
        QFile::remove(MimeApps::userFile());
    }

    void typesOfAFile()
    {
        QCOMPARE(QMimeDatabase().mimeTypeForFile(m_program).name(), QStringLiteral("application/x-test-pe"));
        const QStringList accepted = MimeApps::accepted(QStringLiteral("application/x-test-pe"));
        QVERIFY(accepted.contains(QStringLiteral("application/x-test-pe")));
        QVERIFY(accepted.contains(QStringLiteral("application/x-test-program")));
        QVERIFY(accepted.contains(QStringLiteral("application/x-test-dos"))); // the parent's other name
        QVERIFY(!accepted.contains(QStringLiteral("text/plain")));
        // A link's scheme is no file type: only itself.
        QCOMPARE(MimeApps::accepted(QStringLiteral("x-scheme-handler/test")),
            QStringList { QStringLiteral("x-scheme-handler/test") });
    }

    // Wine alone: offered, though no menu shows it.
    void noDisplayAppIsOfferedOnlyForItsFiles()
    {
        QVERIFY(install("wine.desktop", "Wine", "application/x-test-dos;", "NoDisplay=true\n"));
        QVERIFY(install("editor.desktop", "Editor", "text/plain;"));
        AppModel apps;
        apps.reload();
        QCOMPARE(offered(apps, m_program), QStringList { "Wine" });
        QCOMPARE(offered(apps, m_text), QStringList { "Editor" });
        // Not in Start, its search, its letters or "Other apps", nor a pin.
        QCOMPARE(apps.rowCount(), 1);
        QCOMPARE(apps.letters().size(), 1);
        QCOMPARE(apps.allApps().size(), 1);
        QVERIFY(!apps.find(QStringLiteral("wine.desktop")));
        apps.setQuery(QStringLiteral("wine"));
        QCOMPARE(apps.rowCount(), 0);
    }

    // "Choose another app" keeps the suggested apps that search() finds.
    void searchFindsSuggestedNoDisplayApps()
    {
        QVERIFY(install("wine.desktop", "Wine", "application/x-test-dos;", "NoDisplay=true\n"));
        QVERIFY(install("tricks.desktop", "Winetricks", "text/plain;"));
        QVERIFY(install("cellar.desktop", "Wine cellar", "text/plain;"));
        // Opens no files: nothing suggests it.
        QVERIFY(install("setup.desktop", "Wine setup", "", "NoDisplay=true\n"));
        AppModel apps;
        apps.reload();
        QCOMPARE(
            apps.search(QStringLiteral("wine")), (QStringList { "wine.desktop", "cellar.desktop", "tricks.desktop" }));
    }

    // The dialog chooses the first one: never a hidden helper before an app.
    void appsOfTheMenuComeFirst()
    {
        QVERIFY(install("a.desktop", "A helper", "application/x-test-dos;", "NoDisplay=true\n"));
        QVERIFY(install("z.desktop", "Z runner", "application/x-test-program;"));
        QVERIFY(install("twin.desktop", "Z runner", "application/x-test-pe;", "NoDisplay=true\n"));
        AppModel apps;
        apps.reload();
        QCOMPARE(offered(apps, m_program), (QStringList { "Z runner", "A helper" }));
        QVERIFY(MimeApps::setDefault({ QStringLiteral("application/x-test-pe") }, QStringLiteral("a.desktop")));
        QCOMPARE(offered(apps, m_program), (QStringList { "A helper*", "Z runner" }));
        // A NoDisplay default sharing Name= with a menu app must not produce a duplicate.
        QVERIFY(MimeApps::setDefault({ QStringLiteral("application/x-test-pe") }, QStringLiteral("twin.desktop")));
        QCOMPARE(offered(apps, m_program), (QStringList { "Z runner*", "A helper" }));
    }

    void hiddenOnesStayOut()
    {
        QVERIFY(install("gone.desktop", "Gone", "application/x-test-pe;", "NoDisplay=true\nHidden=true\n"));
        QVERIFY(
            install("other.desktop", "Other desktop", "application/x-test-pe;", "NoDisplay=true\nOnlyShowIn=GNOME;\n"));
        QVERIFY(
            install("missing.desktop", "Missing", "application/x-test-pe;", "NoDisplay=true\nTryExec=vela-no-such\n"));
        AppModel apps;
        apps.reload();
        QCOMPARE(offered(apps, m_program), QStringList());
        QVERIFY(!apps.findOpener(QStringLiteral("gone.desktop")));
    }

    // A default chosen here or in another desktop opens the file.
    void aNoDisplayDefaultOpensTheFile()
    {
        const QString out = home(QStringLiteral("opened"));
        QFile::remove(out);
        QVERIFY(write(home(QStringLiteral("open.sh")), "printf %s \"$1\" > \"" + out.toUtf8() + "\"\n"));
        QVERIFY(install("wine.desktop", "Wine", "application/x-test-dos;",
            "NoDisplay=true\nExec=/bin/sh " + home(QStringLiteral("open.sh")).toUtf8() + " %f\n"));
        AppModel apps;
        apps.reload();
        QVERIFY(MimeApps::setDefault({ QStringLiteral("application/x-test-pe") }, QStringLiteral("wine.desktop")));
        const QString app = defaultAppFor(QStringLiteral("application/x-test-pe"));
        QCOMPARE(app, QStringLiteral("wine.desktop"));
        QVERIFY(apps.launchWithFile(app, QUrl::fromLocalFile(m_program).toString()));
        const auto opened = [&out] {
            QFile file(out);
            return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
        };
        QTRY_COMPARE(opened(), m_program);
    }

    void initTestCase()
    {
        QVERIFY(write(m_program, "program"));
        QVERIFY(write(m_text, "text"));
    }

private:
    const QString m_program = home(QStringLiteral("files/setup.tpe"));
    const QString m_text = home(QStringLiteral("files/notes.txt"));
};

int main(int argc, char* argv[])
{
    QTemporaryDir sandbox;
    if (!FileTypes::enter(sandbox)) {
        return 1;
    }
    QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
    QCoreApplication app(argc, argv);
    OpenWithTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "open_with.moc"
