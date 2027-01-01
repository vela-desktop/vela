// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Tests of what Start's "All apps" asks of AppModel (docs/start-menu.md §5):
// the letter of each app and the alphabet, apps hidden from Start, the line
// that tells two apps of the same name apart, and the "New" labels.
//
//   ctest --test-dir build -R appmodel-start

#include "appmodel.h"
#include "appusage.h"
#include "knownapps.h"

#include <QAbstractItemModelTester>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>

namespace {

QString applications()
{
    return qEnvironmentVariable("XDG_DATA_HOME") + QStringLiteral("/applications");
}

bool install(const QString& id, const QByteArray& name, const QByteArray& extra = {})
{
    QDir().mkpath(applications());
    QFile file(applications() + u'/' + id);
    const QByteArray text = "[Desktop Entry]\nType=Application\nName=" + name + "\n" + extra
        + (extra.contains("Exec=") ? "" : "Exec=true\n");
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(text) == text.size();
}

QStringList column(const AppModel& apps, int role)
{
    QStringList out;
    for (int r = 0; r < apps.rowCount(); ++r) {
        out.append(apps.index(r).data(role).toString());
    }
    return out;
}

QStringList names(const AppModel& apps)
{
    return column(apps, AppModel::NameRole);
}

} // namespace

class AppModelStartTest : public QObject {
    Q_OBJECT

private slots:
    void init() { QDir(applications()).removeRecursively(); }

