// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Tests of Start's matching (appsearch.h, docs/start-menu.md §4.1): folding,
// words, the command name behind wrappers, every tier with what must not
// match it, and the time a key takes over a large catalogue.
//
//   ctest --test-dir build -R appsearch      (or build/shell/vela-appsearch-test)

#include "appsearch.h"
#include "desktopexec.h"
#include "undervalgrind.h"

#include <QElapsedTimer>
#include <QRandomGenerator>
#include <QTest>

#include <algorithm>

using namespace AppSearch;

namespace {

struct App {
    QString name;
    QString genericName;
    QString keywords;
    QString comment;
    QString exec;
};

Fields fields(const App& app)
{
    const DesktopExec::Parsed parsed = DesktopExec::split(app.exec);
    return prepare(
        app.name, app.genericName, app.keywords, app.comment, parsed.ok ? commandName(parsed.arguments) : QString());
}

// Sanitizers, Valgrind and unoptimized builds slow the search tens of times
// (43 ms per key under ASan and UBSan in CI): there the time is printed,
// not checked.
bool instrumented()
{
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || !defined(__OPTIMIZE__)
    return true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
    return true;
#else
    return VELA_UNDER_VALGRIND();
#endif
#else
    return VELA_UNDER_VALGRIND();
#endif
}

int tierOf(const App& app, const QString& typed)
{
    return tier(fields(app), Query(typed));
}

} // namespace

class AppSearchTest : public QObject {
    Q_OBJECT

private slots:
    void folding_data()
    {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("folded");
        QTest::newRow("ascii") << "Firefox" << "firefox";
        QTest::newRow("accent") << "Éclair" << "eclair";
        QTest::newRow("upper accent") << "ÉCLAIR" << "eclair";
        QTest::newRow("decomposed") << QString::fromUtf8("Éclair") << "eclair";
        QTest::newRow("italian") << "Attività" << "attivita";
        QTest::newRow("greek") << "Ωμέγα" << "ωμεγα";
        QTest::newRow("cjk") << "画像ビューア" << "画像ヒューア"; // the voicing mark is a combining mark
    }
    void folding()
    {
        QFETCH(QString, text);
        QFETCH(QString, folded);
        QCOMPARE(fold(text), folded);
    }

    void splitting_data()
    {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QStringList>("expected");
        QTest::newRow("spaces") << "Visual Studio Code" << QStringList { "visual", "studio", "code" };
        QTest::newRow("camel case") << "LibreOffice Calc" << QStringList { "libre", "office", "calc" };
        QTest::newRow("punctuation") << "btop++" << QStringList { "btop" };
        QTest::newRow("dash") << "KDE-Connect" << QStringList { "kde", "connect" };
        QTest::newRow("upper run") << "KDE Partition Manager" << QStringList { "kde", "partition", "manager" };
        QTest::newRow("digits") << "Qt6 Designer" << QStringList { "qt6", "designer" };
        QTest::newRow("keywords") << "web;browser;internet;" << QStringList { "web", "browser", "internet" };
        QTest::newRow("accents") << "Éditeur de texte" << QStringList { "editeur", "de", "texte" };
        QTest::newRow("empty") << "" << QStringList {};
    }
    void splitting()
    {
        QFETCH(QString, text);
        QFETCH(QStringList, expected);
        QCOMPARE(words(text), expected);
    }

