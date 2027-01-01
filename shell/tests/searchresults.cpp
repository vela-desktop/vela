// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Tests of Start's search results (searchresults.h, docs/start-menu.md
// §4.3): the order of the groups, the apps' rows following AppModel without
// resets, activation, and the catalogue changing while Start is open.
//
//   ctest --test-dir build -R searchresults      (or build/shell/vela-searchresults-test)

#include "appmodel.h"
#include "appusage.h"
#include "knownapps.h"
#include "searchresults.h"

#include <QAbstractItemModelTester>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using Group = SearchResults::Group;
using Row = SearchResults::Row;

namespace {

QString applications()
{
    return qEnvironmentVariable("XDG_DATA_HOME") + QStringLiteral("/applications");
}

bool install(const QString& id, const QByteArray& name)
{
    QDir().mkpath(applications());
    QFile file(applications() + u'/' + id);
    const QByteArray text =
        "[Desktop Entry]\nType=Application\nName=" + name + "\nExec=true\nIcon=" + id.toUtf8() + "\n";
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(text) == text.size();
}

QStringList titles(const SearchResults& results)
{
    QStringList out;
    for (int r = 0; r < results.rowCount(); ++r) {
        out.append(results.data(results.index(r), SearchResults::TitleRole).toString());
    }
    return out;
}

Row row(Group group, const QString& id, int tier)
{
    return { group, id, id, QString(), QString(), tier, QString() };
}

QStringList ids(const QList<Row>& rows)
{
    QStringList out;
    for (const Row& r : rows) {
        out.append(r.id);
    }
    return out;
}

} // namespace

class SearchResultsTest : public QObject {
    Q_OBJECT

private slots:
    void init() { QDir(applications()).removeRecursively(); }

    void groupOrder()
    {
        const QList<Row> apps { row(Group::Apps, "redshift", 8) };
        const QList<Row> windows { row(Group::Windows, "display-window", 6) };
        const QList<Row> settings { row(Group::Settings, "night-light", 1) };
        const QList<Row> calculator { row(Group::Calculator, "=", 0) };

        // An exact Settings page before apps that match only approximately;
        // the windows stay right after the apps.
        QCOMPARE(ids(SearchResults::ordered({ apps, windows, settings })),
            (QStringList { "night-light", "redshift", "display-window" }));
        // On equal tiers, the apps first.
        const QList<Row> exactApp { row(Group::Apps, "kate", 1) };
        QCOMPARE(ids(SearchResults::ordered({ settings, exactApp })), (QStringList { "kate", "night-light" }));
        // A better window doesn't move the apps' block ahead.
        QCOMPARE(ids(SearchResults::ordered(
                     { { row(Group::Settings, "s", 3) }, { row(Group::Apps, "a", 5), row(Group::Windows, "w", 1) } })),
            (QStringList { "s", "a", "w" }));
        // Without apps, the windows place the block.
        QCOMPARE(ids(SearchResults::ordered({ { row(Group::Settings, "s", 3), row(Group::Windows, "w", 1) } })),
            (QStringList { "w", "s" }));
        // The calculator always first.
        QCOMPARE(ids(SearchResults::ordered({ exactApp, calculator })), (QStringList { "=", "kate" }));
        QVERIFY(SearchResults::ordered({}).isEmpty());
    }

