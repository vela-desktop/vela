// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The icon provider's prefixes (src/iconprovider.h): "l/" and "d/" leave the
// drawing as it is, "w/" makes it white, "t<rrggbb>/" that color (a tile's
// content on a tonal fill), and what only looks like a prefix is a name.
// A list of names ("a|b|c") draws the first one the theme has; the battery's
// lists (src/batteryicon.h, issue #331) follow its charge.

#include "batteryicon.h"
#include "iconprovider.h"
#include "windowicons.h"

#include <QGuiApplication>
#include <QImage>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QTest>

#include <fcntl.h>
#include <unistd.h>

class IconProviderTest : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;
    QString m_icon;

    QColor drawn(const QString& prefix)
    {
        IconProvider provider;
        QSize size;
        const QImage image = provider.requestPixmap(prefix + m_icon, &size, QSize(16, 16)).toImage();
        return image.isNull() ? QColor() : image.pixelColor(image.width() / 2, image.height() / 2);
    }

    // kdeglobals of the test's own: the host's [Icons] Theme would choose
    // the theme.
    QString kdeglobals() const { return m_dir.filePath(QStringLiteral("config/kdeglobals")); }

    void writeTheme(const QString& name)
    {
        const QString theme = m_dir.filePath(QStringLiteral("data/icons/") + name);
        QVERIFY(QDir().mkpath(theme + QStringLiteral("/16x16/actions")));
        QFile index(theme + QStringLiteral("/index.theme"));
        QVERIFY(index.open(QIODevice::WriteOnly));
        index.write("[Icon Theme]\nName=Vela test icons\nDirectories=16x16/actions\n"
                    "[16x16/actions]\nSize=16\nType=Fixed\nContext=Actions\n");
        index.close();
        const QString icon = theme + QStringLiteral("/16x16/actions/vela-test-action.png");
        QVERIFY(QFile::exists(icon) || QFile::copy(m_icon, icon));
    }

    // An icon of its own color in a theme writeTheme() made.
    void writeIcon(const QString& theme, const QString& name, const QColor& color)
    {
        QImage image(16, 16, QImage::Format_ARGB32);
        image.fill(color);
        QVERIFY(image.save(m_dir.filePath(QStringLiteral("data/icons/%1/16x16/actions/%2.png").arg(theme, name))));
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        // As ctest does (cmake/VelaQtTest.cmake), for a run by hand too:
        // without it the platform's theme doesn't count.
        qputenv("QT_QPA_PLATFORMTHEME", "generic");
        // The host's would be the fallback the tests expect to be Breeze.
        qunsetenv("VELA_ICON_THEME");
        qputenv("XDG_CONFIG_HOME", m_dir.filePath(QStringLiteral("config")).toUtf8());
        qputenv("XDG_CONFIG_DIRS", m_dir.filePath(QStringLiteral("system-config")).toUtf8());
        m_icon = m_dir.filePath(QStringLiteral("drawing.png"));
        QImage image(16, 16, QImage::Format_ARGB32);
        image.fill(QColor(200, 30, 30));
        QVERIFY(image.save(m_icon));
    }

    void windowIcons()
    {
        const auto originalPaths = QIcon::themeSearchPaths();
        const auto originalTheme = QIcon::themeName();
        const auto restore = qScopeGuard([&] {
            QIcon::setThemeSearchPaths(originalPaths);
            QIcon::setThemeName(originalTheme);
        });
        const QString theme = QStringLiteral("vela-window-icons");
        writeTheme(theme);
        writeIcon(theme, QStringLiteral("steam_icon_123"), Qt::green);
        writeIcon(theme, QStringLiteral("application-x-executable"), Qt::gray);
        QIcon::setThemeSearchPaths({ m_dir.filePath(QStringLiteral("data/icons")) });
        QIcon::setThemeName(theme);

        struct TestIcons : WindowIcons {
            using WindowIcons::vela_toplevel_icon_v1_image;
            using WindowIcons::vela_toplevel_icon_v1_named;
        } icons;
        QSignalSpy changed(&icons, &WindowIcons::changed);
        WindowIconProvider provider(&icons);
        const QString first = QStringLiteral("first");
        const QString second = QStringLiteral("second");
        const QString unknown = QStringLiteral("unknown.exe");
        const QString action = QStringLiteral("vela-test-action");
        const QString steam = QStringLiteral("steam_app_123");
        const auto draw = [&](const QString& id, const QString& appId, const QString& desktop = {}) {
            const auto key = QStringLiteral("v1/d/") + icons.key({ id }, appId, desktop);
            const auto image = provider.requestPixmap(key, nullptr, QSize(16, 16)).toImage();
            return image.isNull() ? QColor() : image.pixelColor(8, 8);
        };
        const auto send = [&](const QColor& color, uint32_t width = 1, const QString& name = {},
                              uint32_t preferred = 0) {
            QTemporaryFile file;
            QVERIFY(file.open());
            const QRgb pixel = qPremultiply(color.rgba());
            QCOMPARE(file.write(reinterpret_cast<const char*>(&pixel), sizeof(pixel)), qint64(sizeof(pixel)));
            QVERIFY(file.flush()); // shared file position at EOF
            const int fd = dup(file.handle());
            QVERIFY(fd >= 0);
            icons.vela_toplevel_icon_v1_image(first, name, width, 1, fd, preferred);
            QCOMPARE(fcntl(fd, F_GETFD), -1);
            QCOMPARE(errno, EBADF);
        };

        const QColor red(200, 30, 30);
        const QString emptyKey = icons.key({ first }, unknown, {});
        send(Qt::blue);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed.first().first().toString(), first);
        const QString blueKey = icons.key({ first }, unknown, {});
        QVERIFY(blueKey != emptyKey);
        QCOMPARE(draw(first, unknown), QColor(Qt::blue));
        QCOMPARE(draw(second, unknown), QColor(Qt::gray));
        const auto group = [&] {
            const auto key = QStringLiteral("v1/d/") + icons.key({ second, first }, unknown, {});
            return provider.requestPixmap(key, nullptr, QSize(16, 16)).toImage().pixelColor(8, 8);
        };
        QCOMPARE(group(), QColor(Qt::blue));
        icons.vela_toplevel_icon_v1_named(second, action, 1);
        QCOMPARE(group(), red);
        icons.vela_toplevel_icon_v1_named(second, unknown, 1);
        QCOMPARE(group(), QColor(Qt::blue));
        icons.vela_toplevel_icon_v1_named(second, {}, 1);
        QCOMPARE(draw(first, steam, m_icon), red);
        QCOMPARE(draw(first, action), red);
        QCOMPARE(draw(first, steam), QColor(Qt::green));
        QCOMPARE(draw(first, steam + u'x'), QColor(Qt::blue));
        QCOMPARE(draw(first, unknown, m_icon + QStringLiteral(".missing")), QColor(Qt::blue));
        // Qt can shorten a hyphenated name to an unrelated theme icon.
        // A missing app ID or explicit icon must leave the bitmap visible.
        const QString missing = action + QStringLiteral("-missing");
        QCOMPARE(draw(first, missing, missing), QColor(Qt::blue));
        QCOMPARE(draw(first, missing), QColor(Qt::blue));
        QCOMPARE(draw(second, {}, missing), red); // launcher without a window icon
        send(Qt::blue, 1, missing, 1);
        QCOMPARE(draw(first, unknown, m_icon), QColor(Qt::blue));
        send(Qt::yellow, 1, unknown);
        QVERIFY(icons.key({ first }, unknown, {}) != blueKey);
        QCOMPARE(draw(first, unknown), QColor(Qt::yellow));
        icons.vela_toplevel_icon_v1_named(first, action, 1);
        QCOMPARE(draw(first, unknown), red);
        icons.vela_toplevel_icon_v1_named(first, {}, 1);
        QCOMPARE(icons.key({ first }, unknown, {}), emptyKey);
        QCOMPARE(draw(first, unknown), QColor(Qt::gray));

        // Explicit Wayland icons take precedence over a valid launcher,
        // app_id and Steam icon. Newer legacy windows cannot hide one.
        send(Qt::blue, 1, unknown, 1);
        QCOMPARE(draw(first, steam, m_icon), QColor(Qt::blue));
        QCOMPARE(draw(first, action), QColor(Qt::blue));
        QCOMPARE(draw(first, steam), QColor(Qt::blue));
        icons.vela_toplevel_icon_v1_named(second, action, 0);
        QCOMPARE(group(), QColor(Qt::blue));
        icons.vela_toplevel_icon_v1_named(second, action, 1);
        QCOMPARE(group(), red);
        QCOMPARE(draw(second, steam), red);
        icons.vela_toplevel_icon_v1_named(second, unknown, 1);
        QCOMPARE(group(), QColor(Qt::blue));
        QCOMPARE(draw(second, steam), QColor(Qt::green));
        icons.vela_toplevel_icon_v1_named(first, {}, 1);
        QCOMPARE(draw(first, steam, m_icon), red);
        QCOMPARE(draw(first, steam), QColor(Qt::green));
        QCOMPARE(icons.key({ first }, unknown, {}), emptyKey);

        // A client cannot supply an absolute path or a list of icon names.
        icons.vela_toplevel_icon_v1_named(first, m_icon, 1);
        QCOMPARE(draw(first, m_icon), QColor(Qt::gray));
        icons.vela_toplevel_icon_v1_named(first, unknown + u'|' + action, 1);
        QCOMPARE(draw(first, unknown), QColor(Qt::gray));
        send(Qt::blue);
        send(Qt::yellow, 2); // short fd, discard the previous pixels too
        QCOMPARE(draw(first, unknown), QColor(Qt::gray));
        send(Qt::yellow, 129, action);
        QCOMPARE(draw(first, unknown), red);
    }

    void prefixes()
    {
        const QColor own(200, 30, 30);
        QCOMPARE(drawn(QString()), own);
        QCOMPARE(drawn(QStringLiteral("l/")), own);
        QCOMPARE(drawn(QStringLiteral("d/")), own);
        QCOMPARE(drawn(QStringLiteral("w/")), QColor(Qt::white));
        QCOMPARE(drawn(QStringLiteral("t102030/")), QColor(0x10, 0x20, 0x30));
        QCOMPARE(drawn(QStringLiteral("v4/d/t102030/")), QColor(0x10, 0x20, 0x30));
        QCOMPARE(drawn(QStringLiteral("v5/l/t2255ee/")), QColor(0x22, 0x55, 0xee));
        QCOMPARE(drawn(QStringLiteral("tffffff/")), QColor(Qt::white));
    }

    // Not a color: the whole address is a name, which no theme has, so the
    // fallback drawing (or nothing) comes, never a tinted one.
    void notAColor()
    {
        QVERIFY(drawn(QStringLiteral("tzzzzzz/")) != QColor(0x10, 0x20, 0x30));
    }

    void xdgThemesWithoutAPlatformPlugin()
    {
        const auto originalPaths = QIcon::themeSearchPaths();
        const auto originalTheme = QIcon::themeName();
        const auto originalData = qgetenv("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            QIcon::setThemeSearchPaths(originalPaths);
            QIcon::setThemeName(originalTheme);
            if (originalData.isNull()) qunsetenv("XDG_DATA_HOME");
            else qputenv("XDG_DATA_HOME", originalData);
        });
        const QString data = m_dir.filePath(QStringLiteral("data"));
        for (const QString& name : { QStringLiteral("vela-test-icons"), QStringLiteral("vela-test-icons-dark") }) {
            writeTheme(name);
        }
        QFile::remove(kdeglobals());
        qputenv("XDG_DATA_HOME", data.toUtf8());
        QIcon::setThemeSearchPaths({ QStringLiteral(":/icons") });
        QIcon::setThemeName(QStringLiteral("vela-test-icons"));
        QVERIFY(QIcon::fromTheme(QStringLiteral("vela-test-action")).isNull());
        for (bool light : { false, true }) {
            applyIconTheme(light);
            QCOMPARE(QIcon::themeName(), light ? QStringLiteral("vela-test-icons") : QStringLiteral("vela-test-icons-dark"));
            QVERIFY(QIcon::themeSearchPaths().contains(QStringLiteral(":/icons")));
            IconProvider provider;
            const auto pixmap = provider.requestPixmap(QStringLiteral("vela-test-action"), nullptr, QSize(16, 16));
            QVERIFY(!pixmap.isNull());
            QCOMPARE(pixmap.toImage().pixelColor(8, 8), QColor(200, 30, 30));
        }
    }

    // "a|b|c": the first name the theme has, not one QIcon::fromTheme would
    // find by shortening it ("vela-test-action-020" has "vela-test-action"
    // inside it); none of them: the last, as a single name would be.
    void firstNameTheThemeHas()
    {
        const auto originalPaths = QIcon::themeSearchPaths();
        const auto originalTheme = QIcon::themeName();
        const auto restore = qScopeGuard([&] {
            QIcon::setThemeSearchPaths(originalPaths);
            QIcon::setThemeName(originalTheme);
        });
        const QString theme = QStringLiteral("vela-list-icons");
        writeTheme(theme);
        writeIcon(theme, QStringLiteral("vela-test-level"), QColor(30, 200, 30));
        QIcon::setThemeSearchPaths({ m_dir.filePath(QStringLiteral("data/icons")) });
        QIcon::setThemeName(theme);

        const QColor red(200, 30, 30), green(30, 200, 30);
        QCOMPARE(
            firstThemeIcon(QStringLiteral("vela-test-action-020|vela-test-level")), QStringLiteral("vela-test-level"));
        QCOMPARE(firstThemeIcon(QStringLiteral("vela-test-level|vela-test-action")), QStringLiteral("vela-test-level"));
        QCOMPARE(
            firstThemeIcon(QStringLiteral("vela-none|vela-test-action-020")), QStringLiteral("vela-test-action-020"));
        QCOMPARE(firstThemeIcon(QStringLiteral("|")), QString());
        IconProvider provider;
        // As Icon.qml asks: the prefix, then the names encoded.
        auto drawnName = [&](const QString& prefix, const QString& names) {
            const QString id = prefix + QString::fromLatin1(QUrl::toPercentEncoding(names));
            const QImage image = provider.requestPixmap(id, nullptr, QSize(16, 16)).toImage();
            return image.isNull() ? QColor() : image.pixelColor(8, 8);
        };
        QCOMPARE(drawnName(QString(), QStringLiteral("vela-test-action-020|vela-test-level")), green);
        QCOMPARE(drawnName(QStringLiteral("v3/d/"), QStringLiteral("vela-none|vela-test-action")), red);
        QCOMPARE(drawnName(QStringLiteral("w/"), QStringLiteral("vela-none|vela-test-level")), QColor(Qt::white));
    }

    // The battery at its charge, by tens to the nearest: Breeze's names,
    // Adwaita's, then the freedesktop ones at UPower's thresholds.
    void batteryNames()
    {
        using vela::battery::iconName;
        QCOMPARE(iconName(22, false), QStringLiteral("battery-020|battery-level-20-symbolic|battery-low"));
        QCOMPARE(iconName(22, true),
            QStringLiteral("battery-020-charging|battery-level-20-charging-symbolic|battery-low-charging"));
        QCOMPARE(iconName(4, false), QStringLiteral("battery-000|battery-level-0-symbolic|battery-caution"));
        QCOMPARE(iconName(5, false), QStringLiteral("battery-010|battery-level-10-symbolic|battery-caution"));
        QCOMPARE(iconName(45, false), QStringLiteral("battery-050|battery-level-50-symbolic|battery-good"));
        QCOMPARE(iconName(94, false), QStringLiteral("battery-090|battery-level-90-symbolic|battery-full"));
        QCOMPARE(iconName(95, false), QStringLiteral("battery-100|battery-level-100-symbolic|battery-full"));
        QCOMPARE(iconName(100, true),
            QStringLiteral("battery-100-charging|battery-level-100-charged-symbolic|battery-full-charging"));
        QCOMPARE(iconName(-1, false), iconName(0, false));
        QCOMPARE(iconName(130, false), iconName(100, false));
    }

    // The theme chosen in Settings ([Icons] Theme) wins over the platform's,
    // and is read again at every call: no restart.
    void configuredThemeIsReadAgain()
    {
        const auto originalTheme = QIcon::themeName();
        const auto originalData = qgetenv("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            QIcon::setThemeName(originalTheme);
            QFile::remove(kdeglobals());
            if (originalData.isNull())
                qunsetenv("XDG_DATA_HOME");
            else
                qputenv("XDG_DATA_HOME", originalData);
        });
        for (const QString& name : { QStringLiteral("vela-chosen"), QStringLiteral("vela-chosen-dark"),
                 QStringLiteral("vela-other"), QStringLiteral("vela-other-dark") }) {
            writeTheme(name);
        }
        qputenv("XDG_DATA_HOME", m_dir.filePath(QStringLiteral("data")).toUtf8());
        QIcon::setThemeName(QStringLiteral("vela-other"));
        QVERIFY(vela::kde::write(
            kdeglobals(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("vela-chosen") } }));
        applyIconTheme(false);
        QCOMPARE(QIcon::themeName(), QStringLiteral("vela-chosen-dark"));
        applyIconTheme(true);
        QCOMPARE(QIcon::themeName(), QStringLiteral("vela-chosen"));
        QVERIFY(vela::kde::write(
            kdeglobals(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("vela-other") } }));
        applyIconTheme(true);
        QCOMPARE(QIcon::themeName(), QStringLiteral("vela-other"));
        // The variant is Vela's own: the choice stays as it was written.
        applyIconTheme(false);
        QCOMPARE(QIcon::themeName(), QStringLiteral("vela-other-dark"));
        QCOMPARE(vela::kde::read(kdeglobals(), QStringLiteral("Icons"), QStringLiteral("Theme")),
            QStringLiteral("vela-other"));
    }

    // Without a choice in kdeglobals the theme is the platform's, not the
    // variant Vela itself gave QIcon: switching the mode, then reading the
    // theme again (as every reload of the shell does), finds the same theme,
    // so nothing looks like a new icon theme.
    void platformThemeIsNotVelasVariant()
    {
        const auto originalTheme = QIcon::themeName();
        const auto originalData = qgetenv("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            QIcon::setThemeName(originalTheme);
            if (originalData.isNull())
                qunsetenv("XDG_DATA_HOME");
            else
                qputenv("XDG_DATA_HOME", originalData);
        });
        for (const QString& name : { QStringLiteral("vela-other"), QStringLiteral("vela-other-dark") }) {
            writeTheme(name);
        }
        qputenv("XDG_DATA_HOME", m_dir.filePath(QStringLiteral("data")).toUtf8());
        QFile::remove(kdeglobals());
        QIcon::setThemeName(QStringLiteral("vela-other")); // the platform's
        QCOMPARE(configuredIconTheme(), QStringLiteral("vela-other"));
        applyIconTheme(false);
        QCOMPARE(QIcon::themeName(), QStringLiteral("vela-other-dark"));
        QCOMPARE(configuredIconTheme(), QStringLiteral("vela-other"));
        applyIconTheme(true);
        QCOMPARE(QIcon::themeName(), QStringLiteral("vela-other"));
        QCOMPARE(configuredIconTheme(), QStringLiteral("vela-other"));
        applyIconTheme(false);
        QCOMPARE(configuredIconTheme(), QStringLiteral("vela-other"));
        // A saved choice from the start: the platform's is remembered
        // anyway, for the system's default after it.
        QIcon::setThemeName(QStringLiteral("vela-fresh-platform"));
        vela::icons::themeSetByVela() = QString(); // as in a new process
        QVERIFY(vela::kde::write(
            kdeglobals(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("vela-chosen") } }));
        writeTheme(QStringLiteral("vela-chosen"));
        applyIconTheme(true);
        QCOMPARE(QIcon::themeName(), QStringLiteral("vela-chosen"));
        QVERIFY(vela::kde::write(kdeglobals(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), std::nullopt } }));
        QCOMPARE(configuredIconTheme(), QStringLiteral("vela-fresh-platform"));
        // A theme someone else sets afterwards is the platform's again.
        QIcon::setThemeName(QStringLiteral("hicolor"));
        qputenv("VELA_ICON_THEME", "vela-fallback");
        QCOMPARE(configuredIconTheme(), QStringLiteral("vela-fallback"));
        qunsetenv("VELA_ICON_THEME");
    }

    // hicolor chosen in Settings stays hicolor; hicolor only because the
    // platform has nothing better falls back to VELA_ICON_THEME.
    void hicolorChosenOrNot()
    {
        const auto originalTheme = QIcon::themeName();
        const auto restore = qScopeGuard([&] {
            QIcon::setThemeName(originalTheme);
            QFile::remove(kdeglobals());
            qunsetenv("VELA_ICON_THEME");
        });
        qputenv("VELA_ICON_THEME", "vela-fallback");
        QIcon::setThemeName(QStringLiteral("hicolor"));
        QFile::remove(kdeglobals());
        QCOMPARE(configuredIconTheme(), QStringLiteral("vela-fallback"));
        QVERIFY(vela::kde::write(kdeglobals(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), QString() } }));
        QCOMPARE(configuredIconTheme(), QStringLiteral("vela-fallback"));
        QVERIFY(vela::kde::write(
            kdeglobals(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("hicolor") } }));
        QCOMPARE(configuredIconTheme(), QStringLiteral("hicolor"));
        applyIconTheme(false);
        QCOMPARE(QIcon::themeName(), QStringLiteral("hicolor"));
    }

    // Without QT_QPA_PLATFORMTHEME the platform's theme is only what Qt made
    // of XDG_CURRENT_DESKTOP, Adwaita for Vela:GNOME (issue #431): it doesn't
    // count. A platform theme that was asked for does, a saved choice always.
    void platformThemeCountsOnlyWhenAskedFor()
    {
        const auto originalTheme = QIcon::themeName();
        const auto originalPlatform = qgetenv("QT_QPA_PLATFORMTHEME");
        const auto restore = qScopeGuard([&] {
            QIcon::setThemeName(originalTheme);
            QFile::remove(kdeglobals());
            qunsetenv("VELA_ICON_THEME");
            if (originalPlatform.isNull())
                qunsetenv("QT_QPA_PLATFORMTHEME");
            else
                qputenv("QT_QPA_PLATFORMTHEME", originalPlatform);
        });
        QFile::remove(kdeglobals());
        QIcon::setThemeName(QStringLiteral("vela-gnome"));
        qputenv("QT_QPA_PLATFORMTHEME", "gtk3");
        QCOMPARE(configuredIconTheme(), QStringLiteral("vela-gnome"));
        QCOMPARE(defaultIconTheme(), QStringLiteral("vela-gnome"));
        qunsetenv("QT_QPA_PLATFORMTHEME");
        QCOMPARE(configuredIconTheme(), QStringLiteral("breeze-dark"));
        QCOMPARE(defaultIconTheme(), QStringLiteral("breeze-dark"));
        qputenv("VELA_ICON_THEME", "vela-fallback");
        QCOMPARE(configuredIconTheme(), QStringLiteral("vela-fallback"));
        QVERIFY(vela::kde::write(
            kdeglobals(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("vela-gnome") } }));
        QCOMPARE(configuredIconTheme(), QStringLiteral("vela-gnome"));
    }

    // An icon the theme lacks is Breeze's, in the address's mode, not the
    // generic one. Only that: the theme's own icons stay, a list still takes
    // the name the theme has, and QIcon doesn't find Breeze's afterwards.
    void missingIconsComeFromBreeze()
    {
        const auto originalPaths = QIcon::themeSearchPaths();
        const auto originalTheme = QIcon::themeName();
        const auto originalFallback = QIcon::fallbackThemeName();
        const auto originalData = qgetenv("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            QFile::remove(kdeglobals());
            QIcon::setThemeSearchPaths(originalPaths);
            QIcon::setFallbackThemeName(originalFallback);
            QIcon::setThemeName(originalTheme);
            if (originalData.isNull())
                qunsetenv("XDG_DATA_HOME");
            else
                qputenv("XDG_DATA_HOME", originalData);
        });
        qputenv("XDG_DATA_HOME", m_dir.filePath(QStringLiteral("data")).toUtf8());
        const QString chosen = QStringLiteral("vela-sparse");
        const QString missing = QStringLiteral("velamissing"), own = QStringLiteral("velaown");
        const QString generic = QStringLiteral("application-x-executable");
        const QColor themes(30, 30, 200), light(30, 200, 30), dark(200, 200, 30), executable(200, 30, 200);
        for (const QString& name : { chosen, QStringLiteral("breeze"), QStringLiteral("breeze-dark") }) {
            writeTheme(name);
        }
        writeIcon(chosen, own, themes);
        writeIcon(chosen, generic, executable);
        for (const auto& [theme, color] :
            { std::pair(QStringLiteral("breeze"), light), std::pair(QStringLiteral("breeze-dark"), dark) }) {
            writeIcon(theme, missing, color);
            writeIcon(theme, own, color);
        }
        QVERIFY(vela::kde::write(kdeglobals(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), chosen } }));
        writeIcon(QStringLiteral("breeze"), QStringLiteral("velainherited"), light);
        QIcon::setThemeSearchPaths({ m_dir.filePath(QStringLiteral("data/icons")) });
        QIcon::setFallbackThemeName(QStringLiteral("hicolor")); // as the apps do

        IconProvider provider;
        QString mode;
        auto color = [&](const QString& names) {
            const QString id = QStringLiteral("v1/") + mode + QString::fromLatin1(QUrl::toPercentEncoding(names));
            const QImage image = provider.requestPixmap(id, nullptr, QSize(16, 16)).toImage();
            return image.isNull() ? QColor() : image.pixelColor(8, 8);
        };
        for (const bool lightMode : { false, true, false }) {
            applyIconTheme(lightMode);
            mode = lightMode ? QStringLiteral("l/") : QStringLiteral("d/");
            QCOMPARE(QIcon::themeName(), chosen);
            QCOMPARE(color(missing), lightMode ? light : dark);
            QCOMPARE(color(own), themes);
            QCOMPARE(color(missing + u'|' + own), themes);
            // One name and an empty one: that name, not "velaown|".
            QCOMPARE(color(own + u'|'), themes);
            QCOMPARE(color(u'|' + own), themes);
            QCOMPARE(color(missing + u'|'), lightMode ? light : dark);
            QCOMPARE(color(QStringLiteral("|")), executable);
            // None of a list in the theme: the first one Breeze has.
            QCOMPARE(color(missing + QStringLiteral("|velanowhere")), lightMode ? light : dark);
            // Breeze Dark inherits Breeze.
            QCOMPARE(color(QStringLiteral("velainherited")), light);
            QCOMPARE(color(QStringLiteral("velanowhere")), executable);
            QCOMPARE(QIcon::fallbackThemeName(), QStringLiteral("hicolor"));
            QVERIFY(!QIcon::hasThemeIcon(missing));
        }
    }

    // "fileicon" (designSize 32) at sizes the theme has no drawing of: the
    // colored drawing larger than it, scaled down, never the nearest one in
    // pixels, which is a monochrome HiDPI copy of a small size, as in Breeze
    // (issue #336: 22@2x is 44 pixels, nearer to 40 than 32 and 48 are).
    // The same from Breeze, for a theme without the icon.
    void fileIconsBetweenSizesAreColored_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("chosen");
        QTest::newRow("the theme's") << "vela-hidpi-places" << "vela-hidpi-places";
        QTest::newRow("Breeze's") << "breeze-dark" << "vela-without-places";
    }

    void fileIconsBetweenSizesAreColored()
    {
        QFETCH(const QString, name);
        QFETCH(const QString, chosen);
        QTemporaryDir data;
        const auto originalPaths = QIcon::themeSearchPaths();
        const auto originalTheme = QIcon::themeName();
        const auto originalData = qgetenv("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            QIcon::setThemeSearchPaths(originalPaths);
            QIcon::setThemeName(originalTheme);
            if (originalData.isNull())
                qunsetenv("XDG_DATA_HOME");
            else
                qputenv("XDG_DATA_HOME", originalData);
        });
        qputenv("XDG_DATA_HOME", data.path().toUtf8());
        const QString theme = data.filePath(QStringLiteral("icons/") + name);
        struct Directory {
            const char* path = nullptr;
            int size = 0;
            int scale = 1;
            QColor color;
        };
        const QColor small(Qt::white), colored32(30, 30, 200), colored48(30, 200, 30);
        const Directory directories[] {
            { "places/16", 16, 1, small },
            { "places/16@2x", 16, 2, small },
            { "places/22", 22, 1, small },
            { "places/22@2x", 22, 2, small },
            { "places/32", 32, 1, colored32 },
            { "places/48", 48, 1, colored48 },
        };
        QByteArray index = "[Icon Theme]\nName=Vela HiDPI places\nDirectories=";
        for (const Directory& directory : directories) {
            index += QByteArray(directory.path) + ',';
        }
        index += '\n';
        for (const Directory& directory : directories) {
            index += QByteArray("[") + directory.path + "]\nSize=" + QByteArray::number(directory.size)
                + "\nScale=" + QByteArray::number(directory.scale) + "\nType=Fixed\nContext=Places\n";
            const QString folder = theme + u'/' + QLatin1String(directory.path);
            QVERIFY(QDir().mkpath(folder));
            const int pixels = directory.size * directory.scale;
            QImage image(pixels, pixels, QImage::Format_ARGB32);
            image.fill(directory.color);
            QVERIFY(image.save(folder + QStringLiteral("/vela-test-folder.png")));
        }
        QFile file(theme + QStringLiteral("/index.theme"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(index);
        file.close();
        QIcon::setThemeSearchPaths({ data.filePath(QStringLiteral("icons")) });
        QIcon::setThemeName(chosen);

        IconProvider provider(32);
        auto drawnAt = [&](int pixels) {
            QSize size;
            const QImage image =
                provider.requestPixmap(QStringLiteral("v1/d/vela-test-folder"), &size, QSize(pixels, pixels)).toImage();
            return std::pair { size, image.isNull() ? QColor() : image.pixelColor(pixels / 2, pixels / 2) };
        };
        // 36 and 40: 32 at 112.5% and 125%; 44: 22@2x itself in pixels.
        for (const int pixels : { 33, 36, 40, 44, 47 }) {
            QCOMPARE(drawnAt(pixels), std::pair(QSize(pixels, pixels), colored48));
        }
        QCOMPARE(drawnAt(48), std::pair(QSize(48, 48), colored48));
        QCOMPARE(drawnAt(32), std::pair(QSize(32, 32), colored32));
        // Below the design size: the 32 scaled down, as before.
        QCOMPARE(drawnAt(16), std::pair(QSize(16, 16), colored32));
        QCOMPARE(drawnAt(20), std::pair(QSize(20, 20), colored32));
        // Larger than the theme's largest: its largest, as QIcon gives it.
        QCOMPARE(drawnAt(64).second, colored48);
        // "icon" (command icons) keeps the theme's own choice: at 40 the
        // nearest in pixels, monochrome.
        IconProvider commands;
        const QImage command =
            commands.requestPixmap(QStringLiteral("d/vela-test-folder"), nullptr, QSize(40, 40)).toImage();
        QCOMPARE(command.pixelColor(command.width() / 2, command.height() / 2), small);
    }

    // Of Breeze's drawings good for a size, the one made at it: before one
    // that scales to it, and before the HiDPI copy of a smaller one.
    void breezeDrawingForTheSize()
    {
        const QTemporaryDir data;
        const auto originalData = qgetenv("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            if (originalData.isNull())
                qunsetenv("XDG_DATA_HOME");
            else
                qputenv("XDG_DATA_HOME", originalData);
        });
        qputenv("XDG_DATA_HOME", data.path().toUtf8());
        const QString theme = data.filePath(QStringLiteral("icons/breeze"));
        for (const char* directory : { "a/16", "a/16@2x", "a/32", "a/48" }) {
            const QString path = theme + u'/' + QLatin1String(directory);
            QVERIFY(QDir().mkpath(path));
            QFile drawing(path + QStringLiteral("/vela-sized.svg"));
            QVERIFY(drawing.open(QIODevice::WriteOnly));
        }
        QFile index(theme + QStringLiteral("/index.theme"));
        QVERIFY(index.open(QIODevice::WriteOnly));
        index.write("[Icon Theme]\nName=Breeze\nDirectories=a/16,a/32,a/48\nScaledDirectories=a/16@2x\n"
                    "[a/16]\nSize=16\nType=Fixed\n[a/16@2x]\nSize=16\nScale=2\nType=Fixed\n"
                    "[a/32]\nSize=32\nType=Scalable\nMinSize=32\nMaxSize=256\n"
                    "[a/48]\nSize=48\nType=Scalable\nMinSize=48\nMaxSize=256\n");
        index.close();
        const auto directory = [&](int pixels, bool colored = false) {
            const QString file = vela::icons::breezeIcon({ QStringLiteral("vela-sized") }, pixels, true, colored);
            return QFileInfo(file).path().mid(theme.size() + 1);
        };
        QCOMPARE(directory(16), QStringLiteral("a/16"));
        QCOMPARE(directory(20), QStringLiteral("a/16"));
        QCOMPARE(directory(32), QStringLiteral("a/32"));
        QCOMPARE(directory(40), QStringLiteral("a/32"));
        QCOMPARE(directory(48), QStringLiteral("a/48"));
        QCOMPARE(directory(96), QStringLiteral("a/48"));
        // Colored: the next larger one, not the nearest or one that scales.
        QCOMPARE(directory(20, true), QStringLiteral("a/32"));
        QCOMPARE(directory(32, true), QStringLiteral("a/32"));
        QCOMPARE(directory(40, true), QStringLiteral("a/48"));
        QCOMPARE(directory(96, true), QStringLiteral("a/48"));
        // A name is a name, never a path out of the theme.
        QCOMPARE(vela::icons::breezeIcon({ QStringLiteral("../16/vela-sized") }, 16, true, false), QString());
    }

    // The keys of a directory in index.theme come in any order: the same sizes
    // are read, and the same drawing is chosen.
    void breezeDirectoryKeysInAnyOrder()
    {
        const QTemporaryDir data;
        const auto originalData = qgetenv("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            if (originalData.isNull())
                qunsetenv("XDG_DATA_HOME");
            else
                qputenv("XDG_DATA_HOME", originalData);
        });
        QByteArrayList keys { "MaxSize=512\n", "MinSize=8\n", "Size=16\n", "Type=Scalable\n" }; // sorted
        int order = 0;
        do {
            const QByteArray written = keys.join();
            // A folder of its own each time: the index is read once.
            const QString root = data.filePath(QString::number(order++));
            qputenv("XDG_DATA_HOME", root.toUtf8());
            const QString theme = root + QStringLiteral("/icons/breeze");
            for (const char* directory : { "scalable", "fixed" }) {
                const QString path = theme + u'/' + QLatin1String(directory);
                QVERIFY(QDir().mkpath(path));
                QFile drawing(path + QStringLiteral("/vela-ordered.svg"));
                QVERIFY(drawing.open(QIODevice::WriteOnly));
            }
            QFile index(theme + QStringLiteral("/index.theme"));
            QVERIFY(index.open(QIODevice::WriteOnly));
            // Without bounds they're the size; a fixed directory has none.
            index.write("[Icon Theme]\nName=Breeze\n[scalable]\n" + written
                + "[plain]\nType=Scalable\nSize=22\n[fixed]\nMinSize=8\nMaxSize=512\nSize=48\nType=Fixed\n");
            index.close();

            const QList<vela::icons::IconDirectory> read = vela::icons::readIconDirectories(theme);
            QCOMPARE(read.size(), 3);
            const auto sizes = [&](int i) { return QList<int> { read[i].size, read[i].smallest, read[i].largest }; };
            QVERIFY2(sizes(0) == QList<int>({ 16, 8, 512 }), written.constData());
            QCOMPARE(sizes(1), QList<int>({ 22, 22, 22 }));
            QCOMPARE(sizes(2), QList<int>({ 48, 48, 48 }));
            QCOMPARE(vela::icons::breezeIcon({ QStringLiteral("vela-ordered") }, 64, true, false),
                theme + QStringLiteral("/scalable/vela-ordered.svg"));
        } while (std::next_permutation(keys.begin(), keys.end()));
        QCOMPARE(order, 24);
    }

    // Settings offers the themes in ~/.icons too: QIcon must find them.
    void legacyHomeIcons()
    {
        const auto originalPaths = QIcon::themeSearchPaths();
        const auto restore = qScopeGuard([&] { QIcon::setThemeSearchPaths(originalPaths); });
        QIcon::setThemeSearchPaths({ QStringLiteral(":/icons") });
        applyIconTheme(false);
        applyIconTheme(true);
        const QStringList paths = QIcon::themeSearchPaths();
        QCOMPARE(paths.count(QDir::homePath() + QStringLiteral("/.icons")), 1);
        QCOMPARE(paths.constFirst(), QStringLiteral(":/icons"));
    }
};

QTEST_MAIN(IconProviderTest)
#include "iconprovider.moc"