    void command_data()
    {
        QTest::addColumn<QString>("exec");
        QTest::addColumn<QString>("command");
        QTest::newRow("plain") << "/usr/bin/kate -b %U" << "kate";
        QTest::newRow("no path") << "btop" << "btop";
        QTest::newRow("env") << "env GDK_BACKEND=x11 -u FOO -C /tmp /opt/app/bin/Foo --flag" << "foo";
        QTest::newRow("env only") << "env A=1" << "";
        QTest::newRow("flatpak command") << "/usr/bin/flatpak run --branch=stable --arch=x86_64 --command=gimp-2.10 "
                                            "--file-forwarding org.gimp.GIMP @@u %U @@"
                                         << "gimp-2.10";
        QTest::newRow("flatpak id") << "flatpak run org.mozilla.firefox" << "firefox";
        QTest::newRow("flatpak id case") << "flatpak run --branch=stable org.gimp.GIMP" << "gimp";
        QTest::newRow("flatpak, other verb") << "flatpak update" << "flatpak";
        QTest::newRow("snap run") << "snap run spotify %U" << "spotify";
        QTest::newRow("snap app.command") << "snap run code.url-handler" << "code";
        QTest::newRow("snap bin") << "/snap/bin/code.url-handler --open-url -- %u" << "code";
        QTest::newRow("appimage") << "/home/u/Apps/Cursor-0.42.3-x86_64.AppImage --no-sandbox" << "cursor";
        QTest::newRow("appimage version") << "Obsidian-1.5.3.AppImage" << "obsidian";
        QTest::newRow("appimage arch first") << "app-x86_64-1.0.AppImage" << "app";
        QTest::newRow("appimage plain") << "/opt/Krita.appimage" << "krita";
        QTest::newRow("sh -c") << "sh -c \"env FOO=1 /usr/bin/steam -silent\"" << "steam";
        QTest::newRow("bash -c bash") << "bash -c \"bash -l\"" << "";
    }
    void command()
    {
        QFETCH(QString, exec);
        QFETCH(QString, command);
        const DesktopExec::Parsed parsed = DesktopExec::split(exec);
        QVERIFY(parsed.ok);
        QCOMPARE(commandName(parsed.arguments), command);
    }

    void oneEdit_data()
    {
        QTest::addColumn<QString>("a");
        QTest::addColumn<QString>("b");
        QTest::addColumn<bool>("expected");
        QTest::newRow("equal") << "firefox" << "firefox" << true;
        QTest::newRow("missing") << "firfox" << "firefox" << true;
        QTest::newRow("extra") << "fireefox" << "firefox" << true;
        QTest::newRow("changed") << "firefix" << "firefox" << true;
        QTest::newRow("swapped") << "fierfox" << "firefox" << true;
        QTest::newRow("last added") << "firefo" << "firefox" << true;
        QTest::newRow("first changed") << "xirefox" << "firefox" << true;
        QTest::newRow("two changed") << "fxrefix" << "firefox" << false;
        QTest::newRow("two missing") << "frfox" << "firefox" << false;
        QTest::newRow("swap and change") << "ifrefix" << "firefox" << false;
        QTest::newRow("far swap") << "xifefor" << "firefox" << false;
    }
    void oneEdit()
    {
        QFETCH(QString, a);
        QFETCH(QString, b);
        QFETCH(bool, expected);
        QCOMPARE(withinOneEdit(a, b), expected);
        QCOMPARE(withinOneEdit(b, a), expected);
    }

    void subsequence_data()
    {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("letters");
        QTest::addColumn<bool>("expected");
        QTest::newRow("close letters") << "thunderbird" << "thndr" << true;
        QTest::newRow("word starts") << "gnome system monitor" << "gsm" << true;
        QTest::newRow("jump to a word") << "flatpak explorer" << "flex" << true;
        QTest::newRow("not at a word start") << "thunderbird" << "hndr" << false;
        QTest::newRow("gap too wide") << "flatpak explorer" << "flx" << false;
        QTest::newRow("out of order") << "thunderbird" << "tdnr" << false;
        QTest::newRow("backtracking") << "abxxxxab c" << "abc" << true;
    }
    void subsequence()
    {
        QFETCH(QString, text);
        QFETCH(QString, letters);
        QFETCH(bool, expected);
        QCOMPARE(looseSubsequence(text, letters), expected);
    }

    // Each tier with an example, and next to it what must not reach it.
    void tiers_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("genericName");
        QTest::addColumn<QString>("comment");
        QTest::addColumn<QString>("exec");
        QTest::addColumn<QString>("typed");
        QTest::addColumn<int>("expected");