    void appsFollowTheQueryWithoutResets()
    {
        QVERIFY(install("files.desktop", "Files"));
        QVERIFY(install("firefox.desktop", "Firefox"));
        QVERIFY(install("firewall.desktop", "Firewall"));
        QVERIFY(install("kate.desktop", "Kate"));
        AppModel apps;
        apps.reload();
        SearchResults results(&apps);
        QAbstractItemModelTester tester(&results, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QSignalSpy resets(&results, &QAbstractItemModel::modelReset);
        QSignalSpy counts(&results, &SearchResults::countChanged);

        QCOMPARE(results.rowCount(), 0); // no text, no results
        results.setQuery(QStringLiteral("f"));
        QCOMPARE(apps.query(), QStringLiteral("f"));
        QCOMPARE(titles(results), (QStringList { "Files", "Firefox", "Firewall" }));
        const QModelIndex first = results.index(0);
        QCOMPARE(first.data(SearchResults::KindRole).toString(), QStringLiteral("app"));
        QCOMPARE(first.data(SearchResults::GroupRole).toString(), QStringLiteral("app"));
        QCOMPARE(first.data(SearchResults::ResultIdRole).toString(), QStringLiteral("files.desktop"));
        QCOMPARE(first.data(SearchResults::IconRole).toString(), QStringLiteral("files.desktop"));
        results.setQuery(QStringLiteral("fir"));
        QCOMPARE(titles(results), (QStringList { "Firefox", "Firewall" }));
        results.setQuery(QStringLiteral("zzz"));
        QCOMPARE(results.rowCount(), 0);
        results.setQuery(QStringLiteral("kat"));
        QCOMPARE(titles(results), (QStringList { "Kate" }));
        results.setQuery(QStringLiteral("   ")); // spaces only: nothing to look for
        QCOMPARE(results.rowCount(), 0);
        QCOMPARE(resets.count(), 0);
        QCOMPARE(counts.count(), 5);
    }

    void activateLaunches()
    {
        QVERIFY(install("kate.desktop", "Kate"));
        AppModel apps;
        apps.reload();
        SearchResults results(&apps);
        results.setQuery(QStringLiteral("kate"));
        QCOMPARE(results.rowCount(), 1);
        QSignalSpy started(&apps, &AppModel::launchStarted);
        QCOMPARE(results.actionAt(0).value("id").toString(), apps.idAt(0));
        QVERIFY(results.activate(0));
        QVERIFY(!results.activate(1));
        QVERIFY(!results.activate(-1));
        QCOMPARE(started.size(), 1);
        QCOMPARE(started.first().first().toString(), "Kate");
    }

    // Launching records the use, which can reorder the results on the way:
    // the app launched is the one that stops being new.
    void activateKeepsTheRowItLaunched()
    {
        QTemporaryDir state;
        QVERIFY(install("kate.desktop", "Kate"));
        KnownApps known(state.filePath(QStringLiteral("known-apps")));
        AppUsage usage(state.filePath(QStringLiteral("app-usage")));
        AppModel apps;
        apps.setKnownApps(&known);
        apps.setUsage(&usage);
        apps.reload(); // the first catalogue: nothing new
        QVERIFY(install("files.desktop", "Files"));
        QVERIFY(install("firefox.desktop", "Firefox"));
        apps.reload();
        QVERIFY(known.isNew(QStringLiteral("files.desktop")));
        QVERIFY(known.isNew(QStringLiteral("firefox.desktop")));
        SearchResults results(&apps);
        results.setQuery(QStringLiteral("fi"));
        QCOMPARE(titles(results), (QStringList { "Files", "Firefox" }));
        QVERIFY(results.activate(1));
        QCOMPARE(titles(results), (QStringList { "Firefox", "Files" })); // used: first now
        QVERIFY(!known.isNew(QStringLiteral("firefox.desktop")));
        QVERIFY(known.isNew(QStringLiteral("files.desktop")));
    }

    // Two apps of the same name: their second line (§5.5) tells them apart
    // among the results too.
    void sameNameAppsToldApart()
    {
        QVERIFY(install("a-same.desktop", "Same"));
        QVERIFY(install("b-same.desktop", "Same"));
        AppModel apps;
        apps.reload();
        SearchResults results(&apps);
        results.setQuery(QStringLiteral("same"));
        QCOMPARE(results.rowCount(), 2);
        QStringList subtitles;
        for (int r = 0; r < results.rowCount(); ++r) {
            subtitles.append(results.data(results.index(r), SearchResults::SubtitleRole).toString());
        }
        subtitles.sort();
        QCOMPARE(subtitles, (QStringList { "a-same.desktop", "b-same.desktop" }));
    }

    // An app installed, renamed or removed while Start shows results.
    void catalogueChangesWhileOpen()
    {
        QVERIFY(install("firefox.desktop", "Firefox"));
        AppModel apps;
        apps.reload();
        SearchResults results(&apps);
        QAbstractItemModelTester tester(&results, QAbstractItemModelTester::FailureReportingMode::QtTest);
        results.setQuery(QStringLiteral("fi"));
        QCOMPARE(titles(results), (QStringList { "Firefox" }));

        QVERIFY(install("files.desktop", "Files"));
        apps.reload();
        QCOMPARE(titles(results), (QStringList { "Files", "Firefox" }));

        QSignalSpy changed(&results, &QAbstractItemModel::dataChanged);
        QVERIFY(install("firefox.desktop", "Firefox Nightly"));
        apps.reload();
        QCOMPARE(titles(results), (QStringList { "Files", "Firefox Nightly" }));
        QCOMPARE(changed.count(), 1);

        QVERIFY(QFile::remove(applications() + QStringLiteral("/files.desktop")));
        apps.reload();
        QCOMPARE(titles(results), (QStringList { "Firefox Nightly" }));
    }

    // Settings pages (§4.4): by title and keywords, with where they are,
    // opened by their page's id; none without Settings.
    void settingsPages()
    {
        QVERIFY(install("redshift.desktop", "Redshift"));
        AppModel apps;
        apps.reload();
        SearchResults results(&apps);
        QAbstractItemModelTester tester(&results, QAbstractItemModelTester::FailureReportingMode::QtTest);
        results.setQuery(QStringLiteral("night light"));
        QCOMPARE(results.rowCount(), 0); // no Settings to open

        QStringList opened;
        results.setSettingsOpener([&opened](const QString& page) {
            opened.append(page);
            return true;
        });
        QCOMPARE(results.rowCount(), 1);
        const QModelIndex night = results.index(0);
        QCOMPARE(night.data(SearchResults::KindRole).toString(), QStringLiteral("setting"));
        QCOMPARE(night.data(SearchResults::TitleRole).toString(), QStringLiteral("Night light"));
        QCOMPARE(night.data(SearchResults::SubtitleRole).toString(), QStringLiteral("System › Display"));
        QCOMPARE(night.data(SearchResults::IconRole).toString(), QStringLiteral("redshift-status-on"));
        QVERIFY(results.activate(0));
        QCOMPARE(opened, (QStringList { "night-light" }));

        // A setting on a page: the page in its place.
        results.setQuery(QStringLiteral("refresh rate"));
        QVERIFY(results.rowCount() >= 1);
        QCOMPARE(results.index(0).data(SearchResults::TitleRole).toString(), QStringLiteral("Refresh rate"));
        QCOMPARE(results.index(0).data(SearchResults::SubtitleRole).toString(), QStringLiteral("System › Display"));

        // By a keyword, after the app whose name matches as well.
        results.setQuery(QStringLiteral("redsh"));
        QCOMPARE(titles(results), (QStringList { "Redshift" }));
        results.setQuery(QStringLiteral("evening"));
        QCOMPARE(titles(results), (QStringList { "Night light" }));

        // Nothing approximate: a typo finds no setting.
        results.setQuery(QStringLiteral("nigth light"));
        QCOMPARE(results.rowCount(), 0);

        // At most five, the strongest first.
        results.setQuery(QStringLiteral("keyboard"));
        QCOMPARE(results.rowCount(), SearchResults::maxSettings);
        QCOMPARE(results.index(0).data(SearchResults::TitleRole).toString(), QStringLiteral("Keyboard"));

        // Never a page that needs something chosen first.
        for (const char* query : { "properties", "apps" }) {
            results.setQuery(QString::fromLatin1(query));
            for (int r = 0; r < results.rowCount(); ++r) {
                QVERIFY(results.index(r).data(SearchResults::TitleRole).toString() != QLatin1String("Properties"));
            }
        }
    }

    void touchPagesFollowTheSeatDuringSearch()
    {
        AppModel apps;
        SearchResults results(&apps);
        QAbstractItemModelTester tester(&results, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QString opened;
        results.setSettingsOpener([&opened](const QString& page) {
            opened = page;
            return true;
        });
        results.setQuery(QStringLiteral("touchscreen"));
        QCOMPARE(results.rowCount(), 0);
        results.setHasTouchscreen(true);
        QVERIFY(titles(results).contains(QStringLiteral("Touch")));
        QCOMPARE(results.index(0).data(SearchResults::TitleRole).toString(), QStringLiteral("Touchscreen"));
        QVERIFY(results.activate(0));
        QCOMPARE(opened, QStringLiteral("touchscreen"));
        results.setQuery(QStringLiteral("tolerance"));
        QCOMPARE(titles(results), (QStringList { "Touch" }));
        QVERIFY(results.activate(0));
        QCOMPARE(opened, QStringLiteral("touch"));
        results.setHasTouchscreen(false);
        QCOMPARE(results.rowCount(), 0);
        results.setQuery(QStringLiteral("touchpad"));
        QVERIFY(titles(results).contains(QStringLiteral("Touchpad")));
    }

    // Open windows (§4.5): by the app's name and a word of the title,
    // after the apps, at most five; activating brings the window forward.
    void windows()
    {
        QVERIFY(install("firefox.desktop", "Firefox"));
        AppModel apps;
        apps.reload();
        SearchResults results(&apps);
        QAbstractItemModelTester tester(&results, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QList<SearchResults::Window> open {
            { "w1", "Release notes — Mozilla Firefox", "Firefox", "firefox", "" },
            { "w2", "~/Projects/vela", "Konsole", "konsole", "Desktop 2" },
            { "w3", "Éclair recipe.odt", "LibreOffice Writer", "writer", "" },
        };
        QStringList activated;
        results.setWindowSource([&open] { return open; },
            [&activated](const QString& id) {
                activated.append(id);
                return true;
            });

        // The app launches, its window comes right after it.
        results.setQuery(QStringLiteral("firefox"));
        QCOMPARE(titles(results), (QStringList { "Firefox", "Release notes — Mozilla Firefox" }));
        QCOMPARE(results.index(1).data(SearchResults::KindRole).toString(), QStringLiteral("window"));
        QCOMPARE(results.index(1).data(SearchResults::SubtitleRole).toString(), QStringLiteral("Firefox"));
        QVERIFY(results.activate(1));
        QCOMPARE(activated, (QStringList { "w1" }));

        // By the app's name and initials; the desktop when not the current.
        results.setQuery(QStringLiteral("kons"));
        QCOMPARE(titles(results), (QStringList { "~/Projects/vela" }));
        QCOMPARE(results.index(0).data(SearchResults::SubtitleRole).toString(), QStringLiteral("Konsole — Desktop 2"));
        results.setQuery(QStringLiteral("low"));
        QCOMPARE(titles(results), (QStringList { "Éclair recipe.odt" }));
        // A title that is the app's name isn't said twice.
        open.append({ "w4", "Settings", "Settings", "settings", "" });
        results.windowsChanged();
        results.setQuery(QStringLiteral("settings"));
        QCOMPARE(titles(results), (QStringList { "Settings" }));
        QCOMPARE(results.index(0).data(SearchResults::SubtitleRole).toString(), QString());
        open.removeLast();
        results.windowsChanged();

        // A word of the title, folded; inside a word from three letters.
        results.setQuery(QStringLiteral("eclair"));
        QCOMPARE(titles(results), (QStringList { "Éclair recipe.odt" }));
        results.setQuery(QStringLiteral("ojects"));
        QCOMPARE(titles(results), (QStringList { "~/Projects/vela" }));
        results.setQuery(QStringLiteral("je"));
        QCOMPARE(results.rowCount(), 0);
        // Every word must match; nothing approximate.
        results.setQuery(QStringLiteral("release mozilla"));
        QCOMPARE(titles(results), (QStringList { "Release notes — Mozilla Firefox" }));
        results.setQuery(QStringLiteral("release konsole"));
        QCOMPARE(results.rowCount(), 0);
        results.setQuery(QStringLiteral("konsoel"));
        QCOMPARE(results.rowCount(), 0);

        // A window renamed or opened while Start shows results; at most five.
        QSignalSpy resets(&results, &QAbstractItemModel::modelReset);
        results.setQuery(QStringLiteral("vela"));
        QCOMPARE(titles(results), (QStringList { "~/Projects/vela" }));
        open[1].title = QStringLiteral("~/Projects/sail");
        results.windowsChanged();
        QCOMPARE(results.rowCount(), 0);
        for (int i = 0; i < 7; ++i) {
            open.append({ QStringLiteral("v%1").arg(i), QStringLiteral("vela %1").arg(i), "Kate", "kate", "" });
        }
        results.windowsChanged();
        QCOMPARE(results.rowCount(), SearchResults::maxWindows);
        // The sixth preview still needs its matching outline, though only
        // five window results are shown in the list.
        QCOMPARE(results.matchingWindows().size(), 7);
        QVERIFY(results.matchingWindows().contains("v5"));
        results.setQuery({});
        QVERIFY(results.matchingWindows().isEmpty());
        QCOMPARE(resets.count(), 0);
    }

    void orbitSessionActions()
    {
        AppModel apps;
        apps.reload();
        SearchResults results(&apps);
        results.setQuery(QStringLiteral("shut"));
        QCOMPARE(results.count(), 0);
        const QVariantMap shutdown { { "title", "Shut down" }, { "id", "powerShutDown" }, { "icon", "power" } };
        results.setSessionActions({ shutdown });
        QCOMPARE(results.count(), 1);
        QCOMPARE(results.actionAt(0).value("kind").toString(), "session");
        QCOMPARE(results.actionAt(0).value("id").toString(), "powerShutDown");
        QVERIFY(!results.activate(0)); // only Start's Power menu can confirm this
        results.setQuery(QStringLiteral("shut dwon"));
        QCOMPARE(results.count(), 0);
        results.setQuery(QStringLiteral("shut down"));
        QCOMPARE(results.count(), 1);
        results.setSessionActions({});
        QCOMPARE(results.count(), 0);
        QVERIFY(results.actionAt(0).isEmpty());
    }

    // The calculator (§4.6): one row, first; Enter copies the result, the
    // menu the expression.
    void calculator()
    {
        QVERIFY(install("calc.desktop", "Calc 2"));
        AppModel apps;
        apps.reload();
        SearchResults results(&apps);
        QAbstractItemModelTester tester(&results, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QStringList copied;
        results.setClipboard([&copied](const QString& text) {
            copied.append(text);
            return true;
        });
        results.setQuery(QStringLiteral("12*7"));
        QCOMPARE(titles(results), (QStringList { "84" }));
        const QModelIndex row = results.index(0);
        QCOMPARE(row.data(SearchResults::KindRole).toString(), QStringLiteral("calculator"));
        QCOMPARE(row.data(SearchResults::SubtitleRole).toString(), QStringLiteral("12*7 ="));
        QVERIFY(results.activate(0));
        QVERIFY(results.copyExpression(0));
        QCOMPARE(copied, (QStringList { "84", "12*7" }));

        // A conversion: the unit shown, the number copied.
        results.setQuery(QStringLiteral("1 GiB in GB"));
        QCOMPARE(titles(results), (QStringList { "1.073741824 GB" }));
        QVERIFY(results.activate(0));
        QCOMPARE(copied.last(), QStringLiteral("1.073741824"));

        // Before apps that match too; nothing while it's unfinished.
        results.setQuery(QStringLiteral("calc 2"));
        QCOMPARE(titles(results), (QStringList { "Calc 2" }));
        results.setQuery(QStringLiteral("2+2"));
        QCOMPARE(titles(results), (QStringList { "4" }));
        results.setQuery(QStringLiteral("2+2*("));
        QCOMPARE(results.rowCount(), 0);
        QVERIFY(!results.copyExpression(0));
        results.setQuery(QStringLiteral("kate"));
        QVERIFY(!results.copyExpression(0));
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
    QCoreApplication app(argc, argv);
    QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates)); // the calculator's numbers
    SearchResultsTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "searchresults.moc"
