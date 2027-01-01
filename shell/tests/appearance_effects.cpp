// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Style.animationEffects and Style.animationDuration (docs/visual-coherence.md
// §6.5): read from animation-effects and animation-duration in vela.conf (on,
// at Vela's durations, by default), and followed live when Settings replaces
// the file. And where the accent comes from (accentsource.h): the theme's,
// the wallpaper's or the chosen one, and the tonal palette that follows it.

#include "appearance.h"
#include "appmodel.h"
#include "iconprovider.h"
#include "mica.h"
#include "scheme.h"
#include "wallpapercolor.h"
#include "windowmaterial.h"

#include <QDateTime>
#include <QDir>
#include <QFontDatabase>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <cstdio>
#include <iterator>

namespace {

QString velaConf()
{
    return qEnvironmentVariable("XDG_CONFIG_HOME") + QStringLiteral("/vela/vela.conf");
}

// Like Settings: a new file renamed over the old one.
bool writeConf(const QByteArray& text)
{
    QDir().mkpath(qEnvironmentVariable("XDG_CONFIG_HOME") + QStringLiteral("/vela"));
    QSaveFile file(velaConf());
    return file.open(QIODevice::WriteOnly) && file.write(text) == text.size() && file.commit();
}

bool writeTheme(const QString& name, const QByteArray& text)
{
    const QString themes = qEnvironmentVariable("XDG_CONFIG_HOME") + QStringLiteral("/vela/themes");
    QDir().mkpath(themes);
    QSaveFile file(themes + u'/' + name + QStringLiteral(".conf"));
    return file.open(QIODevice::WriteOnly) && file.write(text) == text.size() && file.commit();
}

// Changing just the palette keeps the PNGs the same size. Flatpak also
// gives files from different deployments the same modification time.
bool writeExportedIcon(const QString& path, const QColor& color)
{
    QImage image(16, 16, QImage::Format_Indexed8);
    image.setColorTable({ color.rgb() });
    image.fill(0);
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && image.save(&file, "PNG") && file.flush()
        && file.setFileTime(QDateTime::fromSecsSinceEpoch(0), QFileDevice::FileModificationTime);
}

// Settings' keys in vela-shell.conf: the chosen accent and where it comes
// from; an empty value removes the key.
void setShell(const QString& accent, const QString& source)
{
    QSettings shell(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
    for (const auto& [key, value] : { std::pair { QStringLiteral("appearance/accent"), accent },
             std::pair { QStringLiteral("appearance/accentSource"), source } }) {
        if (value.isEmpty()) {
            shell.remove(key);
        } else {
            shell.setValue(key, value);
        }
    }
    shell.sync();
}

const QColor chosen(QStringLiteral("#8a2be2"));
const QColor wallpaper(QStringLiteral("#2e7d32"));
const QColor themeAccent(QStringLiteral("#c00000"));

} // namespace

class AppearanceEffectsTest : public QObject {
    Q_OBJECT

private slots:
    void init()
    {
        QFile::remove(velaConf());
        QFile::remove(wallpaperColorCachePath());
        setShell(QString(), QString());
    }

    void lateApplicationIcons_data()
    {
        QTest::addColumn<QString>("existing");
        QTest::addColumn<QString>("data");
        const QString user = qEnvironmentVariable("XDG_DATA_HOME");
        const QString flatpak = user + QStringLiteral("/flatpak/exports/share");
        QTest::newRow("missing theme") << QString() << flatpak;
        QTest::newRow("empty theme") << QStringLiteral("/hicolor") << flatpak;
        QTest::newRow("empty size directory") << QStringLiteral("/hicolor/16x16") << flatpak;
        QTest::newRow("empty apps directory") << QStringLiteral("/hicolor/16x16/apps") << flatpak;
        QTest::newRow("native system package")
            << QStringLiteral("/hicolor/16x16/apps") << qEnvironmentVariable("XDG_DATA_DIRS");
        QTest::newRow("first user icon") << QString() << user;
    }

    void lateApplicationIcons()
    {
        QFETCH(QString, existing);
        QFETCH(QString, data);
        const QStringList previous = QIcon::themeSearchPaths();
        const QString theme = QIcon::themeName();
        const auto restore = qScopeGuard([&] {
            QIcon::setThemeSearchPaths(previous);
            QIcon::setThemeName(theme);
        });
        const QString base = qEnvironmentVariable("XDG_DATA_DIRS") + QStringLiteral("/icons");
        QVERIFY(QDir().mkpath(base + QStringLiteral("/hicolor")));
        QFile index(base + QStringLiteral("/hicolor/index.theme"));
        QVERIFY(index.open(QIODevice::WriteOnly));
        index.write("[Icon Theme]\nName=Hicolor\nDirectories=16x16/apps\n"
                    "[16x16/apps]\nSize=16\nType=Fixed\nContext=Applications\n");
        index.close();
        QIcon::setThemeSearchPaths({ base });
        Appearance style;
        QIcon::setThemeName(QStringLiteral("hicolor"));
        AppModel apps;
        connect(&apps, &AppModel::applicationIconPathsChanged, &style, &Appearance::setApplicationIconPaths);
        const QString name = QStringLiteral("org.example.Player");
        const QString icons = data + QStringLiteral("/icons");
        if (!existing.isEmpty()) {
            QVERIFY(QDir().mkpath(icons + existing));
        }
        apps.reload();
        QVERIFY(!QIcon::hasThemeIcon(name));
        QVERIFY(QDir().mkpath(data + QStringLiteral("/applications")));
        QFile launcher(data + QStringLiteral("/applications/org.example.Player.desktop"));
        QVERIFY(launcher.open(QIODevice::WriteOnly));
        launcher.write("[Desktop Entry]\nType=Application\nName=Player\nIcon=org.example.Player\nExec=true\n");
        launcher.close();
        QTRY_COMPARE(apps.count(), 1);
        QCOMPARE(apps.index(0).data(AppModel::IconRole).toString(), name);
        QVERIFY(!QIcon::hasThemeIcon(name));

        // Even when the icon arrives after the launcher, QML must retry
        // its cached miss and find the PNG through the existing hicolor index.
        const int revision = style.iconRevision();
        const QString folder = icons + QStringLiteral("/hicolor/16x16/apps");
        QVERIFY(QDir().mkpath(folder));
        const QString file = data + QStringLiteral("/icon.png");
        const QString link = folder + u'/' + name + QStringLiteral(".png");
        QVERIFY(writeExportedIcon(file, Qt::green));
        QVERIFY(QFile::link(file, link));
        QTRY_VERIFY(style.iconRevision() > revision);
        const QStringList paths = QIcon::themeSearchPaths();
        QCOMPARE(paths.count(icons), 1);
        QCOMPARE(paths.constFirst(), base);
        IconProvider provider;
        const QImage drawn = provider.requestPixmap(name, nullptr, QSize(16, 16)).toImage();
        QVERIFY(!drawn.isNull());
        QCOMPARE(drawn.pixelColor(8, 8), QColor(Qt::green));

        // A new deployment changes the exported link without changing the
        // launcher, the icon name or any directory in the search path.
        const int installed = style.iconRevision();
        const QString replacement = data + QStringLiteral("/replacement.png");
        QVERIFY(writeExportedIcon(replacement, Qt::blue));
        QCOMPARE(QFileInfo(replacement).size(), QFileInfo(file).size());
        QCOMPARE(QFileInfo(replacement).lastModified(), QFileInfo(file).lastModified());
        const QString next = link + QStringLiteral(".next");
        QVERIFY(QFile::link(replacement, next));
        QCOMPARE(std::rename(QFile::encodeName(next), QFile::encodeName(link)), 0);
        QTRY_VERIFY(style.iconRevision() > installed);
        const QImage updated = provider.requestPixmap(name, nullptr, QSize(16, 16)).toImage();
        QVERIFY(!updated.isNull());
        QCOMPARE(updated.pixelColor(8, 8), QColor(Qt::blue));
        const int beforeRemoval = style.iconRevision();
        QVERIFY(QDir(data).removeRecursively());
        QTRY_VERIFY(style.iconRevision() > beforeRemoval);
        // Native search paths are set independently of installed themes.
        QCOMPARE(QIcon::themeSearchPaths().contains(icons), !data.endsWith(QLatin1String("/exports/share")));
        QVERIFY(!QIcon::hasThemeIcon(name));
    }