        QTest::newRow("1 exact") << "Kate" << "" << "" << "kate" << "kate" << int(ExactName);
        QTest::newRow("1 accents") << "Éclair" << "" << "" << "eclair" << "ECLAIR" << int(ExactName);
        QTest::newRow("1 several words") << "Visual Studio Code" << "" << "" << "code" << "visual studio code"
                                         << int(ExactName);
        QTest::newRow("2 prefix") << "Firefox" << "" << "" << "firefox" << "Fir" << int(NamePrefix);
        QTest::newRow("3 word") << "Visual Studio Code" << "" << "" << "code" << "studio" << int(NameWordPrefix);
        QTest::newRow("3 camel case") << "LibreOffice Calc" << "" << "" << "libreoffice --calc" << "office"
                                      << int(NameWordPrefix);
        QTest::newRow("3 several words") << "Visual Studio Code" << "" << "" << "code" << "studio code"
                                         << int(NameWordPrefix);
        QTest::newRow("4 initials") << "Visual Studio Code" << "" << "" << "code" << "vsc" << int(Initials);
        QTest::newRow("4 one letter is not initials")
            << "Visual Studio Code" << "" << "" << "code" << "v" << int(NamePrefix);
        QTest::newRow("5 command") << "System Monitor" << "" << "" << "plasma-systemmonitor" << "plasma"
                                   << int(CommandPrefix);
        QTest::newRow("5 flatpak command")
            << "Image Editor" << "" << "" << "flatpak run org.gimp.GIMP" << "gim" << int(CommandPrefix);
        QTest::newRow("6 substring of name") << "btop++" << "" << "" << "btop" << "top" << int(Substring);
        QTest::newRow("6 substring of command") << "Resources" << "" << "" << "htop-wrapper" << "top" << int(Substring);
        QTest::newRow("6 needs three letters") << "Kate" << "" << "" << "kate" << "at" << int(NoMatch);
        QTest::newRow("7 generic name") << "Firefox" << "Web Browser" << "" << "firefox" << "browser" << int(TagPrefix);
        QTest::newRow("8 typo") << "Firefox" << "" << "" << "firefox" << "firfox" << int(Typo);
        QTest::newRow("8 typo while typing") << "Thunderbird" << "" << "" << "thunderbird" << "thnu" << int(Typo);
        QTest::newRow("8 needs four letters") << "Firefox" << "" << "" << "firefox" << "fxr" << int(NoMatch);
        QTest::newRow("8 not two typos") << "Firefox" << "" << "" << "firefox" << "fxrefix" << int(NoMatch);
        QTest::newRow("9 subsequence") << "Thunderbird" << "" << "" << "thunderbird" << "thndr" << int(Subsequence);
        QTest::newRow("9 not from mid-word") << "Thunderbird" << "" << "" << "thunderbird" << "hndrb" << int(NoMatch);
        QTest::newRow("10 comment") << "LibreOffice Calc" << "" << "Spreadsheet application" << "libreoffice --calc"
                                    << "spreadsheet" << int(CommentPrefix);
        QTest::newRow("10 comment word starts only") << "LibreOffice Calc" << "" << "Spreadsheet application"
                                                     << "libreoffice --calc" << "sheet" << int(NoMatch);
        QTest::newRow("several words, weakest")
            << "Kate" << "Text Editor" << "" << "kate" << "kate editor" << int(TagPrefix);
        QTest::newRow("several words, one missing")
            << "Kate" << "Text Editor" << "" << "kate" << "kate browser" << int(NoMatch);
        // Today's search matched inside the whole Exec= line: "sh" found every
        // app started through a shell or with a path containing it.
        QTest::newRow("no Exec line") << "Steam" << "" << "" << "/usr/bin/steam-runtime --shell %U" << "shell"
                                      << int(NoMatch);
        QTest::newRow("empty query") << "Kate" << "" << "" << "kate" << "  " << int(NoMatch);
    }
    void tiers()
    {
        QFETCH(QString, name);
        QFETCH(QString, genericName);
        QFETCH(QString, comment);
        QFETCH(QString, exec);
        QFETCH(QString, typed);
        QFETCH(int, expected);
        QCOMPARE(tierOf({ name, genericName, QString(), comment, exec }, typed), expected);
    }

    void keywords()
    {
        const App calc { "Calculator", "", "math;arithmetic;", "", "kcalc" };
        QCOMPARE(tierOf(calc, "arith"), int(TagPrefix));
        QCOMPARE(tierOf(calc, "rith"), int(NoMatch));
    }

    // A key over 5,000 apps (docs/start-menu.md §9.1: 4 ms on the
    // development machine). CI only fails far above it, against a
    // regression, not to measure the budget.
    void speed()
    {
        const QList<Fields> catalogue = syntheticCatalogue(5000);
        const QStringList queries { "f", "fi", "fir", "fire", "firfox", "vsc", "thndr", "web browser", "zzzz", "office",
            "ter" };
        QList<qint64> perKey;
        for (int round = 0; round < 5; ++round) {
            for (const QString& typed : queries) {
                QElapsedTimer timer;
                timer.start();
                const Query query(typed);
                int matches = 0;
                for (const Fields& f : catalogue) {
                    matches += tier(f, query) != NoMatch;
                }
                perKey.append(timer.nsecsElapsed());
                QVERIFY(matches >= 0);
            }
        }
        std::sort(perKey.begin(), perKey.end());
        const qint64 p95 = perKey.at(perKey.size() * 95 / 100);
        qInfo("5,000 apps: median %.2f ms, p95 %.2f ms per key", perKey.at(perKey.size() / 2) / 1e6, p95 / 1e6);
        if (instrumented()) {
            QSKIP("an instrumented build: the time is not the search's");
        }
        QVERIFY2(p95 < qint64(40) * 1000 * 1000, "a key takes more than ten times its budget");
    }

    void benchmark()
    {
        const QList<Fields> catalogue = syntheticCatalogue(1000);
        const Query query(QStringLiteral("firfox"));
        int matches = 0;
        QBENCHMARK
        {
            for (const Fields& f : catalogue) {
                matches += tier(f, query) != NoMatch;
            }
        }
        QVERIFY(matches >= 0);
    }