    void letterOf_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("letter");
        QTest::newRow("latin") << "firefox" << "F";
        QTest::newRow("accent") << "Éclair" << "E";
        QTest::newRow("digit") << "7-Zip" << "#";
        QTest::newRow("punctuation first") << "[Beta] Tool" << "B";
        QTest::newRow("only symbols") << "+++" << "#";
        QTest::newRow("cyrillic") << "жук" << "Ж";
        QTest::newRow("greek") << "άλφα" << "Α";
        QTest::newRow("chinese") << "微信" << "…";
        QTest::newRow("arabic, right to left") << "متصفح" << "…";
        QTest::newRow("hebrew, right to left") << "דפדפן" << "…";
        QTest::newRow("empty") << "" << "#";
        QTest::newRow("spaces") << "  kate" << "K";
    }

    void letterOf()
    {
        QFETCH(QString, name);
        QFETCH(QString, letter);
        QCOMPARE(AppModel::letterOf(name), letter);
    }

    void origin()
    {
        QCOMPARE(
            AppModel::originOf("/var/lib/flatpak/exports/share/applications/org.gimp.GIMP.desktop", {}, false, false),
            QStringLiteral("Flatpak"));
        QCOMPARE(AppModel::originOf("/x.desktop", { "/usr/bin/flatpak", "run", "org.gimp.GIMP" }, false, false),
            QStringLiteral("Flatpak"));
        QCOMPARE(AppModel::originOf("/x.desktop", { "gimp" }, true, false), QStringLiteral("Flatpak"));
        QCOMPARE(AppModel::originOf("/var/lib/snapd/desktop/applications/vlc_vlc.desktop", {}, false, false),
            QStringLiteral("Snap"));
        QCOMPARE(AppModel::originOf("/x.desktop", { "/snap/bin/vlc" }, false, false), QStringLiteral("Snap"));
        QCOMPARE(AppModel::originOf("/x.desktop", { "/opt/Cursor-0.42.AppImage" }, false, false),
            QStringLiteral("AppImage"));
        QCOMPARE(AppModel::originOf("/x.desktop", { "chromium", "--app=https://example.org" }, false, false),
            QStringLiteral("Web app"));
        QCOMPARE(AppModel::originOf("/usr/share/applications/gimp.desktop", { "gimp" }, false, false), QString());
    }

    void orbitDropHints()
    {
        QVERIFY(install("mail.desktop", "Mail", "MimeType=x-scheme-handler/mailto;\n"));
        QVERIFY(install("files.desktop", "Files", "MimeType=inode/directory;\n"));
        QVERIFY(install("writer.desktop", "Writer", "MimeType=text/plain;\n"));
        AppModel apps;
        apps.reload();
        QCOMPARE(apps.relayTarget("mail", true), "attach");
        QCOMPARE(apps.relayTarget("files", true), "copy");
        QCOMPARE(apps.relayTarget("writer", true), "open");
        QCOMPARE(apps.relayTarget("writer", false), "insert");
        QVERIFY(apps.relayTarget("files", false).isEmpty());
        QVERIFY(apps.relayTarget("unknown", true).isEmpty());
    }

    void orbitGroups()
    {
        QVERIFY(install("movie.desktop", "Cinema", "Categories=AudioVideo;Video;\n"));
        QVERIFY(install("editor.desktop", "Editor", "Categories=TextEditor;Utility;\n"));
        QVERIFY(install("hidden.desktop", "Hidden", "Categories=Graphics;\n"));
        QVERIFY(install("private.desktop", "Private", "Categories=Graphics;\nNoDisplay=true\n"));
        QVERIFY(install("other.desktop", "Other", "Categories=MyAudio;\n"));
        for (int i = 0; i < 8; ++i) {
            const auto name = QByteArray("Utility") + QByteArray::number(i);
            QVERIFY(install(name + ".desktop", name, "Categories=Utility;\n"));
        }
        AppModel apps;
        apps.reload();
        apps.setHidden({ QStringLiteral("hidden.desktop") });
        apps.setQuery(QStringLiteral("Movie")); // a Start search cannot filter the ring
        const auto media = apps.orbitApps("media");
        const auto work = apps.orbitApps("work");
        const auto system = apps.orbitApps("system");
        QCOMPARE(media.size(), 1);
        QCOMPARE(media.first().toMap().value("id").toString(), "movie.desktop");
        QVERIFY(!work.isEmpty());
        QCOMPARE(work.first().toMap().value("name").toString(), "Editor");
        QCOMPARE(system.size(), 6);
        QCOMPARE(system.last().toMap().value("id").toString(), "Utility5.desktop");
        QVERIFY(apps.orbitApps("unknown").isEmpty());
    }

    void orbitGroupPrefersDifferentTasks()
    {
        for (int i = 0; i < 7; ++i) {
            const auto name = QByteArray("Editor") + QByteArray::number(i);
            QVERIFY(install(name + ".desktop", name, "Categories=TextEditor;Utility;\n"));
        }
        QVERIFY(install("mail.desktop", "Mail", "Categories=Network;Email;\n"));
        QVERIFY(install("writer.desktop", "Writer", "Categories=Office;WordProcessor;\n"));
        QTemporaryDir state;
        AppUsage usage(state.filePath(QStringLiteral("app-usage")));
        AppModel apps;
        apps.setUsage(&usage);
        apps.reload();
        usage.record(QStringLiteral("Editor6.desktop"));
        const auto work = apps.orbitApps("work");
        QCOMPARE(work.size(), 6);
        QCOMPARE(work.at(0).toMap().value("id").toString(), "Editor6.desktop");
        QCOMPARE(work.at(1).toMap().value("id").toString(), "writer.desktop");
        QCOMPARE(work.at(2).toMap().value("id").toString(), "mail.desktop");
        apps.setHidden({ QStringLiteral("Editor6.desktop") });
        QCOMPARE(apps.orbitApps("work").constFirst().toMap().value("id").toString(), "Editor0.desktop");
    }

    // §5.3: each row's letter, shown on the first of its group; the
    // alphabet lists the letters.
    void lettersAndAlphabet()
    {
        QVERIFY(install("7zip.desktop", "7-Zip"));
        QVERIFY(install("ark.desktop", "Ark"));
        QVERIFY(install("alacritty.desktop", "Alacritty"));
        QVERIFY(install("eclair.desktop", "Éclair"));
        QVERIFY(install("emacs.desktop", "Emacs"));
        QVERIFY(install("kate.desktop", "Kate"));
        AppModel apps;
        apps.reload();
        QAbstractItemModelTester tester(&apps, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QCOMPARE(names(apps), (QStringList { "7-Zip", "Alacritty", "Ark", "Éclair", "Emacs", "Kate" }));
        QCOMPARE(column(apps, AppModel::LetterRole), (QStringList { "#", "A", "A", "E", "E", "K" }));
        QCOMPARE(column(apps, AppModel::FirstOfLetterRole),
            (QStringList { "true", "true", "false", "true", "false", "true" }));
        QVariantList letters = apps.letters();
        QCOMPARE(letters.size(), 4);
        QCOMPARE(letters.at(1).toMap().value("letter").toString(), QStringLiteral("A"));
        QCOMPARE(letters.at(2).toMap().value("letter").toString(), QStringLiteral("E"));
        QCOMPARE(apps.rowForLetter(QStringLiteral("E")), 3);
        QCOMPARE(apps.rowForLetter(QStringLiteral("Z")), -1);
        // While searching there is no alphabet.
        apps.setQuery(QStringLiteral("a"));
        QVERIFY(apps.letters().isEmpty());
        QCOMPARE(apps.rowForLetter(QStringLiteral("A")), -1);
    }

    // §5.3: a letter chosen narrows All apps to its apps, by removing rows
    // (the ones that stay keep their delegates), and keeps the alphabet
    // whole; the search ignores it; it lets go by itself when its last app
    // goes.
    void letterChosen()
    {
        QVERIFY(install("7zip.desktop", "7-Zip"));
        QVERIFY(install("ark.desktop", "Ark"));
        QVERIFY(install("alacritty.desktop", "Alacritty"));
        QVERIFY(install("emacs.desktop", "Emacs"));
        QVERIFY(install("kate.desktop", "Kate"));
        AppModel apps;
        apps.reload();
        QAbstractItemModelTester tester(&apps, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QSignalSpy resets(&apps, &QAbstractItemModel::modelReset);
        QSignalSpy removed(&apps, &QAbstractItemModel::rowsRemoved);
        QSignalSpy chosen(&apps, &AppModel::letterChanged);
        QSignalSpy alphabet(&apps, &AppModel::lettersChanged);

        apps.setLetter(QStringLiteral("A"));
        QCOMPARE(apps.letter(), QStringLiteral("A"));
        QCOMPARE(chosen.count(), 1);
        QCOMPARE(names(apps), (QStringList { "Alacritty", "Ark" }));
        QCOMPARE(column(apps, AppModel::FirstOfLetterRole), (QStringList { "true", "false" }));
        QCOMPARE(removed.count(), 2); // before and after the A's
        QCOMPARE(apps.letters().size(), 4);
        QCOMPARE(alphabet.count(), 0);
        QCOMPARE(apps.rowForLetter(QStringLiteral("A")), 0);

        apps.setLetter(QStringLiteral("K"));
        QCOMPARE(names(apps), (QStringList { "Kate" }));
        // A letter without apps isn't taken.
        apps.setLetter(QStringLiteral("Z"));
        QCOMPARE(apps.letter(), QStringLiteral("K"));
        QCOMPARE(chosen.count(), 2);

        // The search looks through every app, and the letter comes back
        // after it.
        apps.setQuery(QStringLiteral("emacs"));
        QCOMPARE(names(apps), (QStringList { "Emacs" }));
        apps.setQuery({});
        QCOMPARE(names(apps), (QStringList { "Kate" }));

        // Its last app hidden: all apps again.
        apps.setHidden({ QStringLiteral("kate.desktop") });
        QCOMPARE(apps.letter(), QString());
        QCOMPARE(chosen.count(), 3);
        QCOMPARE(names(apps), (QStringList { "7-Zip", "Alacritty", "Ark", "Emacs" }));
        // Or uninstalled.
        apps.setLetter(QStringLiteral("E"));
        QVERIFY(QFile::remove(applications() + QStringLiteral("/emacs.desktop")));
        apps.reload();
        QCOMPARE(apps.letter(), QString());
        QCOMPARE(apps.rowCount(), 3);

        apps.setLetter(QStringLiteral("#"));
        apps.setLetter({});
        QCOMPARE(apps.rowCount(), 3);
        QCOMPARE(resets.count(), 1); // the reload's only

        // Another letter's last app hidden while one is chosen: the rows
        // stay, the alphabet follows.
        apps.setLetter(QStringLiteral("A"));
        alphabet.clear();
        apps.setHidden({ QStringLiteral("kate.desktop"), QStringLiteral("7zip.desktop") });
        QCOMPARE(names(apps), (QStringList { "Alacritty", "Ark" }));
        QVERIFY(alphabet.count() >= 1);
        QCOMPARE(apps.letters().size(), 1);
    }

    // §5.3: each letter is one group, even where the collator sorts a
    // letter apart from the one it is listed under (Swedish: "å" after
    // "z", listed under A).
    void oneGroupPerLetter()
    {
        const QLocale before;
        const auto restore = qScopeGuard([&before] { QLocale::setDefault(before); });
        QLocale::setDefault(QLocale(QLocale::Swedish, QLocale::Sweden));
        QVERIFY(install("alfa.desktop", "Alfa"));
        QVERIFY(install("zulu.desktop", "Zulu"));
        QVERIFY(install("angstrom.desktop", "Ångström"));
        QVERIFY(install("one.desktop", "1Password"));
        AppModel apps;
        apps.reload();
        QCOMPARE(names(apps), (QStringList { "1Password", "Alfa", "Ångström", "Zulu" }));
        QCOMPARE(column(apps, AppModel::FirstOfLetterRole), (QStringList { "true", "true", "false", "true" }));
        QCOMPARE(apps.letters().size(), 3);
    }

    // §5.4: a hidden app leaves All apps and the search, not the catalogue;
    // the letters follow.
    void hidden()
    {
        QVERIFY(install("avahi-discover.desktop", "Avahi Zeroconf Browser"));
        QVERIFY(install("ark.desktop", "Ark"));
        QVERIFY(install("kate.desktop", "Kate"));
        AppModel apps;
        apps.reload();
        QAbstractItemModelTester tester(&apps, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QSignalSpy letters(&apps, &AppModel::lettersChanged);
        QSignalSpy resets(&apps, &QAbstractItemModel::modelReset);
        apps.setHidden({ QStringLiteral("ark.desktop") });
        QCOMPARE(names(apps), (QStringList { "Avahi Zeroconf Browser", "Kate" }));
        QVERIFY(apps.isHidden(QStringLiteral("ark.desktop")));
        QCOMPARE(column(apps, AppModel::FirstOfLetterRole), (QStringList { "true", "true" }));
        QVERIFY(letters.count() >= 1);
        apps.setQuery(QStringLiteral("ark"));
        QCOMPARE(apps.rowCount(), 0); // not found either
        QVERIFY(!apps.entry(QStringLiteral("ark.desktop")).isEmpty()); // still in the catalogue
        apps.setQuery({});
        apps.setHidden({ QStringLiteral("avahi-discover.desktop") });
        QCOMPARE(names(apps), (QStringList { "Ark", "Kate" }));
        QCOMPARE(column(apps, AppModel::FirstOfLetterRole), (QStringList { "true", "true" }));
        apps.setHidden({});
        QCOMPARE(apps.rowCount(), 3);
        QCOMPARE(column(apps, AppModel::FirstOfLetterRole), (QStringList { "true", "false", "true" }));
        QCOMPARE(resets.count(), 0);
    }

    // §5.5: the first of generic name, origin, command, id that tells them
    // apart; nothing for a name nobody else has, or when the other is hidden.
    void secondLines()
    {
        QVERIFY(install("firefox.desktop", "Firefox", "GenericName=Web Browser\nExec=firefox\n"));
        QVERIFY(
            install("firefox-nightly.desktop", "Firefox", "GenericName=Web Browser (Nightly)\nExec=firefox-nightly\n"));
        QVERIFY(install("gimp.desktop", "GIMP", "Exec=gimp\n"));
        QVERIFY(install("org.gimp.GIMP.desktop", "GIMP", "Exec=flatpak run org.gimp.GIMP\n"));
        QVERIFY(install("code.desktop", "Code", "Exec=code\n"));
        QVERIFY(install("code-oss.desktop", "Code", "Exec=code-oss\n"));
        QVERIFY(install("a-same.desktop", "Same", "Exec=same\n"));
        QVERIFY(install("b-same.desktop", "Same", "Exec=same\n"));
        QVERIFY(install("kate.desktop", "Kate"));
        AppModel apps;
        apps.reload();
        QHash<QString, QString> line;
        for (int r = 0; r < apps.rowCount(); ++r) {
            line.insert(apps.index(r).data(AppModel::IdRole).toString(),
                apps.index(r).data(AppModel::SecondLineRole).toString());
        }
        QCOMPARE(line.value("firefox.desktop"), QStringLiteral("Web Browser"));
        QCOMPARE(line.value("firefox-nightly.desktop"), QStringLiteral("Web Browser (Nightly)"));
        QCOMPARE(line.value("org.gimp.GIMP.desktop"), QStringLiteral("Flatpak"));
        QCOMPARE(line.value("gimp.desktop"), QString()); // the system package says nothing
        QCOMPARE(line.value("code.desktop"), QStringLiteral("code"));
        QCOMPARE(line.value("code-oss.desktop"), QStringLiteral("code-oss"));
        QCOMPARE(line.value("a-same.desktop"), QStringLiteral("a-same.desktop"));
        QCOMPARE(line.value("b-same.desktop"), QStringLiteral("b-same.desktop"));
        QCOMPARE(line.value("kate.desktop"), QString());
        QCOMPARE(apps.entry(QStringLiteral("firefox.desktop")).value("secondLine").toString(),
            QStringLiteral("Web Browser"));
        // Its twin hidden: nothing to tell apart.
        QSignalSpy changed(&apps, &QAbstractItemModel::dataChanged);
        apps.setHidden({ QStringLiteral("firefox-nightly.desktop") });
        QVERIFY(changed.count() >= 1);
        QCOMPARE(apps.entry(QStringLiteral("firefox.desktop")).value("secondLine").toString(), QString());
    }

    // §5.6: an app that appears is new until launched or Start has been
    // opened three times; nothing is new the very first time.
    void newApps()
    {
        QTemporaryDir state;
        QVERIFY(install("kate.desktop", "Kate"));
        KnownApps known(state.filePath(QStringLiteral("known-apps")));
        AppModel apps;
        apps.setKnownApps(&known);
        apps.reload();
        QCOMPARE(column(apps, AppModel::NewRole), (QStringList { "false" }));

        QVERIFY(install("gimp.desktop", "GIMP"));
        QVERIFY(install("zed.desktop", "Zed"));
        apps.reload();
        QCOMPARE(names(apps), (QStringList { "GIMP", "Kate", "Zed" }));
        QCOMPARE(column(apps, AppModel::NewRole), (QStringList { "true", "false", "true" }));
        const QVariantList letters = apps.letters();
        QCOMPARE(letters.at(0).toMap().value("isNew").toBool(), true);
        QCOMPARE(letters.at(1).toMap().value("isNew").toBool(), false);

        // Launched: no longer new.
        QSignalSpy changed(&apps, &QAbstractItemModel::dataChanged);
        QVERIFY(apps.launchId(QStringLiteral("zed.desktop")));
        QCOMPARE(column(apps, AppModel::NewRole), (QStringList { "true", "false", "false" }));
        QVERIFY(changed.count() >= 1);
        // Start opened three times.
        apps.startOpened();
        apps.startOpened();
        QCOMPARE(column(apps, AppModel::NewRole), (QStringList { "true", "false", "false" }));
        apps.startOpened();
        QCOMPARE(column(apps, AppModel::NewRole), (QStringList { "false", "false", "false" }));
    }

    // "Choose another app": the strongest match first, no guesses, and apps
    // hidden from Start too.
    void searchFindsAppsByName()
    {
        QVERIFY(install("files.desktop", "Files", "Keywords=folder;\n"));
        QVERIFY(install("fire.desktop", "Firefox", "GenericName=Web Browser\n"));
        QVERIFY(install("camp.desktop", "Campfire"));
        QVERIFY(install("eclair.desktop", "\u00c9clair"));
        AppModel apps;
        apps.reload();
        QCOMPARE(apps.search(QStringLiteral("  ")).size(), 4);
        QCOMPARE(apps.search(QStringLiteral("fire")), (QStringList { "fire.desktop", "camp.desktop" }));
        QCOMPARE(apps.search(QStringLiteral("ECL")), QStringList { "eclair.desktop" });
        QCOMPARE(apps.search(QStringLiteral("browser")), QStringList { "fire.desktop" });
        QCOMPARE(apps.search(QStringLiteral("firefix")), QStringList()); // Start would guess
        QCOMPARE(apps.search(QStringLiteral("zzz")), QStringList());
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
    qputenv("FLATPAK_SYSTEM_DIR", QFile::encodeName(sandbox.filePath(QStringLiteral("flatpak"))));
    qunsetenv("FLATPAK_USER_DIR");
    QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
    QCoreApplication app(argc, argv);
    AppModelStartTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "appmodel_start.moc"