    // 1. A theme's accent wins over everything: the wallpaper asked for by
    // the user or the theme, the chosen one. Style.accent stays the user's
    // (Theme.qml puts the theme's over it), the palette starts from the
    // theme's.
    void themeAccentWins()
    {
        QVERIFY(writeTheme(QStringLiteral("painted"), "accent=#c00000\ncolor-source=wallpaper\n"));
        QVERIFY(writeConf("theme=painted\n"));
        saveWallpaperColor(wallpaper);
        setShell(chosen.name(), QStringLiteral("wallpaper"));
        const Appearance appearance;
        QCOMPARE(appearance.accent(), wallpaper);
        const vela::accent::Resolved effective = vela::accent::effectiveAccent(
            appearance.theme(), appearance.light(), vela::accent::Source::Wallpaper, chosen, wallpaper);
        QCOMPARE(effective.color, themeAccent);
        QCOMPARE(effective.origin, vela::accent::Origin::Theme);
        QCOMPARE(appearance.schemeSource(appearance.light()), themeAccent);
        QCOMPARE(appearance.tonal(), appearance.tonalOf(themeAccent, appearance.light()));
        QVERIFY(appearance.tonal() != appearance.tonalOf(wallpaper, appearance.light()));
        // A theme's primary is the palette's source over its accent.
        QVERIFY(writeTheme(QStringLiteral("painted"), "accent=#c00000\nprimary=#1565c0\n"));
        const Appearance withPrimary;
        QCOMPARE(withPrimary.tonal(), withPrimary.tonalOf(QColor(QStringLiteral("#1565c0")), withPrimary.light()));
    }

    // 2. The wallpaper's, when the user asks or leaves it to a theme that
    // asks, and only if the wallpaper has one.
    void wallpaperWhenAsked()
    {
        saveWallpaperColor(wallpaper);
        setShell(chosen.name(), QStringLiteral("wallpaper"));
        QCOMPARE(Appearance().accent(), wallpaper);
        QCOMPARE(Appearance().tonal(), Appearance().tonalOf(wallpaper, Appearance().light()));

        QVERIFY(writeTheme(QStringLiteral("tonal"), "color-source=wallpaper\n"));
        QVERIFY(writeConf("theme=tonal\n"));
        setShell(chosen.name(), QStringLiteral("theme"));
        QCOMPARE(Appearance().accent(), wallpaper);
        setShell(chosen.name(), QString()); // theme is the default
        QCOMPARE(Appearance().accent(), wallpaper);
        const vela::accent::Resolved resolved
            = vela::accent::effectiveAccent(Appearance().theme(), false, vela::accent::Source::Theme, chosen, wallpaper);
        QCOMPARE(resolved.origin, vela::accent::Origin::Wallpaper);

        // A theme that doesn't ask leaves the chosen one.
        QVERIFY(writeTheme(QStringLiteral("tonal"), "color-source=accent\n"));
        QCOMPARE(Appearance().accent(), chosen);

        // A grayscale wallpaper (an empty cache) or none yet: the chosen one.
        QVERIFY(writeTheme(QStringLiteral("tonal"), "color-source=wallpaper\n"));
        saveWallpaperColor(QColor());
        QVERIFY(!cachedWallpaperColor().isValid());
        QCOMPARE(Appearance().accent(), chosen);
        QFile::remove(wallpaperColorCachePath());
        QCOMPARE(Appearance().accent(), chosen);
    }

    // 3. Otherwise the chosen one, also over a theme that asks for the
    // wallpaper; Vela's own when none was chosen.
    void chosenOtherwise()
    {
        saveWallpaperColor(wallpaper);
        QVERIFY(writeTheme(QStringLiteral("tonal"), "color-source=wallpaper\n"));
        QVERIFY(writeConf("theme=tonal\n"));
        setShell(chosen.name(), QStringLiteral("chosen"));
        const Appearance appearance;
        QCOMPARE(appearance.accent(), chosen);
        QCOMPARE(appearance.tonal(), appearance.tonalOf(chosen, appearance.light()));
        QVERIFY(writeConf("theme=\n"));
        setShell(QString(), QString());
        const Appearance fresh;
        QCOMPARE(fresh.accent(), QColor(0x5b, 0x8c, 0xff));
        QCOMPARE(fresh.tonal().value(QStringLiteral("primary")).value<QColor>(), QColor(QStringLiteral("#b2c5ff"))); // dark
        QCOMPARE(fresh.tonal().size(), int(std::size(vela::color::roleNames)));
    }