private:
    // Names, generic names and comments made of words found in real
    // catalogues, always the same for the same count.
    static QList<Fields> syntheticCatalogue(int count)
    {
        static const QStringList parts { "Visual", "Studio", "Code", "Libre", "Office", "Calc", "Writer", "Fire", "fox",
            "Thunder", "bird", "System", "Monitor", "Settings", "Image", "Viewer", "Text", "Editor", "Terminal",
            "Konsole", "Dolphin", "Files", "Music", "Player", "Video", "Steam", "Discord", "Spectacle", "Krita",
            "Inkscape", "Blender", "Network", "Manager", "Disk", "Usage", "Partition", "Avahi", "Browser", "Zeroconf",
            "Élan", "Attività", "Gestore", "Archivi", "Calcolatrice", "画像", "ビューア" };
        static const QStringList generic { "Web Browser", "Text Editor", "File Manager", "Image Viewer",
            "Terminal Emulator", "Office Suite", "Media Player", "" };
        QRandomGenerator random(334);
        QList<Fields> catalogue;
        catalogue.reserve(count);
        const auto pick = [&](const QStringList& from) { return from.at(random.bounded(from.size())); };
        for (int i = 0; i < count; ++i) {
            QString name = pick(parts);
            for (int extra = random.bounded(3); extra > 0; --extra) {
                name += (random.bounded(2) ? QStringLiteral(" ") : QString()) + pick(parts);
            }
            const QString comment = pick(parts) + u' ' + pick(parts) + u' ' + pick(parts) + u' ' + pick(parts);
            catalogue.append(prepare(name, pick(generic), pick(parts) + u';' + pick(parts) + u';', comment,
                fold(pick(parts)) + QString::number(i)));
        }
        return catalogue;
    }
};

QTEST_GUILESS_MAIN(AppSearchTest)
#include "appsearch.moc"