    // The palette follows the wallpaper live: the shell rewrites the cache.
    void followsTheWallpaperColor()
    {
        saveWallpaperColor(wallpaper);
        setShell(chosen.name(), QStringLiteral("wallpaper"));
        Appearance appearance;
        appearance.watch();
        QSignalSpy changed(&appearance, &Appearance::changed);
        const QColor next(QStringLiteral("#ef6c00"));
        saveWallpaperColor(next);
        QTRY_COMPARE(appearance.accent(), next);
        QCOMPARE(appearance.tonal(), appearance.tonalOf(next, appearance.light()));
        QVERIFY(changed.count() >= 1);
    }

    // The other mode's palette source is heard too: with the shell dark and
    // the apps light, the title bars take the light palette (the shell's
    // sendLook), which here follows the chosen accent while the dark one
    // follows the wallpaper.
    void followsTheOtherModesSource()
    {
        saveWallpaperColor(wallpaper);
        QVERIFY(writeTheme(QStringLiteral("split"), "dark.color-source=wallpaper\nlight.color-source=accent\n"));
        QVERIFY(writeConf("theme=split\n"));
        setShell(chosen.name(), QStringLiteral("theme"));
        Appearance appearance;
        appearance.watch();
        QCOMPARE(appearance.light(), false);
        QCOMPARE(appearance.accent(), wallpaper);
        QCOMPARE(appearance.schemeSource(true), chosen);
        QSignalSpy changed(&appearance, &Appearance::changed);
        const QColor next(QStringLiteral("#ef6c00"));
        setShell(next.name(), QStringLiteral("theme"));
        QTRY_COMPARE(appearance.schemeSource(true), next);
        QTRY_VERIFY(changed.count() >= 1);
        QCOMPARE(appearance.accent(), wallpaper);
        QVERIFY(writeConf("theme=\n"));
    }

    // The wallpaper's source color (wallpapercolor.h, what the shell leaves
    // in the cache): a colored picture's, none for one that can't be read or
    // has no color for a palette.
    void wallpaperSourceColor_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<bool>("valid");
        QTest::newRow("missing file") << QStringLiteral("missing") << false;
        QTest::newRow("not a picture") << QStringLiteral("garbage") << false;
        QTest::newRow("empty file") << QStringLiteral("empty") << false;
        QTest::newRow("grayscale") << QStringLiteral("gray") << false;
        QTest::newRow("transparent") << QStringLiteral("transparent") << false;
        QTest::newRow("green") << QStringLiteral("green") << true;
        QTest::newRow("wide, scaled down") << QStringLiteral("wide") << true;
        QTest::newRow("one pixel") << QStringLiteral("pixel") << true;
    }
    void wallpaperSourceColor()
    {
        QFETCH(QString, kind);
        QFETCH(bool, valid);
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("wallpaper.png"));
        const QColor green(QStringLiteral("#2e7d32"));
        const auto save = [&](QImage image) { QVERIFY(image.save(path)); };
        if (kind == QLatin1String("garbage")) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("\x89PNG not really a picture");
        } else if (kind == QLatin1String("empty")) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
        } else if (kind == QLatin1String("gray")) {
            QImage image(64, 64, QImage::Format_RGB32);
            for (int y = 0; y < 64; ++y) {
                for (int x = 0; x < 64; ++x) {
                    image.setPixel(x, y, qRgb(x * 4, x * 4, x * 4));
                }
            }
            save(image);
        } else if (kind == QLatin1String("transparent")) {
            QImage image(64, 64, QImage::Format_ARGB32);
            image.fill(QColor(46, 125, 50, 0));
            save(image);
        } else if (kind == QLatin1String("green")) {
            QImage image(64, 64, QImage::Format_RGB32);
            image.fill(green);
            save(image);
        } else if (kind == QLatin1String("wide")) {
            QImage image(2000, 50, QImage::Format_RGB32);
            image.fill(green);
            save(image);
        } else if (kind == QLatin1String("pixel")) {
            QImage image(1, 1, QImage::Format_RGB32);
            image.fill(green);
            save(image);
        }
        const QColor color = ::wallpaperSourceColor(path);
        QCOMPARE(color.isValid(), valid);
        if (valid) {
            // One color: the quantizer gives it back (Material's score keeps
            // a single, chromatic enough color).
            QCOMPARE(color, green);
        }
    }

    // The cache as the lock and the apps read it: one "#rrggbb" line, or
    // nothing usable.
    void cachedWallpaperColorRejectsBrokenFiles_data()
    {
        QTest::addColumn<QByteArray>("text");
        QTest::addColumn<QString>("color");
        QTest::newRow("a color") << QByteArray("#2e7d32\n") << QStringLiteral("#2e7d32");
        QTest::newRow("upper case, spaces") << QByteArray("  #2E7D32  \n\n") << QStringLiteral("#2e7d32");
        QTest::newRow("no newline") << QByteArray("#ef6c00") << QStringLiteral("#ef6c00");
        QTest::newRow("empty") << QByteArray() << QString();
        QTest::newRow("only a newline") << QByteArray("\n") << QString();
        QTest::newRow("short") << QByteArray("#2e7d3\n") << QString();
        QTest::newRow("with alpha") << QByteArray("#ff2e7d32\n") << QString();
        QTest::newRow("no hash") << QByteArray("2e7d32a\n") << QString();
        QTest::newRow("not hex") << QByteArray("#zzzzzz\n") << QString();
        QTest::newRow("a name") << QByteArray("green\n") << QString();
        QTest::newRow("two lines") << QByteArray("#2e7d32\n#ef6c00\n") << QString();
        QTest::newRow("binary") << QByteArray("\x00\xff\x01#2e7", 8) << QString();
    }
    void cachedWallpaperColorRejectsBrokenFiles()
    {
        QFETCH(QByteArray, text);
        QFETCH(QString, color);
        QDir().mkpath(wallpaperColorCachePath().section(u'/', 0, -2));
        QFile file(wallpaperColorCachePath());
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(text);
        file.close();
        QCOMPARE(cachedWallpaperColor(), color.isEmpty() ? QColor() : QColor(color));
        // Style takes the chosen accent over a broken cache, even when asked
        // for the wallpaper's.
        setShell(chosen.name(), QStringLiteral("wallpaper"));
        QCOMPARE(Appearance().accent(), color.isEmpty() ? chosen : QColor(color));
    }

    // appearance/accentSource another program wrote: an unknown value is
    // "theme", as Settings reads it (Preferences::reload()).
    void unknownAccentSourceIsTheTheme_data()
    {
        QTest::addColumn<QString>("value");
        QTest::newRow("unknown") << QStringLiteral("sunset");
        QTest::newRow("upper case") << QStringLiteral("WALLPAPER");
        QTest::newRow("padded") << QStringLiteral(" wallpaper");
        QTest::newRow("explicit") << QStringLiteral("theme");
    }
    void unknownAccentSourceIsTheTheme()
    {
        QFETCH(QString, value);
        QCOMPARE(vela::accent::sourceFromString(value), vela::accent::Source::Theme);
        saveWallpaperColor(wallpaper);
        // The theme doesn't ask: the chosen accent, not the wallpaper's.
        setShell(chosen.name(), value);
        QCOMPARE(Appearance().accent(), chosen);
        // The theme asks: the wallpaper's, as for "theme".
        QVERIFY(writeTheme(QStringLiteral("tonal"), "color-source=wallpaper\n"));
        QVERIFY(writeConf("theme=tonal\n"));
        QCOMPARE(Appearance().accent(), wallpaper);
    }

    // A theme with `primary` and no `accent`: the accent stays the user's,
    // the palette starts from the primary, in the modes it's set for.
    void primaryWithoutAccent()
    {
        QVERIFY(writeTheme(QStringLiteral("blue"), "dark.primary=#1565c0\n"));
        QVERIFY(writeConf("theme=blue\n"));
        setShell(chosen.name(), QString());
        const Appearance appearance;
        QVERIFY(!appearance.light());
        QCOMPARE(appearance.accent(), chosen);
        const vela::accent::Resolved effective = vela::accent::effectiveAccent(
            appearance.theme(), false, vela::accent::Source::Theme, chosen, QColor());
        QCOMPARE(effective.color, chosen);
        QCOMPARE(effective.origin, vela::accent::Origin::Chosen);
        QCOMPARE(appearance.schemeSource(false), QColor(QStringLiteral("#1565c0")));
        QCOMPARE(appearance.tonal(), appearance.tonalOf(QColor(QStringLiteral("#1565c0")), false));
        // Set for dark only: the light mode starts from the accent.
        QCOMPARE(appearance.schemeSource(true), chosen);
    }

    // What the rule takes as a theme's color: only a color, for the mode.
    void themeValuesThatAreNotColors()
    {
        const QVariantMap theme { { QStringLiteral("accent"), QStringLiteral("red") },
            { QStringLiteral("primary"), 12 }, { QStringLiteral("light.color-source"), QStringLiteral("wallpaper") } };
        using vela::accent::Source;
        const vela::accent::Resolved dark = vela::accent::effectiveAccent(theme, false, Source::Theme, chosen, wallpaper);
        QCOMPARE(dark.color, chosen);
        QCOMPARE(dark.origin, vela::accent::Origin::Chosen);
        const vela::accent::Resolved light = vela::accent::effectiveAccent(theme, true, Source::Theme, chosen, wallpaper);
        QCOMPARE(light.color, wallpaper);
        QCOMPARE(light.origin, vela::accent::Origin::Wallpaper);
        QCOMPARE(vela::accent::schemeSource(theme, false, Source::Theme, chosen, wallpaper), chosen);
        // An invalid color stored as a color is no accent either.
        const QVariantMap invalid { { QStringLiteral("accent"), QColor() }, { QStringLiteral("primary"), QColor() } };
        QCOMPARE(vela::accent::effectiveAccent(invalid, false, Source::Chosen, chosen, wallpaper).color, chosen);
        QCOMPARE(vela::accent::schemeSource(invalid, false, Source::Wallpaper, chosen, wallpaper), wallpaper);
    }

    void onWithoutTheKey()
    {
        QVERIFY(writeConf("sticky-keys=no\n"));
        const Appearance appearance;
        QVERIFY(appearance.animationEffects());
        QCOMPARE(appearance.animationDuration(), 1.0);
    }

    void durationWithinItsRange()
    {
        QVERIFY(writeConf("animation-duration=150\n"));
        QCOMPARE(Appearance().animationDuration(), 1.5);
        QVERIFY(writeConf("animation-duration=1000\n"));
        QCOMPARE(Appearance().animationDuration(), 3.0);
        QVERIFY(writeConf("animation-duration=10\n"));
        QCOMPARE(Appearance().animationDuration(), 0.5);
        QVERIFY(writeConf("animation-duration=slow\n"));
        QCOMPARE(Appearance().animationDuration(), 1.0);
    }

    void touchSettingsFollowTheFile()
    {
        QVERIFY(writeConf("touch-hold-time=invalid\ntouch-tolerance=8\n"));
        Appearance style;
        QCOMPARE(style.touchHoldTime(), 500);
        QCOMPARE(style.touchTolerance(), 8);
        QCOMPARE(style.touchDoubleTapTime(), 500);
        style.watch();
        const auto generation = style.generation();
        QSignalSpy touch(&style, &Appearance::touchChanged);
        QSignalSpy look(&style, &Appearance::changed);
        QVERIFY(writeConf("touch-hold-time=1750\ntouch-tolerance=64\ntouch-double-tap-time=20\n"));
        QTRY_COMPARE(style.touchHoldTime(), 1750);
        QCOMPARE(style.touchTolerance(), 32);
        QCOMPARE(style.touchDoubleTapTime(), 200);
        QVERIFY(writeConf("touch-hold=no\ntouch-hold-time=600\ntouch-tolerance=2\n"));
        QTRY_COMPARE(style.touchHoldTime(), 0);
        QCOMPARE(style.touchTolerance(), 4);
        QCOMPARE(touch.count(), 2);
        QCOMPARE(style.generation(), generation);
        QCOMPARE(look.count(), 0);
    }

    void followsTheFile()
    {
        QVERIFY(writeConf("color-filters=no\nanimation-effects=no\n"));
        Appearance appearance;
        QVERIFY(!appearance.animationEffects());
        appearance.watch();
        QSignalSpy changed(&appearance, &Appearance::changed);
        QVERIFY(writeConf("color-filters=no\nanimation-effects=yes\n"));
        QTRY_VERIFY(appearance.animationEffects());
        QVERIFY(changed.count() >= 1);
        QVERIFY(writeConf("animation-effects=no\n"));
        QTRY_VERIFY(!appearance.animationEffects());
        QVERIFY(writeConf("animation-effects=no\nanimation-duration=200\n"));
        QTRY_COMPARE(appearance.animationDuration(), 2.0);
    }

    // Files watches only after its first frame: what changed since the
    // constructor read the files shows without another write.
    void readsWhatChangedBeforeTheWatch()
    {
        QVERIFY(writeConf("animation-effects=no\n"));
        QSettings shell(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
        shell.setValue(QStringLiteral("menus/hidden"), QStringList { QStringLiteral("file.copy") });
        shell.sync();
        Appearance appearance;
        QVERIFY(!appearance.animationEffects());
        QVERIFY(writeConf("animation-effects=yes\n"));
        shell.setValue(QStringLiteral("menus/hidden"), QStringList { QStringLiteral("file.cut") });
        shell.sync();
        QSignalSpy changed(&appearance, &Appearance::changed);
        QSignalSpy hidden(&appearance, &Appearance::hiddenMenuEntriesChanged);
        appearance.watchAndReload();
        QVERIFY(appearance.animationEffects());
        QCOMPARE(appearance.hiddenMenuEntries(), QStringList { QStringLiteral("file.cut") });
        QCOMPARE(changed.count(), 1);
        QCOMPARE(hidden.count(), 1);
        // And it goes on from there; the same files again change nothing.
        appearance.watchAndReload();
        QCOMPARE(changed.count(), 1);
        QCOMPARE(hidden.count(), 1);
        QVERIFY(writeConf("animation-effects=no\n"));
        QTRY_VERIFY(!appearance.animationEffects());
        shell.remove(QStringLiteral("menus/hidden"));
        shell.sync();
    }

    // The user's themes directory created only after the watch began: its
    // theme shows once the file is there.
    void followsAThemesDirectoryCreatedLater()
    {
        const QString themes = qEnvironmentVariable("XDG_CONFIG_HOME") + QStringLiteral("/vela/themes");
        QDir(themes).removeRecursively();
        QVERIFY(writeConf("theme=fresh\n"));
        Appearance appearance;
        appearance.watch();
        QVERIFY(appearance.theme().isEmpty());
        QVERIFY(QDir().mkpath(themes));
        QTest::qWait(300);
        QSaveFile file(themes + QStringLiteral("/fresh.conf"));
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write("radius=7\n") == 9 && file.commit());
        QTRY_COMPARE(appearance.theme().value(QStringLiteral("radius")).toDouble(), 7.0);
    }

    // Style.theme: theme= of vela.conf, then the theme file itself, live.
    void followsTheTheme()
    {
        const QString themes = qEnvironmentVariable("XDG_CONFIG_HOME") + QStringLiteral("/vela/themes");
        QDir().mkpath(themes);
        const auto writeTheme = [&](const QByteArray& text) {
            QSaveFile file(themes + QStringLiteral("/test.conf"));
            return file.open(QIODevice::WriteOnly) && file.write(text) == text.size() && file.commit();
        };
        QVERIFY(writeTheme("radius=6\n"));
        QVERIFY(writeConf("theme=test\n"));
        Appearance appearance;
        QCOMPARE(appearance.theme().value(QStringLiteral("radius")).toDouble(), 6.0);
        appearance.watch();
        QSignalSpy changed(&appearance, &Appearance::changed);
        QVERIFY(writeTheme("radius=10\n"));
        QTRY_COMPARE(appearance.theme().value(QStringLiteral("radius")).toDouble(), 10.0);
        QVERIFY(changed.count() >= 1);
        QVERIFY(writeConf("theme=\n"));
        QTRY_VERIFY(appearance.theme().isEmpty());
        QVERIFY(writeConf("theme=../vela\n")); // not a theme's name
        QTest::qWait(300);
        QVERIFY(appearance.theme().isEmpty());
        // A theme chosen before its file exists: it shows once the file is there.
        QVERIFY(writeConf("theme=later\n"));
        QTest::qWait(300);
        QVERIFY(appearance.theme().isEmpty());
        QSaveFile later(themes + QStringLiteral("/later.conf"));
        QVERIFY(later.open(QIODevice::WriteOnly) && later.write("radius=12\n") == 10 && later.commit());
        QTRY_COMPARE(appearance.theme().value(QStringLiteral("radius")).toDouble(), 12.0);
    }

    void windowFillsAndBars_data()
    {
        QTest::addColumn<bool>("light");
        QTest::addColumn<bool>("active");
        QTest::addColumn<QColor>("tint");
        for (const bool light : { false, true }) {
            for (const bool active : { true, false }) {
                for (const QColor& tint : { QColor(), QColor(0x996644), QColor(0x00ff00), QColor(0xffffff) }) {
                    const QByteArray id = QByteArray(light ? "light-" : "dark-") + (active ? "active-" : "inactive-")
                        + (tint.isValid() ? tint.name().toLatin1() : QByteArray("base"));
                    QTest::newRow(id.constData()) << light << active << tint;
                }
            }
        }
    }

    void windowFillsAndBars()
    {
        using namespace vela::material;
        QFETCH(bool, light);
        QFETCH(bool, active);
        QFETCH(QColor, tint);
        QSettings shell(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
        const auto restore = qScopeGuard([&] {
            shell.remove(QStringLiteral("appearance/appTheme"));
            shell.remove(QStringLiteral("appearance/shellTheme"));
            shell.sync();
            QFile::remove(wallpaperTintCachePath());
        });
        shell.setValue(QStringLiteral("appearance/appTheme"), light ? "light" : "dark");
        shell.setValue(QStringLiteral("appearance/shellTheme"), light ? "dark" : "light");
        shell.sync();
        if (tint.isValid()) {
            saveWallpaperTint(tint);
        }
        const QColor mica = micaFromTint(tint, active, light);
        const QColor ink = foreground(light, active);
        // Keep one live simulated app and the opposite shell mode.
        Appearance app;
        Appearance desktop(nullptr, Appearance::Mode::Shell);
        const auto bar = [&] {
            const auto colors = desktop.titleBars(tint, light);
            return active ? colors.active : colors.inactive;
        };
        const auto content = [&] { return active ? app.background() : app.backgroundInactive(); };
        QCOMPARE(app.light(), light);
        QCOMPARE(desktop.light(), !light);
        QCOMPARE(content(), mica);
        QCOMPARE(bar(), mica);
        const auto palette = app.tonal().value(QStringLiteral("surface")).value<QColor>();
        const auto change = [&](const QByteArray& tokens) {
            QVERIFY(writeTheme(QStringLiteral("material"), tokens));
            QVERIFY(writeConf("theme=material\n"));
            app.watchAndReload();
            desktop.watchAndReload();
        };
        change("controls-variant=expressive\n");
        QCOMPARE(content(), palette);
        QCOMPARE(bar(), palette);
        if (!tint.isValid()) {
            // Fixed regression budgets for the neutral wallpaper and
            // default accent, rounded down to two decimal places.
            const double rest = light ? (active ? 15.68 : 3.07) : (active ? 16.29 : 5.03);
            const double hover = light ? (active ? 14.46 : 2.83) : (active ? 13.57 : 4.16);
            for (const auto& reference : { mica, palette }) {
                QVERIFY(contrast(ink, reference) >= rest);
                QVERIFY(contrast(ink, hovered(reference, light)) >= hover);
            }
        }
        for (bool expressive : { false, true }) {
            const QByteArray prefix = QByteArray(expressive ? "controls-variant=expressive\n" : "")
                + (light ? "light." : "dark.") + (expressive ? "surfaceBase=" : "background=");
            for (const auto& color : { QColor(light ? "#000000" : "#ffffff"), QColor::fromRgba(0x00abcdefu),
                     QColor::fromRgba(0x55332211u) }) {
                change(prefix + color.name(QColor::HexArgb).toLatin1() + "\n");
                QCOMPARE(content(), color);
                QCOMPARE(bar(), mica);
            }
            const QColor good(light ? "#fffeff" : "#080819");
            change(prefix + good.name().toLatin1() + "\n");
            QCOMPARE(content(), good);
            QCOMPARE(bar(), good);
        }
        change("controls-variant=expressive\nsurfaceBase=#ff2244\nbackground=#00332211\n");
        QCOMPARE(content(), QColor::fromRgba(0x00332211u));
        QCOMPARE(bar(), mica);
    }

    void rejectsBrokenInheritanceAndRetriesInPlace()
    {
        QVERIFY(writeTheme(QStringLiteral("usable"), "radius=9\naccent=#d43d33\n"));
        QVERIFY(writeConf("theme=usable\n"));
        Appearance style;
        style.watch();
        const QVariantMap before = style.theme();
        const quint64 first = style.generation();
        QVERIFY(writeTheme(QStringLiteral("broken"), "inherits=parent\nradius=3\n"));
        QVERIFY(writeTheme(QStringLiteral("parent"), "schema-version=42\naccent=#482a58\n"));
        QVERIFY(writeConf("theme=broken\n"));
        QSignalSpy changes(&style, &Appearance::changed);
        style.watchAndReload();
        QCOMPARE(style.theme(), before);
        QCOMPARE(style.appliedTheme(), QStringLiteral("usable"));
        QCOMPARE(style.generation(), first);
        QCOMPARE(changes.count(), 0);
        const Appearance cold;
        QVERIFY(cold.theme().isEmpty());

        // Directory notifications from the writes have already settled.
        QTest::qWait(350);
        QFile parent(qEnvironmentVariable("XDG_CONFIG_HOME") + QStringLiteral("/vela/themes/parent.conf"));
        QVERIFY(parent.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(parent.write("schema-version=1\naccent=#482a58\nunknown=5\n") > 0);
        parent.close();
        QTRY_COMPARE(changes.count(), 1);
        QCOMPARE(style.generation(), first + 1);
        QCOMPARE(style.appliedTheme(), QStringLiteral("broken"));
        QCOMPARE(style.theme().value(QStringLiteral("radius")).toDouble(), 3.0);
        QCOMPARE(style.theme().value(QStringLiteral("accent")).value<QColor>(), QColor(0x482a58));

        const QVariantMap corrected = style.theme();
        QVERIFY(writeConf("theme=usable\ntaskbar-style=absent\nanimation-effects=no\n"));
        style.watchAndReload();
        QCOMPARE(style.theme(), corrected);
        QVERIFY(!style.animationEffects());
        QVERIFY(writeTheme(QStringLiteral("parent"), "inherits=broken\n"));
        QVERIFY(writeConf("theme=broken\n"));
        style.watchAndReload();
        QCOMPARE(style.theme(), corrected);
        QVERIFY(style.animationEffects());
    }

    void lockPreviewFollowsShellIndependently()
    {
        QSettings settings(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
        const QString appKey = QStringLiteral("appearance/appTheme");
        const QString shellKey = QStringLiteral("appearance/shellTheme");
        const auto restore = qScopeGuard([&] {
            settings.remove(appKey);
            settings.remove(shellKey);
            settings.sync();
        });
        settings.setValue(appKey, QStringLiteral("dark"));
        settings.setValue(shellKey, QStringLiteral("dark"));
        settings.sync();
        Appearance style;
        const auto initial = style.generation();
        QSignalSpy modes(&style, &Appearance::shellModeChanged);
        QSignalSpy colors(&style, &Appearance::changed);

        settings.setValue(shellKey, QStringLiteral("light"));
        settings.sync();
        style.watchAndReload();
        QVERIFY(style.shellLight());
        QVERIFY(!style.light());
        QCOMPARE(modes.size(), 1);
        QCOMPARE(colors.size(), 0);
        QCOMPARE(style.generation(), initial);

        // Settings and its preview must both see the new pair in the signal.
        connect(&style, &Appearance::shellModeChanged, &style, [&] {
            QVERIFY(!style.shellLight());
            QVERIFY(style.light());
            QCOMPARE(style.generation(), initial + 1);
        });
        settings.setValue(shellKey, QStringLiteral("dark"));
        settings.setValue(appKey, QStringLiteral("light"));
        settings.sync();
        style.watchAndReload();
        style.watchAndReload();
        QCOMPARE(modes.size(), 2);
        QCOMPARE(colors.size(), 1);
    }

    void reentrantPreviewRefresh()
    {
        QSettings settings(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
        const QString key = QStringLiteral("appearance/shellTheme");
        const auto restore = qScopeGuard([&] {
            settings.remove(key);
            settings.sync();
        });
        settings.setValue(key, QStringLiteral("dark"));
        settings.sync();
        Appearance style(nullptr, Appearance::Mode::Shell);
        const auto initial = style.generation();
        QSignalSpy colors(&style, &Appearance::changed);
        QSignalSpy modes(&style, &Appearance::shellModeChanged);
        connect(&style, &Appearance::shellModeChanged, &style, [&] {
            QCOMPARE(style.light(), style.shellLight());
            if (style.shellLight()) {
                settings.setValue(key, QStringLiteral("dark"));
                settings.sync();
                style.watchAndReload();
            }
        });
        settings.setValue(key, QStringLiteral("light"));
        settings.sync();
        style.watchAndReload();
        QVERIFY(!style.light());
        QCOMPARE(modes.size(), 2);
        QCOMPARE(colors.size(), 1);
        QCOMPARE(style.generation(), initial + 2);
    }

    void rapidModeChanges()
    {
        QSettings shell(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
        const QString key = QStringLiteral("appearance/appTheme");
        const auto restore = qScopeGuard([&] {
            shell.remove(key);
            shell.sync();
        });
        Appearance style;
        const QString prefix = style.iconMode();
        const bool light = style.light();
        QStringList prefixes;
        connect(&style, &Appearance::iconModeChanged, this, [&] { prefixes.append(style.iconMode()); });
        for (const bool mode : { !light, light }) {
            shell.setValue(key, mode ? "light" : "dark");
            shell.sync();
            style.watchAndReload();
            QCOMPARE(style.light(), mode);
        }
        QTest::qWait(600);
        QCOMPARE(style.iconMode(), prefix);
        QVERIFY(prefixes.isEmpty());
    }

    // A new icon theme in kdeglobals (Settings, or KDE's own settings): the
    // image://icon prefix changes a moment later, so that QML asks for the
    // icons again; the light or dark part of it stays.
    void followsTheIconTheme()
    {
        const QString kdeglobals = qEnvironmentVariable("XDG_CONFIG_HOME") + QStringLiteral("/kdeglobals");
        const QString platformIcons = QIcon::themeName();
        const auto restore = qScopeGuard([&] {
            QFile::remove(kdeglobals);
            QIcon::setThemeName(platformIcons);
        });
        const auto writeIcons = [&](const QByteArray& text) {
            QSaveFile file(kdeglobals);
            return file.open(QIODevice::WriteOnly) && file.write(text) == text.size() && file.commit();
        };
        for (const QString& theme : { QStringLiteral("vela-first"), QStringLiteral("vela-other") }) {
            const QString dir = qEnvironmentVariable("XDG_DATA_HOME") + QStringLiteral("/icons/") + theme;
            QVERIFY(QDir().mkpath(dir));
            QFile index(dir + QStringLiteral("/index.theme"));
            QVERIFY(index.open(QIODevice::WriteOnly));
            QVERIFY(index.write("[Icon Theme]\nName=Test\nDirectories=\n") > 0);
        }
        QVERIFY(writeIcons("[Icons]\nTheme=vela-first\n"));
        Appearance appearance;
        appearance.watch();
        const int revision = appearance.iconRevision();
        const QString mode = appearance.iconMode();
        QSignalSpy revised(&appearance, &Appearance::iconRevisionChanged);
        QSignalSpy modeChanged(&appearance, &Appearance::iconModeChanged);
        QVERIFY(writeIcons("[Icons]\nTheme=vela-other\n"));
        QTRY_COMPARE(appearance.iconRevision(), revision + 1);
        QCOMPARE(revised.count(), 1);
        QCOMPARE(modeChanged.count(), 0);
        QCOMPARE(appearance.iconMode(), mode);
        // The same theme written again: nothing to load again.
        QVERIFY(writeIcons("[Icons]\nTheme=vela-other\n# touched\n"));
        QTest::qWait(600);
        QCOMPARE(revised.count(), 1);

        // The other mode with the same theme: only the mode's part changes.
        const auto restoreMode = qScopeGuard([] {
            QSettings shell(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
            shell.remove(QStringLiteral("appearance/appTheme"));
            shell.sync();
        });
        {
            QSettings shell(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
            shell.setValue(QStringLiteral("appearance/appTheme"), appearance.light() ? "dark" : "light");
            shell.sync();
        }
        QTRY_COMPARE(modeChanged.count(), 1);
        QVERIFY(appearance.iconMode() != mode);
        QTest::qWait(400);
        QCOMPARE(revised.count(), 1);
    }

    // The system font in kdeglobals, without KDE's platform plugin: the
    // application's font, and every open window's texts in the old family
    // take the new one at once, their sizes still bound; a text in another
    // family keeps it.
    void followsTheSystemFont()
    {
        const QString kdeglobals = qEnvironmentVariable("XDG_CONFIG_HOME") + QStringLiteral("/kdeglobals");
        const QFont original = QGuiApplication::font();
        const auto restore = qScopeGuard([&] {
            QFile::remove(kdeglobals);
            QGuiApplication::setFont(original);
        });
        QStringList families = QFontDatabase::families();
        families.removeAll(original.family());
        if (families.size() < 2) QSKIP("Three font families are needed.");
        const QString chosen = families[0];
        const QString other = families[1];
        QFile::remove(kdeglobals);
        QVERIFY(QDir().mkpath(qEnvironmentVariable("XDG_CONFIG_HOME")));
        Appearance appearance;
        QSignalSpy fontChanges(&appearance, &Appearance::systemFontChanged);
        appearance.watch();
        QQmlApplicationEngine engine;
        engine.loadData(QByteArray("import QtQuick\nWindow {\n"
                                   "    property int size: 13\n"
                                   "    property alias text: text\n"
                                   "    property alias own: own\n"
                                   "    Text { id: text; text: \"x\"; font.pixelSize: size }\n"
                                   "    Text { id: own; text: \"y\"; font.family: \"")
            + other.toUtf8() + "\" }\n}\n");
        QCOMPARE(engine.rootObjects().size(), 1);
        QObject* window = engine.rootObjects().constFirst();
        const auto fontOf = [&](const char* name) {
            return window->property(name).value<QObject*>()->property("font").value<QFont>();
        };
        QCOMPARE(fontOf("text").family(), original.family());

        QSaveFile file(kdeglobals);
        const QByteArray font = QFont(chosen, 10).toString().toUtf8();
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write("[General]\nfont=" + font + "\n") > 0 && file.commit());
        QTRY_COMPARE(QGuiApplication::font().family(), chosen);
        QCOMPARE(fontChanges.count(), 1);
        QCOMPARE(fontOf("text").family(), chosen);
        QCOMPARE(fontOf("text").pixelSize(), 13);
        QCOMPARE(fontOf("own").family(), other);
        // Its size still follows its binding, in the new family.
        window->setProperty("size", 20);
        QCOMPARE(fontOf("text").pixelSize(), 20);
        QCOMPARE(fontOf("text").family(), chosen);
        // Vela's sizes are its theme's: only the family is the system's.
        QCOMPARE(QGuiApplication::font().pointSizeF(), original.pointSizeF());

        // KDE's platform plugin changes the application's font first
        // (refreshFonts), not the open texts': they follow all the same.
        const QString third = families.size() > 2 ? families[2] : original.family();
        QFont plugin = QGuiApplication::font();
        plugin.setFamily(third);
        QGuiApplication::setFont(plugin);
        QSaveFile again(kdeglobals);
        const QByteArray thirdFont = QFont(third, 10).toString().toUtf8();
        QVERIFY(again.open(QIODevice::WriteOnly) && again.write("[General]\nfont=" + thirdFont + "\n") > 0
            && again.commit());
        QTRY_COMPARE(fontOf("text").family(), third);
        QCOMPARE(fontChanges.count(), 2);

        const auto removeChoice = [&] {
            QSaveFile none(kdeglobals);
            return none.open(QIODevice::WriteOnly) && none.write("[General]\nColorScheme=x\n") > 0 && none.commit();
        };
        if (third != original.family()) {
            // Removing a different family restores the platform's through the watcher.
            QVERIFY(removeChoice());
            QTRY_COMPARE(QGuiApplication::font().family(), original.family());
            QCOMPARE(fontChanges.count(), 3);
            QCOMPARE(fontOf("text").family(), original.family());
            QCOMPARE(fontOf("own").family(), other);

            // Choose the platform family explicitly for the same-family case below.
            QSaveFile same(kdeglobals);
            const QByteArray platformFont = QFont(original.family(), 10).toString().toUtf8();
            QVERIFY(same.open(QIODevice::WriteOnly) && same.write("[General]\nfont=" + platformFont + "\n") > 0
                && same.commit());
            appearance.watchAndReload();
            QCOMPARE(fontChanges.count(), 3);
        }

        // The family already matches. Reload synchronously before checking
        // that removing the explicit choice emitted no signal.
        const auto beforeRemoval = fontChanges.count();
        QVERIFY(removeChoice());
        appearance.watchAndReload();
        QCOMPARE(QGuiApplication::font().family(), original.family());
        QCOMPARE(fontChanges.count(), beforeRemoval);
        QCOMPARE(fontOf("text").family(), original.family());
        QCOMPARE(fontOf("own").family(), other);
    }

    // No icon theme chosen: the platform's, whatever variant Vela shows for
    // the mode. A mode switch, then any other change (each reloads), never
    // looks like a new icon theme, so the icons aren't loaded again for it.
    void withoutAChosenIconThemeNothingReloads()
    {
        const QString kdeglobals = qEnvironmentVariable("XDG_CONFIG_HOME") + QStringLiteral("/kdeglobals");
        QFile::remove(kdeglobals);
        const QString platformIcons = QIcon::themeName();
        const auto restore = qScopeGuard([&] {
            QIcon::setThemeName(platformIcons);
            QSettings shell(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
            shell.remove(QStringLiteral("appearance/appTheme"));
            shell.remove(QStringLiteral("test/unrelated"));
            shell.sync();
        });
        for (const QString& theme : { QStringLiteral("vela-platform"), QStringLiteral("vela-platform-dark") }) {
            const QString dir = qEnvironmentVariable("XDG_DATA_HOME") + QStringLiteral("/icons/") + theme;
            QVERIFY(QDir().mkpath(dir));
            QFile index(dir + QStringLiteral("/index.theme"));
            QVERIFY(index.open(QIODevice::WriteOnly));
            QVERIFY(index.write("[Icon Theme]\nName=Test\nDirectories=\n") > 0);
        }
        QIcon::setThemeName(QStringLiteral("vela-platform"));
        const auto setShell = [](const QString& key, const QVariant& value) {
            QSettings shell(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
            shell.setValue(key, value);
            shell.sync();
        };
        setShell(QStringLiteral("appearance/appTheme"), QStringLiteral("dark"));
        Appearance appearance;
        appearance.watch();
        QCOMPARE(QIcon::themeName(), QStringLiteral("vela-platform-dark"));
        QSignalSpy revised(&appearance, &Appearance::iconRevisionChanged);
        QSignalSpy modeChanged(&appearance, &Appearance::iconModeChanged);
        setShell(QStringLiteral("appearance/appTheme"), QStringLiteral("light"));
        QTRY_COMPARE(modeChanged.count(), 1);
        QCOMPARE(QIcon::themeName(), QStringLiteral("vela-platform"));
        setShell(QStringLiteral("test/unrelated"), 1);
        QTest::qWait(600);
        setShell(QStringLiteral("appearance/appTheme"), QStringLiteral("dark"));
        QTRY_COMPARE(modeChanged.count(), 2);
        setShell(QStringLiteral("test/unrelated"), 2);
        QTest::qWait(600);
        QCOMPARE(revised.count(), 0);
    }
};

int main(int argc, char** argv)
{
    QTemporaryDir home;
    if (!home.isValid()) {
        return 1;
    }
    qputenv("XDG_CONFIG_HOME", home.filePath(QStringLiteral("config")).toUtf8());
    qputenv("XDG_CACHE_HOME", home.filePath(QStringLiteral("cache")).toUtf8());
    // Themes are looked up in the system's directories too: none of the
    // machine's may count here.
    qputenv("XDG_CONFIG_DIRS", home.filePath(QStringLiteral("sys-config")).toUtf8());
    qputenv("XDG_DATA_HOME", home.filePath(QStringLiteral("data")).toUtf8());
    qputenv("XDG_DATA_DIRS", home.filePath(QStringLiteral("sys-data")).toUtf8());
    qputenv("FLATPAK_SYSTEM_DIR", home.filePath(QStringLiteral("flatpak")).toUtf8());
    qunsetenv("FLATPAK_USER_DIR");
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    AppearanceEffectsTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "appearance_effects.moc"
