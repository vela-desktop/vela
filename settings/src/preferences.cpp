// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "processlaunch.h"
#include "preferences.h"

#include "keyboardlayouts.h"
#include "language.h"

#include "../../common/privatefile.h"
#include "../../lock/background.h"

extern "C" {
#include "color.h"
#include "cursor_size.h"
#include "legacy_names.h"
#include "touch_config.h"
}

#include "batterysettings.h"
#include "powerpolicy.h"
#include "../../common/configlock.h"
#include "dates.h"
#include "iconprovider.h"
#include "kdeconfig.h"
#include "systemfont.h"
#include "themefile.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDir>
#include <QTime>
#include <QJsonObject>
#include <QJsonDocument>
#include <QIcon>
#include <QImageReader>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QLocalSocket>
#include <QLockFile>
#include <QProcess>
#include <QPromise>
#include <QSaveFile>
#include <QScopeGuard>
#include <QDateTime>
#include <QSettings>
#include <QStandardPaths>
#include <QTextStream>
#include <QThreadPool>
#include <QtEndian>

#include <optional>
#include <QTemporaryFile>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <memory>

namespace {

QSettings shellSettings()
{
    return QSettings(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
}

// QSettings caches by size and modification time. Parse a private copy
// of the bytes under the writer lock for both ends of a delayed edit.
// The same copy keeps a failed save out of the shared QSettings cache.
struct ShellSnapshot {
    explicit ShellSnapshot(const QString& path)
        : source(path)
        , lock(path + QStringLiteral(".lock"))
    {
    }

    bool open()
    {
        // Never wait on a busy writer on the GUI thread.
        if (!QDir().mkpath(QFileInfo(source).absolutePath()) || !lock.tryLock()) {
            return false;
        }
        QByteArray original;
        if (source.exists()) {
            if (!source.open(QIODevice::ReadOnly)) {
                return false;
            }
            original = source.readAll();
            if (source.error() != QFileDevice::NoError) {
                return false;
            }
            source.close();
        }
        originalSize = original.size();
        if (!temporary.open() || temporary.write(original) != originalSize || !temporary.flush()) {
            return false;
        }
        temporary.close();
        return true;
    }

    QFile source;
    QLockFile lock;
    QTemporaryFile temporary { QDir::tempPath() + QStringLiteral("/vela-settings-XXXXXX.ini") };
    qsizetype originalSize = 0;
};

// An invalid QVariant means the override is absent. An empty optional
// means that we could not establish a safe baseline for the edit.
std::optional<QVariant> savedLockWallpaper()
{
    ShellSnapshot snapshot(shellSettings().fileName());
    if (!snapshot.open()) {
        return std::nullopt;
    }
    QSettings staged(snapshot.temporary.fileName(), QSettings::IniFormat);
    const auto value = staged.value(QStringLiteral("lock/wallpaper"));
    if (staged.status() != QSettings::NoError) {
        return std::nullopt;
    }
    return value;
}

// An explicit empty override follows the desktop. When the override was
// removed, read QSettings' fallback layers without consulting the stale
// application file again.
QString effectiveLockWallpaper(const QVariant& value)
{
    if (value.isValid()) {
        return value.toString();
    }
    const auto key = QStringLiteral("lock/wallpaper");
    QSettings organization(QSettings::UserScope, QStringLiteral("Vela"));
    organization.setFallbacksEnabled(false);
    if (organization.contains(key)) {
        return organization.value(key).toString();
    }
    QSettings system(QSettings::SystemScope, QStringLiteral("Vela"), QStringLiteral("vela-shell"));
    return system.value(key).toString();
}

QString compositorConfigPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/vela/vela.conf");
}

// KDE's files, read as their cascade (vela::kde::readConfig()) and written
// in the user's directory.
constexpr QLatin1StringView kdeglobals("kdeglobals");
constexpr QLatin1StringView kcminputrc("kcminputrc");

// A theme's directory name as Settings may offer it (it is written to
// KDE's files): no control characters.
bool usableThemeName(const QString& name)
{
    return !name.isEmpty() && std::none_of(name.cbegin(), name.cend(), [](QChar ch) {
        const ushort value = ch.unicode();
        return value < 32 || (value >= 127 && value <= 159);
    });
}

// Where icon and cursor themes are installed, most important first: ~/.icons
// (the legacy place, which applyIconTheme() searches too) and the XDG data
// directories' icons/.
QStringList themeRoots()
{
    QStringList roots { QDir::homePath() + QStringLiteral("/.icons") };
    const QStringList data = QStandardPaths::standardLocations(QStandardPaths::GenericDataLocation);
    for (const QString& location : data) {
        roots.append(location + QStringLiteral("/icons"));
    }
    return roots;
}

// "breeze" for "breeze-dark" when Breeze is installed too: Vela's apps show
// the mode's variant of either (applyIconTheme()), so the list offers one.
QString plainVariant(const QString& theme, const QStringList& installed)
{
    if (theme.endsWith(QLatin1String("-dark")) && installed.contains(theme.chopped(5))) {
        return theme.chopped(5);
    }
    return theme;
}

// The value of a choice list (QML's Choice: { text, value }).
QVariantMap choice(const QString& text, const QString& value)
{
    return { { QStringLiteral("text"), text }, { QStringLiteral("value"), value } };
}

// The theme's size nearest to `size`; halfway between two, the smaller, as
// wlroots chooses in a theme that lists its sizes from the smallest.
int nearestIn(const QList<int>& sizes, int size)
{
    int nearest = sizes.constFirst();
    for (const int candidate : sizes) {
        if (std::abs(candidate - size) < std::abs(nearest - size)) {
            nearest = candidate;
        }
    }
    return nearest;
}

// An icon theme has directories of icons; a cursor theme's index.theme
// (breeze_cursors) has none.
bool isIconTheme(const QString& dir)
{
    const std::optional<QString> directories = vela::kde::read(
        dir + QStringLiteral("/index.theme"), QStringLiteral("Icon Theme"), QStringLiteral("Directories"));
    return directories && !directories->trimmed().isEmpty();
}

bool hasInstalledIconTheme(const QString& dir)
{
    if (!usableThemeName(dir)) {
        return false;
    }
    const QStringList roots = themeRoots();
    for (const QString& root : roots) {
        const QString path = root + u'/' + dir;
        if (QFileInfo(path).isDir() && isIconTheme(path)) {
            return true;
        }
    }
    return false;
}

bool isCursorTheme(const QString& dir)
{
    return QFileInfo::exists(dir + QStringLiteral("/cursors/default"))
        || QFileInfo::exists(dir + QStringLiteral("/cursors/left_ptr"));
}

// The nominal sizes of a cursor theme's arrow, as the Xcursor file lists them
// (its table of contents: image chunks, their subtype the nominal size), in
// the theme or the themes it inherits. Empty when none can be read.
QList<int> cursorThemeSizes(const QString& theme, int depth = 0)
{
    const QStringList roots = themeRoots();
    for (const QString& root : roots) {
        const QString dir = root + u'/' + theme;
        for (const QString& name : { QStringLiteral("default"), QStringLiteral("left_ptr") }) {
            QFile file(dir + QStringLiteral("/cursors/") + name);
            if (!file.open(QIODevice::ReadOnly)) {
                continue;
            }
            const QByteArray header = file.read(16);
            const auto word = [](const QByteArray& bytes, qsizetype at) {
                return qFromLittleEndian<quint32>(bytes.constData() + at);
            };
            if (header.size() < 16 || !header.startsWith("Xcur")) {
                continue;
            }
            const quint32 entries = qMin<quint32>(word(header, 12), 1024);
            if (!file.seek(word(header, 4))) {
                continue;
            }
            const QByteArray toc = file.read(qint64(entries) * 12);
            QList<int> sizes;
            for (qsizetype at = 0; at + 12 <= toc.size(); at += 12) {
                const quint32 size = word(toc, at + 4);
                if (word(toc, at) == 0xfffd0002u && size >= VELA_CURSOR_SIZE_MIN && size <= VELA_CURSOR_SIZE_MAX
                    && !sizes.contains(int(size))) {
                    sizes.append(int(size));
                }
            }
            if (!sizes.isEmpty()) {
                std::sort(sizes.begin(), sizes.end());
                return sizes;
            }
        }
        // No cursors of its own ("default" naming another theme): the ones it
        // inherits.
        const std::optional<QString> inherits = vela::kde::read(
            dir + QStringLiteral("/index.theme"), QStringLiteral("Icon Theme"), QStringLiteral("Inherits"));
        if (inherits && depth < 4) {
            const QStringList parents = inherits->split(u',', Qt::SkipEmptyParts);
            for (const QString& parent : parents) {
                const QList<int> sizes = cursorThemeSizes(parent.trimmed(), depth + 1);
                if (!sizes.isEmpty()) {
                    return sizes;
                }
            }
        }
    }
    return {};
}

// The font keys KDE's font settings write, but the fixed-width one: the
// general, menu, toolbar and smallest readable fonts, and [WM] activeFont,
// the title bars' (the compositor reads it too, compositor/src/text.c).
const QList<QPair<QString, QString>>& fontKeys()
{
    static const QList<QPair<QString, QString>> keys {
        { QStringLiteral("General"), QStringLiteral("font") },
        { QStringLiteral("General"), QStringLiteral("menuFont") },
        { QStringLiteral("General"), QStringLiteral("toolBarFont") },
        { QStringLiteral("General"), QStringLiteral("smallestReadableFont") },
        { QStringLiteral("WM"), QStringLiteral("activeFont") },
    };
    return keys;
}

// A font as KDE writes it ("Noto Sans,10,-1,5,400,0,0,0,0,0"), or nullopt.
std::optional<QFont> kdeFont(const QString& group, const QString& key)
{
    const std::optional<QString> value = vela::kde::readConfig(kdeglobals, group, key);
    QFont font;
    if (!value || !font.fromString(*value)) {
        return std::nullopt;
    }
    return font;
}

// The cursor for the session's other apps, as Plasma's cursor settings
// share it: D-Bus and systemd start apps (portals, autostart) with
// XCURSOR_THEME and XCURSOR_SIZE, and GTK 3 reads its cursor from GNOME's
// org.gnome.desktop.interface (docs/system-appearance.md §6). Only in Vela's
// own session, which the session hook marks for its display: never a
// test's, a nested Vela's or another desktop's.
void shareCursor(const QString& theme, int size)
{
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    const QString display = qEnvironmentVariable("WAYLAND_DISPLAY");
    if (runtime.isEmpty() || display.isEmpty()
        || !QFileInfo::exists(runtime + QStringLiteral("/vela-session-") + display)) {
        return;
    }
    const QString pixels = QString::number(size);
    QDBusConnection bus = QDBusConnection::sessionBus();
    qDBusRegisterMetaType<QMap<QString, QString>>();
    QDBusMessage activation =
        QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.DBus"), QStringLiteral("/org/freedesktop/DBus"),
            QStringLiteral("org.freedesktop.DBus"), QStringLiteral("UpdateActivationEnvironment"));
    activation << QVariant::fromValue(QMap<QString, QString> {
        { QStringLiteral("XCURSOR_THEME"), theme }, { QStringLiteral("XCURSOR_SIZE"), pixels } });
    bus.call(activation, QDBus::NoBlock);
    QDBusMessage systemd = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.systemd1"),
        QStringLiteral("/org/freedesktop/systemd1"), QStringLiteral("org.freedesktop.systemd1.Manager"),
        QStringLiteral("SetEnvironment"));
    systemd << QStringList { QStringLiteral("XCURSOR_THEME=") + theme, QStringLiteral("XCURSOR_SIZE=") + pixels };
    bus.call(systemd, QDBus::NoBlock);
    if (!QStandardPaths::findExecutable(QStringLiteral("gsettings")).isEmpty()) {
        const QString schema = QStringLiteral("org.gnome.desktop.interface");
        vela::process::startDetached(
            QStringLiteral("gsettings"), { QStringLiteral("set"), schema, QStringLiteral("cursor-theme"), theme });
        vela::process::startDetached(
            QStringLiteral("gsettings"), { QStringLiteral("set"), schema, QStringLiteral("cursor-size"), pixels });
    }
}

} // namespace

void sendToCompositor(const QByteArray& command)
{
    const QString runtimeDir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    const QString display = qEnvironmentVariable("WAYLAND_DISPLAY", QStringLiteral("wayland-0"));
    QLocalSocket socket;
    socket.connectToServer(runtimeDir + QStringLiteral("/vela-") + display + QStringLiteral(".sock"));
    if (socket.waitForConnected(200)) {
        socket.write(command + '\n');
        socket.waitForBytesWritten(200);
    }
}

Preferences::Preferences(QObject* parent, WatchMode watchMode)
    : QObject(parent)
{
    reload();
    const auto debounce = [this](QFileSystemWatcher& watcher, QTimer& timer, auto reloadFiles) {
        timer.setSingleShot(true);
        timer.setInterval(150);
        connect(&timer, &QTimer::timeout, this, reloadFiles);
        connect(&watcher, &QFileSystemWatcher::fileChanged, &timer, qOverload<>(&QTimer::start));
        connect(&watcher, &QFileSystemWatcher::directoryChanged, &timer, qOverload<>(&QTimer::start));
    };
    // vela.conf changes outside of here too (the shell's quick settings).
    debounce(m_watcher, m_debounce, [this] {
        watchConfig();
        reloadCompositor();
    });
    watchConfig();
    // An edit can change the list of themes without changing the selection.
    debounce(m_themesWatcher, m_themesDebounce, [this] {
        watchThemes();
        ++m_themesRevision;
        emit themesChanged();
    });
    debounce(m_kdeWatcher, m_kdeDebounce, [this] {
        watchKde();
        checkDesktopThemes();
    });
    if (watchMode == WatchMode::Eager) {
        m_distribution = vela::start::distribution();
        attachExternalWatchers();
    }
}

void Preferences::startWatching()
{
    if (m_watchingExternal) {
        return;
    }
    attachExternalWatchers();
    // A page may have resolved a theme before its files were watched.
    ++m_themesRevision;
    emit themesChanged();
}

void Preferences::attachExternalWatchers()
{
    m_watchingExternal = true;
    watchThemes();
    watchKde();
    if (m_desktopSnapshot.isEmpty()) {
        m_desktopSnapshot = desktopSnapshot();
    } else {
        checkDesktopThemes();
    }
}

void Preferences::watchKde()
{
    // Replaced by every writer (KConfig, QSaveFile): the directories too.
    QStringList paths = vela::kde::configFiles(kdeglobals);
    paths += vela::kde::configFiles(kcminputrc);
    for (const QString& path : std::as_const(paths)) {
        const QFileInfo info(path);
        if (info.exists() && !m_kdeWatcher.files().contains(path)) {
            m_kdeWatcher.addPath(path);
        }
        if (info.dir().exists() && !m_kdeWatcher.directories().contains(info.absolutePath())) {
            m_kdeWatcher.addPath(info.absolutePath());
        }
    }
}

QStringList Preferences::desktopSnapshot() const
{
    return { systemFont(), systemFontChoice(), iconTheme(), iconThemeChoice(), cursorTheme(), cursorThemeChoice(),
        QString::number(cursorSize()), cursorSizeChosen() ? QStringLiteral("chosen") : QString() };
}

void Preferences::announceDesktopThemes()
{
    m_desktopSnapshot = desktopSnapshot();
    emit desktopThemesChanged();
}

void Preferences::checkDesktopThemes()
{
    if (desktopSnapshot() != m_desktopSnapshot) {
        announceDesktopThemes();
    }
}

void Preferences::watchThemes()
{
    // The directories for files added and removed, the files for edits; an
    // editor that replaces a file drops it from the watcher, so add it again.
    // The themes' and every surface's styles'; while the user's own don't
    // exist yet, the directory above them, so that creating them is noticed.
    for (int i = 0; i < vela::themes::LayerCount; ++i) {
        const auto layer = vela::themes::Layer(i);
        for (const QString& dir : vela::themes::watchedDirectories(layer)) {
            if (!m_themesWatcher.directories().contains(dir)) {
                m_themesWatcher.addPath(dir);
            }
        }
        for (const QString& dir : vela::themes::directories(layer)) {
            for (const QString& file : QDir(dir).entryList({ QStringLiteral("*.conf") }, QDir::Files)) {
                const QString path = dir + u'/' + file;
                if (!m_themesWatcher.files().contains(path)) {
                    m_themesWatcher.addPath(path);
                }
            }
        }
    }
    // The pictures' folders too: one added shows in the galleries at once.
    for (const QString& dir : vela::themes::pictureDirectories()) {
        if (!m_themesWatcher.directories().contains(dir)) {
            m_themesWatcher.addPath(dir);
        }
    }
}

void Preferences::watchConfig()
{
    const QString path = compositorConfigPath();
    const QFileInfo info(path);
    QDir().mkpath(info.absolutePath());
    if (info.exists() && !m_watcher.files().contains(path)) {
        m_watcher.addPath(path);
    }
    if (!m_watcher.directories().contains(info.absolutePath())) {
        m_watcher.addPath(info.absolutePath());
    }
}

/** Reload persisted appearance and shell choices, normalizing absent or invalid settings. */
void Preferences::reload()
{
    QSettings settings = shellSettings();
    settings.sync();
    loadShell(settings);
    reloadCompositor();
    // KDE's files too (Settings shown again): only what changed is told.
    if (!m_desktopSnapshot.isEmpty()) {
        checkDesktopThemes();
    }
}

void Preferences::loadShell(const QSettings& settings)
{
    QString wallpaper = settings.value(QStringLiteral("appearance/wallpaper")).toString();
    if (wallpaper.isEmpty() || !QFileInfo::exists(wallpaper)) {
        wallpaper = vela::defaults::wallpaper();
    }
    const QStringList recent = settings.value(QStringLiteral("appearance/recentWallpapers")).toStringList();
    if (wallpaper != m_wallpaper || recent != m_recentWallpapers) {
        m_wallpaper = wallpaper;
        m_recentWallpapers = recent;
        emit wallpaperChanged();
    }

    QString lockWallpaper = settings.value(QStringLiteral("lock/wallpaper")).toString();
    if (m_lockWallpaperRequest && lockWallpaper != m_lockWallpaper) {
        // A refocus must not cancel the request or roll back a result
        // observed under the lock based on stale cached data.
        const auto saved = savedLockWallpaper();
        lockWallpaper = saved ? effectiveLockWallpaper(*saved) : m_lockWallpaper;
    }
    const bool media = vela::lock::mediaControlsEnabled(settings);
    if (lockWallpaper != m_lockWallpaper || media != m_lockMediaControls) {
        if (lockWallpaper != m_lockWallpaper) {
            // A newly observed choice supersedes a pending decode. Refocusing
            // Settings with the same saved picture must preserve the request.
            m_lockWallpaper = lockWallpaper;
            ++m_lockWallpaperRequest;
            setLockWallpaperState(LockWallpaperState::Idle);
        }
        m_lockMediaControls = media;
        emit lockScreenChanged();
    }

    QColor accent(settings.value(QStringLiteral("appearance/accent")).toString());
    if (!accent.isValid()) {
        accent = vela::defaults::accent();
    }
    QString source = settings.value(QStringLiteral("appearance/accentSource")).toString();
    if (source != QLatin1String("wallpaper") && source != QLatin1String("chosen")) {
        source = QStringLiteral("theme");
    }
    if (accent != m_accent || source != m_accentSource) {
        m_accent = accent;
        m_accentSource = source;
        emit accentChanged();
    }

    m_taskbar = vela::taskbar::Settings(settings);
    emit taskbarChanged();
    m_desktopIcons = settings.value(QStringLiteral("desktop/showIcons"), true).toBool();
    emit desktopChanged();
    QStringList hidden = settings.value(QStringLiteral("menus/hidden")).toStringList();
    hidden.removeAll(QString());
    if (hidden != m_hiddenMenuEntries) {
        m_hiddenMenuEntries = hidden;
        emit menusChanged();
    }
    m_startPinned = settings.value(QStringLiteral("start/showPinned"), true).toBool();
    m_startShortcuts = vela::start::shortcuts(settings);
    m_startLetterFilter = vela::start::letterFilter(settings);
    m_startHidden = settings.value(QStringLiteral("start/hidden")).toStringList();
    m_startHidden.removeAll(QString());
    m_startHidden.removeDuplicates();
    m_rememberAppUsage = settings.value(QStringLiteral("start/rememberUsage"), true).toBool();
    const vela::start::Icon startIcon = vela::start::icon(settings);
    m_startIcon = startIcon.kind;
    m_startIconSource = startIcon.source;
    emit startChanged();
    m_clock = vela::clock::Settings(settings);
    m_dateOrder = vela::dates::chosenOrder(settings);
    emit clockChanged();
    m_doNotDisturb = settings.value(QStringLiteral("notifications/doNotDisturb"), false).toBool();
    m_silenceWhileSharing = settings.value(QStringLiteral("notifications/silenceWhileSharing"), true).toBool();
    emit doNotDisturbChanged();
    m_batteryNotify = vela::battery::notify(settings);
    m_batteryLowLevel = vela::battery::lowLevel(settings);
    m_deviceBatteryNotify = vela::battery::devices(settings);
    emit batteryChanged();
    m_clipboardHistory = settings.value(QStringLiteral("clipboard/history"), false).toBool();
    emit clipboardChanged();

    // The mode: the one chosen here (vela-shell.conf); for apps, if not set
    // yet, the one GTK and the portal already know.
    QString appTheme = settings.value(QStringLiteral("appearance/appTheme")).toString();
    if (appTheme.isEmpty()) {
        vela::process::ExternalProcess gsettings;
        gsettings.start(QStringLiteral("gsettings"),
            { QStringLiteral("get"), QStringLiteral("org.gnome.desktop.interface"), QStringLiteral("color-scheme") });
        appTheme = gsettings.waitForFinished(1000) && gsettings.readAllStandardOutput().contains("light")
            ? QStringLiteral("light")
            : QStringLiteral("dark");
    }
    m_appTheme = appTheme == QLatin1String("light") ? QStringLiteral("light") : QStringLiteral("dark");
    m_shellTheme = settings.value(QStringLiteral("appearance/shellTheme")).toString() == QLatin1String("light")
        ? QStringLiteral("light")
        : QStringLiteral("dark");
    emit appThemeChanged();
}

namespace {

// A vela.conf line with the current names (compositor/src/legacy_names.h).
QString modernLine(const QString& line)
{
    const qsizetype eq = line.indexOf(u'=');
    if (line.isEmpty() || line.startsWith(u'#') || eq < 0) {
        return line;
    }
    const QByteArray key = line.left(eq).toUtf8();
    const QByteArray value = line.mid(eq + 1).toUtf8();
    const char* newKey = vela_legacy_key(key.constData());
    const char* newValue = vela_legacy_value(newKey ? newKey : key.constData(), value.constData());
    if (!newKey && !newValue) {
        return line;
    }
    return QString::fromUtf8(newKey ? QByteArray(newKey) : key) + u'='
        + QString::fromUtf8(newValue ? QByteArray(newValue) : value);
}

} // namespace

namespace {

// The system's XKB options, from systemd-localed's file.
QStringList systemKeyboardOptions()
{
    QFile localed(vela::keyboardoptions::localedPath());
    return localed.open(QIODevice::ReadOnly)
        ? vela::keyboardoptions::fromLocaled(QString::fromUtf8(localed.read(64 * 1024)))
        : QStringList();
}

} // namespace

// The options the compositor uses now, read again: vela.conf's when it has
// the key, even empty, the system's until then (keymap_options.c).
QStringList Preferences::currentKeyboardOptions() const
{
    QFile file(compositorConfigPath());
    std::optional<QString> own;
    if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QTextStream in(&file);
        while (!in.atEnd()) {
            const QString line = modernLine(in.readLine());
            if (line.startsWith(QLatin1String("keyboard-options="))) {
                own = line.mid(int(sizeof("keyboard-options=") - 1)); // the last one counts
            }
        }
    }
    return own ? vela::keyboardoptions::split(*own) : systemKeyboardOptions();
}

/** Refresh compositor settings, including the Night Light backend toggle. */
void Preferences::reloadCompositor()
{
    // Last line wins, as in the compositor and the shell. Keep empty
    // values distinct from missing keys (notably keyboard-options).
    m_compositor.clear();
    QFile file(compositorConfigPath());
    if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QTextStream in(&file);
        while (!in.atEnd()) {
            const QString line = modernLine(in.readLine());
            const qsizetype eq = line.indexOf(u'=');
            if (!line.startsWith(u'#') && eq > 0) {
                m_compositor.insert(line.left(eq), line.mid(eq + 1));
            }
        }
    }
    auto flag = [&](const QString& key, bool fallback) {
        const QString v = m_compositor.value(key, fallback ? QStringLiteral("yes") : QStringLiteral("no"));
        return v == QLatin1String("yes") || v == QLatin1String("1") || v == QLatin1String("true");
    };
    const QString numberKeys = m_compositor.value(QStringLiteral("super-number-keys"));
    m_superNumberKeys = numberKeys == QLatin1String("desktops") || numberKeys == QLatin1String("off")
        ? numberKeys
        : QStringLiteral("apps");
    emit taskbarChanged();
    m_screenOffMinutes = m_compositor.value(QStringLiteral("screen-off"), QStringLiteral("10")).toInt();
    const QString lock = m_compositor.value(lockOnIdleKey(), QStringLiteral("yes"));
    m_lockOnIdle = lock != QLatin1String("0") && lock != QLatin1String("no");
    emit idleChanged();
    m_language = m_compositor.value(languageKey());
    emit languageChanged();
    // Temporary user-selected credential backend (applies at next login).
    const QString backend = m_compositor.value(QStringLiteral("secret-backend"));
    m_secretBackendConfigured = backend == QLatin1String("gnome") || backend == QLatin1String("kwallet");
    m_secretBackend = backend == QLatin1String("gnome") ? QStringLiteral("gnome") : QStringLiteral("kwallet");
    emit secretBackendChanged();
    // As the shell reads it (themefile.h's configuredName()). Only a change
    // is announced: the Themes page keeps a preview until then.
    QString theme = m_compositor.value(QStringLiteral("theme")).trimmed();
    if (theme.isEmpty()) {
        theme = vela::themes::defaultTheme();
    }
    // Each surface's own style: "" for none.
    QVariantMap styles;
    for (int i = vela::themes::Taskbar; i < vela::themes::LayerCount; ++i) {
        const auto& info = vela::themes::layerInfo(vela::themes::Layer(i));
        styles.insert(QLatin1String(info.directory), m_compositor.value(QLatin1String(info.key)).trimmed());
    }
    if (theme != m_visualTheme || styles != m_surfaceStyles) {
        m_visualTheme = theme;
        m_surfaceStyles = styles;
        emit visualThemeChanged();
    }

    m_layouts.clear();
    const QStringList layouts = m_compositor.value(QStringLiteral("keyboard-layout")).split(u',', Qt::SkipEmptyParts);
    const QStringList variants = m_compositor.value(QStringLiteral("keyboard-variant")).split(u',');
    for (qsizetype i = 0; i < layouts.size(); ++i) {
        m_layouts.append(QVariantMap { { QStringLiteral("layout"), layouts[i].trimmed() },
            { QStringLiteral("variant"), i < variants.size() ? variants[i].trimmed() : QString() } });
    }
    // The options the compositor uses: vela.conf's when it has the key, even
    // empty, the system's until then (compositor/src/keymap_options.c).
    if (m_compositor.contains(QStringLiteral("keyboard-options"))) {
        m_keyboardOptions = vela::keyboardoptions::split(m_compositor.value(QStringLiteral("keyboard-options")));
    } else {
        m_keyboardOptions = systemKeyboardOptions();
    }
    const QString numLock = m_compositor.value(QStringLiteral("numlock"), QStringLiteral("off"));
    m_numLock = numLock == QLatin1String("on") || numLock == QLatin1String("last") ? numLock : QStringLiteral("off");
    m_capsLockOsd = flag(capsLockOsdKey(), true);
    m_superOpensStart = flag(superOpensStartKey(), true);
    m_repeatDelay = m_compositor.value(QStringLiteral("keyboard-repeat-delay"), QStringLiteral("400")).toInt();
    m_repeatRate = m_compositor.value(QStringLiteral("keyboard-repeat-rate"), QStringLiteral("30")).toInt();
    emit keyboardChanged();

    m_nightLight = flag(nightLightKey(), false);
    {
        const QByteArray temperature = m_compositor.value(QStringLiteral("night-light-temperature")).toUtf8();
        const QByteArray strength = m_compositor.value(QStringLiteral("night-light-strength")).toUtf8();
        m_nightTemperature = vela_night_temperature(temperature.constData(), strength.constData());
    }
    m_nightNvidiaFix = flag(nightNvidiaFixKey(), false);
    m_nightSchedule = m_compositor.value(nightScheduleKey(), QStringLiteral("no"));
    m_nightFrom = m_compositor.value(QStringLiteral("night-light-from"), QStringLiteral("21:00"));
    m_nightTo = m_compositor.value(QStringLiteral("night-light-to"), QStringLiteral("07:00"));
    m_tearing = flag(tearingKey(), true);
    m_vrr = m_compositor.value(vrrKey(), QStringLiteral("games"));
    // "yes" is a compatibility alias for "auto"; there is no force-on mode.
    const QString scanoutMode = m_compositor.value(QStringLiteral("direct-scanout"), QStringLiteral("auto"));
    m_directScanout = scanoutMode == QLatin1String("no") ? QStringLiteral("no") : QStringLiteral("auto");
    m_colorFilter = flag(colorFilterKey(), false);
    m_colorFilterKind = m_compositor.value(colorFilterKindKey(), QStringLiteral("grayscale"));
    m_colorFilterShortcut = flag(colorFilterShortcutKey(), false);
    m_magnifierStep = m_compositor.value(magnifierStepKey(), QStringLiteral("100")).toInt();
    m_stickyKeys = flag(stickyKeysKey(), false);
    m_animationEffects = flag(animationEffectsKey(), true);
    m_animationDuration =
        qBound(50, m_compositor.value(QStringLiteral("animation-duration"), QStringLiteral("100")).toInt(), 300);
    m_mouseSpeed = std::clamp(m_compositor.value(QStringLiteral("mouse-speed"), QStringLiteral("10")).toInt(), 1, 20);
    m_mousePrecision = flag(mousePrecisionKey(), true);
    m_mouseLeftHanded =
        m_compositor.value(QStringLiteral("mouse-primary-button"), QStringLiteral("left")) == QLatin1String("right");
    m_wheelLines =
        std::clamp(m_compositor.value(QStringLiteral("mouse-scroll-lines"), QStringLiteral("3")).toInt(), 1, 20);
    m_touchpad = flag(touchpadKey(), true);
    m_touchpadWithMouse = flag(touchpadWithMouseKey(), true);
    m_touchpadSpeed =
        std::clamp(m_compositor.value(QStringLiteral("touchpad-speed"), QStringLiteral("10")).toInt(), 1, 20);
    m_touchpadTap = flag(touchpadTapKey(), true);
    m_touchpadNatural = flag(touchpadNaturalKey(), true);
    m_threeFingers = m_compositor.value(threeFingersKey(), QStringLiteral("app"));
    m_fourFingers = m_compositor.value(fourFingersKey(), QStringLiteral("desktop"));
    readTouchSettings();
    emit inputChanged();
    queryCompositor();
    emit nightLightChanged();
    emit accessibilityChanged();
    if (!m_saveError.isEmpty()) {
        publishSaveError();
    }
}

void Preferences::queryCompositor()
{
    // Query the actual compositor process: Settings may not inherit its
    // environment (VELA_SCANOUT=0 is a session-level override).
    const QString runtimeDir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    const QString display = qEnvironmentVariable("WAYLAND_DISPLAY", QStringLiteral("wayland-0"));
    const QString socketPath = runtimeDir + QStringLiteral("/vela-") + display + QStringLiteral(".sock");
    auto query = [&socketPath](const QByteArray& command) -> QJsonObject {
        QLocalSocket socket;
        socket.connectToServer(socketPath);
        if (!socket.waitForConnected(200)) {
            return {};
        }
        socket.write(command + '\n');
        if (!socket.waitForBytesWritten(200)) {
            return {};
        }
        QByteArray reply;
        while (!reply.contains('\n') && socket.waitForReadyRead(200)) {
            reply += socket.readAll();
        }
        return QJsonDocument::fromJson(reply.trimmed()).object();
    };

    const QJsonObject state = query("accessibility");
    if (!state.isEmpty()) {
        m_magnifier = state[QStringLiteral("magnifier")].toBool();
        m_hasTouchpad = state[QStringLiteral("touchpad")].toBool();
        m_sunset = state[QStringLiteral("sunset")].toString();
        m_sunrise = state[QStringLiteral("sunrise")].toString();
    }
    const QJsonObject policy = query("scanout-policy");
    if (!policy.isEmpty()) {
        m_scanoutOverridden = policy[QStringLiteral("envDisabled")].toBool();
    }
}

void Preferences::setShellChoice(
    QString& slot, const QString& value, const QString& key, Changed notify, std::initializer_list<const char*> choices)
{
    if (std::any_of(
            choices.begin(), choices.end(), [&](const char* choice) { return value == QLatin1String(choice); })) {
        setShellValue(slot, value, key, notify);
    }
}

bool Preferences::setShell(const QString& key, const QVariant& value)
{
    return saveShell({ { key, value } });
}

bool Preferences::saveShell(const QList<QPair<QString, QVariant>>& changes)
{
    return saveShell([&changes](QSettings& staged) {
        for (const auto& [key, value] : changes) {
            staged.setValue(key, value);
        }
    });
}

bool Preferences::saveShell(
    const std::function<void(QSettings&)>& edit, const std::function<bool(const QSettings&)>& applies)
{
    QSettings current = shellSettings();
    current.sync();
    const QString path = current.fileName();
    const auto failed = [this, &path] {
        // Restore from the current persisted choices, including changes
        // another writer made since the UI last loaded. Never load defaults
        // over the shown values when the file itself cannot be read.
        const QFileInfo info(path);
        if (info.isFile() && info.isReadable()) {
            QSettings saved = shellSettings();
            saved.sync();
            (void)saved.allKeys();
            if (saved.status() == QSettings::NoError) {
                loadShell(saved);
            }
        }
        m_shellSaveFailed = true;
        publishSaveError();
        return false;
    };
    (void)current.allKeys();
    if (current.status() != QSettings::NoError) {
        return failed();
    }
    ShellSnapshot snapshot(path);
    if (!snapshot.open()) {
        return failed();
    }
    {
        QSettings staged(snapshot.temporary.fileName(), QSettings::IniFormat);
        (void)staged.allKeys(); // reject malformed input before changing it
        if (staged.status() != QSettings::NoError) {
            return failed();
        }
        if (applies && !applies(staged)) {
            return false;
        }
        edit(staged);
        staged.sync();
        if (staged.status() != QSettings::NoError) {
            return failed();
        }
    }
    QFile serialized(snapshot.temporary.fileName());
    if (!serialized.open(QIODevice::ReadOnly)) {
        return failed();
    }
    QByteArray data = serialized.readAll();
    if (serialized.error() != QFileDevice::NoError) {
        return failed();
    }
    // QSettings caches by size and timestamp. Ensure equal-size changes
    // made within one timestamp tick are still seen by existing readers.
    if (data.size() == snapshot.originalSize) {
        data.append('\n');
    }
    QSaveFile destination(path);
    if (!vela::openPrivateFile(destination) || destination.write(data) != data.size() || !destination.commit()) {
        return failed();
    }
    // This instance never staged writes to the real file, so sync only
    // refreshes the shared reader cache; the native writer lock stays ours.
    current.sync();
    m_shellSaveFailed = false;
    publishSaveError();
    return true;
}

// ---------------------------------------------------------- wallpaper --

QStringList Preferences::systemWallpapers() const
{
    // Installed wallpapers: KDE packages (a folder with
    // contents/images/<resolution>.<ext>, of which the largest is taken) and
    // loose images from GNOME and the like.
    QStringList out;
    const QStringList roots = QStandardPaths::locateAll(QStandardPaths::GenericDataLocation, QStringLiteral("wallpapers"),
        QStandardPaths::LocateDirectory)
        + QStandardPaths::locateAll(QStandardPaths::GenericDataLocation, QStringLiteral("backgrounds"),
            QStandardPaths::LocateDirectory);
    const QStringList images { QStringLiteral("*.jpg"), QStringLiteral("*.jpeg"), QStringLiteral("*.png"),
        QStringLiteral("*.webp"), QStringLiteral("*.svg") };
    for (const QString& root : roots) {
        const QDir dir(root);
        for (const QFileInfo& entry : dir.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot, QDir::Name)) {
            if (entry.isDir()) {
                QDir contents(entry.filePath() + QStringLiteral("/contents/images"));
                QFileInfoList candidates = contents.entryInfoList(images, QDir::Files);
                if (candidates.isEmpty()) {
                    continue;
                }
                // The largest by area (names are "3840x2160.png").
                auto area = [](const QFileInfo& f) {
                    const QStringList wh = f.completeBaseName().split(u'x');
                    return wh.size() == 2 ? wh[0].toLongLong() * wh[1].toLongLong() : 0LL;
                };
                std::sort(candidates.begin(), candidates.end(),
                    [&](const QFileInfo& a, const QFileInfo& b) { return area(a) > area(b); });
                out.append(candidates.first().filePath());
            } else if (QDir::match(images, entry.fileName())) {
                out.append(entry.filePath());
            }
        }
    }
    return out;
}

void Preferences::setWallpaper(const QString& pathOrUrl)
{
    const QUrl url(pathOrUrl);
    const QString path = url.isLocalFile() ? url.toLocalFile() : pathOrUrl;
    if (path.isEmpty()) {
        return;
    }
    // Recent images, like Windows: the last five, without Vela's.
    QStringList recent = m_recentWallpapers;
    recent.removeAll(path);
    if (!path.startsWith(u':')) {
        recent.prepend(path);
    }
    while (recent.size() > 5) {
        recent.removeLast();
    }
    if (!saveShell({ { QStringLiteral("appearance/wallpaper"), path.startsWith(u':') ? QString() : path },
            { QStringLiteral("appearance/recentWallpapers"), recent } })) {
        emit wallpaperChanged();
        return;
    }
    m_wallpaper = path;
    m_recentWallpapers = recent;
    emit wallpaperChanged();
}

void Preferences::setLockWallpaperState(LockWallpaperState state)
{
    if (m_lockWallpaperState != state) {
        m_lockWallpaperState = state;
        emit lockWallpaperStateChanged();
    }
}

void Preferences::finishLockWallpaper(quint64 request, const QString& path, const QVariant& previous, bool readable)
{
    if (request != m_lockWallpaperRequest) {
        return;
    }
    const QString key = QStringLiteral("lock/wallpaper");
    // Compare just this key under the writer lock. Another process can
    // change the picture before the result arrives, without a UI reload.
    std::optional<QVariant> replacement;
    if (readable) {
        const auto applies = [&](const QSettings& settings) {
            const QVariant current = settings.value(key);
            if (!path.isEmpty() && current != previous) {
                replacement = current;
                return false;
            }
            return true;
        };
        if (saveShell([&](QSettings& staged) { staged.setValue(key, path); }, applies)
            && request == m_lockWallpaperRequest) {
            m_lockWallpaper = path;
            emit lockScreenChanged();
        }
    } else if (!path.isEmpty()) {
        const auto current = savedLockWallpaper();
        if (current && *current != previous) {
            replacement = current;
        }
    }
    // A failed save can itself reload a newer choice.
    if (request != m_lockWallpaperRequest) {
        return;
    }
    if (replacement) {
        m_lockWallpaper = effectiveLockWallpaper(*replacement);
        setLockWallpaperState(LockWallpaperState::Idle);
        emit lockScreenChanged();
        return;
    }
    setLockWallpaperState(readable ? LockWallpaperState::Idle : LockWallpaperState::Invalid);
    if (request == m_lockWallpaperRequest) {
        emit lockWallpaperChecked(readable);
    }
}

void Preferences::setLockWallpaper(const QUrl& file)
{
    const auto request = ++m_lockWallpaperRequest;
    const QString path = file.toLocalFile();
    if (file.isEmpty() || !path.startsWith(u'/')) {
        finishLockWallpaper(request, {}, {}, file.isEmpty()); // Only an explicit reset follows the desktop.
        return;
    }

    // The selection can start after an external edit but before refocus.
    // Snapshot the user file, which is what saveShell stages under lock.
    const auto previous = savedLockWallpaper();
    if (!previous) {
        m_shellSaveFailed = true;
        setLockWallpaperState(LockWallpaperState::Idle);
        publishSaveError();
        return;
    }
    const QString shown = effectiveLockWallpaper(*previous);
    if (shown != m_lockWallpaper) {
        m_lockWallpaper = shown;
        emit lockScreenChanged();
        if (request != m_lockWallpaperRequest) {
            return;
        }
    }

    // A valid header alone does not mean the lock can decode the picture.
    // The worker never touches Preferences, even if Settings closes mid-read.
    // Keep the callable copyable for the Qt 6.5 thread pool.
    setLockWallpaperState(LockWallpaperState::Pending);
    const auto result = std::make_shared<QPromise<bool>>();
    result->start();
    auto* watcher = new QFutureWatcher<bool>(this);
    connect(watcher, &QFutureWatcher<bool>::finished, this, [this, watcher, request, path, previous = *previous] {
        watcher->deleteLater();
        finishLockWallpaper(request, path, previous, !watcher->isCanceled() && watcher->result());
    });
    watcher->setFuture(result->future());
    QThreadPool::globalInstance()->start([path, result] {
        result->addResult(!vela::lock::readPicture(path, QSize(64, 36)).isNull());
        result->finish();
    });
}

// --------------------------------------------------- colors and theme --

// The system font, icon and cursor themes are shared with KDE and Qt apps
// through KDE's own files, written without KDE (common/src/kdeconfig.h,
// docs/system-appearance.md).

bool Preferences::saveKde(const QString& file, const QList<vela::kde::Entry>& entries)
{
    const QString path = vela::kde::configPath(file);
    const bool saved = vela::kde::writeConfig(file, entries);
    if (saved) {
        vela::kde::notifyChanged(path, entries);
    }
    m_kdeSaveFailed = saved ? QString() : path;
    publishSaveError();
    return saved;
}

QString Preferences::systemFont() const
{
    const std::optional<QFont> font = kdeFont(QStringLiteral("General"), QStringLiteral("font"));
    return font ? font->family() : vela::fonts::defaultFamily();
}

QString Preferences::systemFontChoice() const
{
    const std::optional<QString> value =
        vela::kde::read(vela::kde::configPath(kdeglobals), QStringLiteral("General"), QStringLiteral("font"));
    QFont font;
    return value && font.fromString(*value) ? font.family() : QString();
}

QString Preferences::defaultSystemFont() const
{
    return vela::fonts::defaultFamily();
}

QStringList Preferences::systemFonts() const
{
    if (!m_fontCache) {
        QStringList families = QFontDatabase::families();
        families.sort(Qt::CaseInsensitive);
        m_fontCache = families;
    }
    QStringList fonts = *m_fontCache;
    const QString current = systemFont();
    if (!current.isEmpty() && !fonts.contains(current)) {
        fonts.prepend(current);
    }
    return fonts;
}

void Preferences::setSystemFont(const QString& family)
{
    if (family == systemFontChoice()) {
        return;
    }
    if (family.isEmpty()) {
        // The system's default: the user's five keys go, the files below
        // (a Global Theme's, the system's) or the platform decide.
        QList<vela::kde::Entry> entries;
        for (const auto& [group, key] : fontKeys()) {
            entries.append({ group, key, std::nullopt });
        }
        if (saveKde(kdeglobals, entries)) {
            sendToCompositor("reload-font");
            vela::kde::refreshFonts();
            vela::kde::notifyGlobalChange(vela::kde::GlobalChange::Font);
        }
        announceDesktopThemes();
        return;
    }
    if (!QFontDatabase::families().contains(family)) {
        return;
    }
    // Every key keeps its own size and weight; a missing one starts from the
    // general font. The style name ("Bold", "Regular") belongs to the old
    // family.
    const QFont general = kdeFont(QStringLiteral("General"), QStringLiteral("font")).value_or(QGuiApplication::font());
    QList<vela::kde::Entry> entries;
    for (const auto& [group, key] : fontKeys()) {
        std::optional<QFont> configured = kdeFont(group, key);
        QFont font = configured.value_or(general);
        // KDE's smallest readable font is 8 points, not the general size.
        if (!configured && key == QLatin1String("smallestReadableFont") && font.pointSizeF() > 8) {
            font.setPointSizeF(8);
        }
        font.setFamily(family);
        font.setStyleName(QString());
        entries.append({ group, key, font.toString() });
    }
    if (!saveKde(kdeglobals, entries)) {
        announceDesktopThemes(); // back to what the file says
        return;
    }
    // Vela's apps, this one too, take it from kdeglobals (Appearance).
    sendToCompositor("reload-font"); // the title bars
    vela::kde::refreshFonts(); // running KDE/Qt apps
    vela::kde::notifyGlobalChange(vela::kde::GlobalChange::Font);
    announceDesktopThemes();
}

void Preferences::refreshDesktopThemes()
{
    m_iconThemeCache.reset();
    m_cursorThemeCache.reset();
    m_fontCache.reset();
    m_cursorSizeCache.clear();
    announceDesktopThemes();
}

QList<Preferences::InstalledTheme> Preferences::scanThemes(const std::function<bool(const QString&)>& accept)
{
    QList<InstalledTheme> themes;
    QStringList seen;
    const QStringList roots = themeRoots();
    for (const QString& root : roots) {
        const QFileInfoList entries = QDir(root).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QFileInfo& entry : entries) {
            const QString dir = entry.fileName();
            if (seen.contains(dir) || !usableThemeName(dir) || !accept(entry.filePath())) {
                continue;
            }
            seen.append(dir);
            const QString index = entry.filePath() + QStringLiteral("/index.theme");
            const QString name = vela::kde::read(index, QStringLiteral("Icon Theme"), QStringLiteral("Name"))
                                     .value_or(QString())
                                     .trimmed();
            const bool hidden = vela::kde::read(index, QStringLiteral("Icon Theme"), QStringLiteral("Hidden"))
                                    .value_or(QString())
                                    .trimmed()
                                    .compare(QLatin1String("true"), Qt::CaseInsensitive)
                == 0;
            themes.append({ dir, name.isEmpty() ? dir : name, hidden });
        }
    }
    std::sort(themes.begin(), themes.end(), [](const InstalledTheme& a, const InstalledTheme& b) {
        const int byName = a.name.compare(b.name, Qt::CaseInsensitive);
        return byName != 0 ? byName < 0 : a.dir < b.dir;
    });
    return themes;
}

const QList<Preferences::InstalledTheme>& Preferences::installedIconThemes() const
{
    if (!m_iconThemeCache) {
        m_iconThemeCache = scanThemes(isIconTheme);
    }
    return *m_iconThemeCache;
}

const QList<Preferences::InstalledTheme>& Preferences::installedCursorThemes() const
{
    if (!m_cursorThemeCache) {
        m_cursorThemeCache = scanThemes(isCursorTheme);
    }
    return *m_cursorThemeCache;
}

namespace {

// The choice list of installed themes, "System default (<its name>)" first;
// `offer` says which themes are listed, `chosen` is listed in any case (by
// its directory's name when it isn't installed).
template <typename Theme, typename Offer>
QVariantList themeChoices(const QList<Theme>& installed, const QString& fallback, const QString& chosen,
    const Offer& offer, const QString& defaultLabel)
{
    const auto nameOf = [&](const QString& dir) {
        const auto found =
            std::find_if(installed.cbegin(), installed.cend(), [&](const Theme& t) { return t.dir == dir; });
        return found != installed.cend() ? found->name : dir;
    };
    QVariantList list { choice(defaultLabel.arg(nameOf(fallback)), QString()) };
    QStringList names;
    for (const Theme& theme : installed) {
        if (theme.dir == chosen || offer(theme)) {
            names.append(theme.name);
        }
    }
    bool chosenListed = chosen.isEmpty();
    for (const Theme& theme : installed) {
        if (theme.dir != chosen && !offer(theme)) {
            continue;
        }
        // Two themes with one name: the directory tells them apart.
        const QString text =
            names.count(theme.name) > 1 ? QStringLiteral("%1 (%2)").arg(theme.name, theme.dir) : theme.name;
        list.append(choice(text, theme.dir));
        chosenListed = chosenListed || theme.dir == chosen;
    }
    if (!chosenListed) {
        list.insert(1, choice(chosen, chosen));
    }
    return list;
}

QStringList choiceValues(const QVariantList& choices)
{
    QStringList values;
    for (const QVariant& entry : choices) {
        const QString value = entry.toMap().value(QStringLiteral("value")).toString();
        if (!value.isEmpty()) {
            values.append(value);
        }
    }
    return values;
}

} // namespace

QString Preferences::iconTheme() const
{
    return configuredIconTheme();
}

QString Preferences::iconThemeChoice() const
{
    // The user's own (a Global Theme's or the system's is "System default"),
    // as the list offers it: "breeze-dark", written by an earlier Vela or
    // chosen in KDE, is the list's Breeze.
    const QString chosen =
        vela::kde::read(vela::kde::configPath(kdeglobals), QStringLiteral("Icons"), QStringLiteral("Theme"))
            .value_or(QString());
    if (!chosen.endsWith(QLatin1String("-dark"))) {
        return chosen;
    }
    const QString plain = chosen.chopped(5);
    if (m_iconThemeCache) {
        const bool found = std::any_of(m_iconThemeCache->cbegin(), m_iconThemeCache->cend(),
            [&](const InstalledTheme& theme) { return theme.dir == plain; });
        return found ? plain : chosen;
    }
    return hasInstalledIconTheme(plain) ? plain : chosen;
}

QVariantList Preferences::iconThemeChoices() const
{
    const QList<InstalledTheme>& themes = installedIconThemes();
    QStringList installed;
    for (const InstalledTheme& theme : themes) {
        installed.append(theme.dir);
    }
    // A -dark variant is offered as its plain theme; a hidden theme
    // (hicolor, a fallback) only when it is the choice.
    return themeChoices(
        themes, plainVariant(defaultIconTheme(), installed), iconThemeChoice(),
        [&](const InstalledTheme& theme) { return !theme.hidden && plainVariant(theme.dir, installed) == theme.dir; },
        tr("System default (%1)"));
}

QStringList Preferences::iconThemes() const
{
    return choiceValues(iconThemeChoices());
}

void Preferences::setIconTheme(const QString& theme)
{
    if (theme == iconThemeChoice()) {
        return;
    }
    const bool installed = std::any_of(installedIconThemes().cbegin(), installedIconThemes().cend(),
        [&](const InstalledTheme& t) { return t.dir == theme; });
    if (!theme.isEmpty() && !installed) {
        return;
    }
    // The theme as chosen: the light or dark variant is only what Vela's
    // apps show (applyIconTheme()). None: the system's default decides.
    const std::optional<QString> value = theme.isEmpty() ? std::nullopt : std::optional(theme);
    if (!saveKde(kdeglobals, { { QStringLiteral("Icons"), QStringLiteral("Theme"), value } })) {
        announceDesktopThemes();
        return;
    }
    applyIconTheme(light());
    sendToCompositor("reload-icons"); // the title bars
    vela::kde::notifyGlobalChange(vela::kde::GlobalChange::Icon); // KDE's platform rereads the theme
    vela::kde::iconLoaderChanged();
    announceDesktopThemes();
}

namespace {

// The cursor theme without the user's own choice ("System default"): a
// Global Theme's or the system's kcminputrc, else XCURSOR_THEME, else
// "default", as the compositor takes it.
QString defaultCursorTheme()
{
    QStringList below = vela::kde::configFiles(kcminputrc);
    below.removeFirst();
    const std::optional<QString> configured =
        vela::kde::read(below, QStringLiteral("Mouse"), QStringLiteral("cursorTheme"));
    if (configured && vela::kde::usableCursorTheme(*configured)) {
        return *configured;
    }
    const QString environment = qEnvironmentVariable("XCURSOR_THEME");
    return vela::kde::usableCursorTheme(environment) ? environment : QStringLiteral("default");
}

} // namespace

QString Preferences::cursorTheme() const
{
    // As the compositor takes it (compositor/src/cursor_config.c), its
    // fallbacks too.
    if (const std::optional<QString> configured = vela::kde::configuredCursor().theme) {
        return *configured;
    }
    const QString environment = qEnvironmentVariable("XCURSOR_THEME");
    return vela::kde::usableCursorTheme(environment) ? environment : QStringLiteral("default");
}

QString Preferences::cursorThemeChoice() const
{
    const QString chosen =
        vela::kde::read(vela::kde::configPath(kcminputrc), QStringLiteral("Mouse"), QStringLiteral("cursorTheme"))
            .value_or(QString());
    return vela::kde::usableCursorTheme(chosen) ? chosen : QString();
}

QVariantList Preferences::cursorThemeChoices() const
{
    return themeChoices(
        installedCursorThemes(), defaultCursorTheme(), cursorThemeChoice(), [](const InstalledTheme&) { return true; },
        tr("System default (%1)"));
}

QStringList Preferences::cursorThemes() const
{
    return choiceValues(cursorThemeChoices());
}

void Preferences::setCursorTheme(const QString& theme)
{
    if (theme == cursorThemeChoice()) {
        return;
    }
    const bool installed = std::any_of(installedCursorThemes().cbegin(), installedCursorThemes().cend(),
        [&](const InstalledTheme& t) { return t.dir == theme; });
    if (!theme.isEmpty() && !installed) {
        return;
    }
    const std::optional<QString> value = theme.isEmpty() ? std::nullopt : std::optional(theme);
    QList<vela::kde::Entry> entries { { QStringLiteral("Mouse"), QStringLiteral("cursorTheme"), value } };
    // The size the pointer has, one the new theme is drawn at: wlroots would
    // show its nearest anyway, and KDE and the apps that draw their own
    // should have the same.
    const QList<int> sizes = cursorSizesOf(theme.isEmpty() ? defaultCursorTheme() : theme);
    const int size = cursorSize();
    if (!sizes.isEmpty() && !sizes.contains(size)) {
        entries.append(
            { QStringLiteral("Mouse"), QStringLiteral("cursorSize"), QString::number(nearestIn(sizes, size)) });
    }
    if (!saveKde(kcminputrc, entries)) {
        announceDesktopThemes();
        return;
    }
    cursorChanged();
}

void Preferences::cursorChanged()
{
    sendToCompositor("reload-cursor");
    vela::kde::notifyGlobalChange(vela::kde::GlobalChange::Cursor);
    shareCursor(cursorTheme(), cursorSize());
    announceDesktopThemes();
}

int Preferences::cursorSize() const
{
    // As the compositor reads it (compositor/src/cursor_config.c).
    if (const std::optional<int> configured = vela::kde::configuredCursor().size) {
        return *configured;
    }
    bool ok = false;
    const int environment = qEnvironmentVariableIntValue("XCURSOR_SIZE", &ok);
    return ok && environment >= VELA_CURSOR_SIZE_MIN && environment <= VELA_CURSOR_SIZE_MAX ? environment
                                                                                            : VELA_CURSOR_SIZE_DEFAULT;
}

QList<int> Preferences::cursorSizesOf(const QString& theme) const
{
    const auto cached = m_cursorSizeCache.constFind(theme);
    if (cached != m_cursorSizeCache.cend()) {
        return *cached;
    }
    const QList<int> sizes = cursorThemeSizes(theme);
    m_cursorSizeCache.insert(theme, sizes);
    return sizes;
}

bool Preferences::cursorSizeChosen() const
{
    return vela::kde::read(vela::kde::configPath(kcminputrc), QStringLiteral("Mouse"), QStringLiteral("cursorSize"))
        .has_value();
}

void Preferences::resetCursorSize()
{
    if (!cursorSizeChosen()) {
        return;
    }
    if (!saveKde(kcminputrc, { { QStringLiteral("Mouse"), QStringLiteral("cursorSize"), std::nullopt } })) {
        announceDesktopThemes();
        return;
    }
    cursorChanged();
}

QList<int> Preferences::cursorSizes() const
{
    // The sizes the theme is drawn at: wlroots shows the nearest one as it
    // is, so these are the sizes the pointer can really have.
    return cursorSizesOf(cursorTheme());
}

int Preferences::nearestCursorSize(int size) const
{
    size = std::clamp(size, VELA_CURSOR_SIZE_MIN, VELA_CURSOR_SIZE_MAX);
    const QList<int> sizes = cursorSizes();
    return sizes.isEmpty() ? size : nearestIn(sizes, size); // unreadable sizes: any
}

int Preferences::steppedCursorSize(int from, int direction) const
{
    const QList<int> sizes = cursorSizes();
    if (sizes.isEmpty()) {
        return std::clamp(from + (direction > 0 ? 1 : -1), VELA_CURSOR_SIZE_MIN, VELA_CURSOR_SIZE_MAX);
    }
    if (direction > 0) {
        const auto next = std::find_if(sizes.cbegin(), sizes.cend(), [from](int size) { return size > from; });
        return next != sizes.cend() ? *next : sizes.constLast();
    }
    const auto previous = std::find_if(sizes.crbegin(), sizes.crend(), [from](int size) { return size < from; });
    return previous != sizes.crend() ? *previous : sizes.constFirst();
}

void Preferences::setCursorSize(int size)
{
    // Always one of the theme's sizes, whatever was typed.
    const int snapped = nearestCursorSize(size);
    if (snapped == cursorSize()) {
        announceDesktopThemes(); // the field shows the size again
        return;
    }
    if (!saveKde(kcminputrc, { { QStringLiteral("Mouse"), QStringLiteral("cursorSize"), QString::number(snapped) } })) {
        announceDesktopThemes();
        return;
    }
    cursorChanged();
}

void Preferences::setAccent(const QColor& color)
{
    if (!color.isValid() || color == m_accent) {
        return;
    }
    if (setShell(QStringLiteral("appearance/accent"), color.name())) {
        m_accent = color;
    }
    emit accentChanged();
}

void Preferences::setAccentSource(const QString& value)
{
    setShellChoice(m_accentSource, value, QStringLiteral("appearance/accentSource"), &Preferences::accentChanged,
        { "theme", "wallpaper", "chosen" });
}

/** Persist the app mode and update GTK and KDE appearance tools with isolated launches. */
void Preferences::setAppTheme(const QString& theme)
{
    if (theme == m_appTheme || (theme != QLatin1String("light") && theme != QLatin1String("dark"))) {
        return;
    }
    // Commit before changing the shown mode or starting GTK/KDE helpers.
    if (!setShell(QStringLiteral("appearance/appTheme"), theme)) {
        emit appThemeChanged();
        return;
    }
    m_appTheme = theme;
    const bool light = theme == QLatin1String("light");
    // GTK, the portal and whoever follows org.freedesktop.appearance.
    vela::process::startDetached(QStringLiteral("gsettings"),
        { QStringLiteral("set"), QStringLiteral("org.gnome.desktop.interface"), QStringLiteral("color-scheme"),
            light ? QStringLiteral("prefer-light") : QStringLiteral("prefer-dark") });
    // KDE and Qt apps: the light or dark Breeze color scheme, and matching
    // icons.
    if (!QStandardPaths::findExecutable(QStringLiteral("plasma-apply-colorscheme")).isEmpty()) {
        vela::process::startDetached(QStringLiteral("plasma-apply-colorscheme"),
            { light ? QStringLiteral("BreezeLight") : QStringLiteral("BreezeDark") });
    }
    applyIconTheme(light); // ours too
    emit appThemeChanged();
}

void Preferences::setShellTheme(const QString& value)
{
    setShellChoice(m_shellTheme, value, QStringLiteral("appearance/shellTheme"), &Preferences::appThemeChanged,
        { "light", "dark" });
}

// ------------------------------------------------------------ taskbar --

void Preferences::setTaskbarPosition(const QString& value)
{
    setShellChoice(m_taskbar.position, value, QStringLiteral("taskbar/position"), &Preferences::taskbarChanged,
        { "bottom", "top", "left", "right" });
}

void Preferences::setTaskbarWindowsFrom(const QString& value)
{
    setShellChoice(m_taskbar.windowsFrom, value, QStringLiteral("taskbar/windowsFrom"), &Preferences::taskbarChanged,
        { "desktop", "all" });
}

void Preferences::setTaskbarAppsOn(const QString& value)
{
    setShellChoice(
        m_taskbar.appsOn, value, QStringLiteral("taskbar/appsOn"), &Preferences::taskbarChanged, { "all", "window" });
}

void Preferences::setTaskbarClickActive(const QString& value)
{
    setShellChoice(m_taskbar.clickActive, value, QStringLiteral("taskbar/clickActive"), &Preferences::taskbarChanged,
        { "previews", "next" });
}

void Preferences::setTrayIconShown(const QString& key, bool shown)
{
    if (key.isEmpty() || m_taskbar.trayShown.contains(key) == shown) {
        return;
    }
    QStringList keys = m_taskbar.trayShown;
    if (shown) {
        keys.append(key);
    } else {
        keys.removeAll(key);
    }
    if (setShell(QStringLiteral("taskbar/trayShown"), keys)) {
        m_taskbar.trayShown = keys;
    }
    emit taskbarChanged();
}

void Preferences::setSuperNumberKeys(const QString& mode)
{
    if (mode == QLatin1String("apps") || mode == QLatin1String("desktops") || mode == QLatin1String("off")) {
        setCompositorValue(
            m_superNumberKeys, mode, QStringLiteral("super-number-keys"), mode, &Preferences::taskbarChanged);
    }
}

void Preferences::setMenuEntriesHidden(const QStringList& keys, bool hidden)
{
    // On the list in the file, under its lock: keys another writer hid
    // since Settings read it stay hidden.
    QStringList committed;
    const bool saved = saveShell([&](QSettings& staged) {
        QStringList list = staged.value(QStringLiteral("menus/hidden")).toStringList();
        list.removeAll(QString());
        for (const QString& key : keys) {
            if (key.isEmpty()) {
                continue;
            }
            list.removeAll(key);
            if (hidden) {
                list.append(key);
            }
        }
        if (list.isEmpty()) {
            staged.remove(QStringLiteral("menus/hidden"));
        } else {
            staged.setValue(QStringLiteral("menus/hidden"), list);
        }
        committed = list;
    });
    if (saved) {
        m_hiddenMenuEntries = committed;
    }
    emit menusChanged(); // a switch the write refused goes back
}

void Preferences::showAllMenuEntries()
{
    // Every key in the file, those hidden elsewhere too.
    if (saveShell([](QSettings& staged) { staged.remove(QStringLiteral("menus/hidden")); })) {
        m_hiddenMenuEntries.clear();
    }
    emit menusChanged();
}

void Preferences::setStartOption(QStringList& current, const QStringList& known, const QString& key, const QString& id,
    bool on, const QStringList& empty)
{
    if (!known.contains(id) || current.contains(id) == on) {
        return;
    }
    QStringList list;
    for (const QString& option : known) {
        if (option == id ? on : current.contains(option)) {
            list.append(option);
        }
    }
    if (setShell(key, list.isEmpty() ? empty : list)) {
        current = list;
    }
    emit startChanged();
}

void Preferences::setStartShortcut(const QString& id, bool on)
{
    setStartOption(m_startShortcuts, vela::start::shortcutIds(), QStringLiteral("start/shortcuts"), id, on);
}

void Preferences::setStartLetterOption(const QString& id, bool on)
{
    // All off is written as "none", which no option is: QSettings writes an
    // empty list as @Invalid().
    setStartOption(m_startLetterFilter, vela::start::letterFilterIds(), QStringLiteral("start/letterFilter"), id, on,
        { QStringLiteral("none") });
}

void Preferences::showInStart(const QString& desktopId)
{
    QStringList list = m_startHidden;
    if (list.removeAll(desktopId) == 0) {
        return;
    }
    // None left: no key at all, rather than an empty list QSettings can only
    // write as @Invalid().
    const bool saved = list.isEmpty()
        ? saveShell([](QSettings& staged) { staged.remove(QStringLiteral("start/hidden")); })
        : setShell(QStringLiteral("start/hidden"), list);
    if (saved) {
        m_startHidden = list;
    }
    emit startChanged();
}

void Preferences::clearAppUsage()
{
    // A new value for every press, which the shell takes as a new request
    // (AppUsage::setClearedAt): the time, or one more than the last if that
    // was this same second. A clock turned back still gives a new value.
    QSettings current = shellSettings();
    current.sync();
    const qint64 last = current.value(QStringLiteral("start/usageClearedAt"), 0).toLongLong();
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    setShell(QStringLiteral("start/usageClearedAt"), now == last ? now + 1 : now);
}

void Preferences::setStartIcon(const QString& kind, const QString& picture)
{
    if (kind != QLatin1String("vela") && kind != QLatin1String("distribution") && kind != QLatin1String("picture")) {
        return;
    }
    QList<QPair<QString, QVariant>> changes;
    if (kind == QLatin1String("picture") && !picture.isEmpty()) {
        const QString path = picture.startsWith(QLatin1String("file:")) ? QUrl(picture).toLocalFile() : picture;
        if (!path.startsWith(u'/') || !QFileInfo(path).isFile() || !QImageReader(path).canRead()) {
            return;
        }
        changes.append({ QStringLiteral("start/iconPicture"), path });
    }
    changes.append({ QStringLiteral("start/icon"), kind });
    if (!saveShell(changes)) {
        emit startChanged();
        return;
    }
    const vela::start::Icon icon = vela::start::icon(shellSettings());
    if (icon.kind != m_startIcon || icon.source != m_startIconSource) {
        m_startIcon = icon.kind;
        m_startIconSource = icon.source;
        emit startChanged();
    }
}

void Preferences::refreshStartIcon()
{
    const vela::start::Distribution distribution = vela::start::distribution();
    const vela::start::Icon icon = vela::start::icon(shellSettings());
    if (distribution.name != m_distribution.name || distribution.logo != m_distribution.logo
        || icon.kind != m_startIcon || icon.source != m_startIconSource) {
        m_distribution = distribution;
        m_startIcon = icon.kind;
        m_startIconSource = icon.source;
        emit startChanged();
    }
}

void Preferences::setClock24(bool on)
{
    if (on != m_clock.use24) {
        if (setShell(QStringLiteral("clock/hours"), on ? 24 : 12)) {
            m_clock.use24 = on;
        }
        emit clockChanged();
    }
}

void Preferences::setDateOrder(const QString& order)
{
    if (order != m_dateOrder && vela::dates::orders().contains(order)) {
        if (setShell(QStringLiteral("clock/date"), order)) {
            m_dateOrder = order;
            // Here at once, the other programs when they see the file change.
            vela::dates::Dates::instance()->refresh();
        }
        emit clockChanged();
    }
}

QString Preferences::timeFormat() const
{
    return vela::clock::timeFormat(m_clock.use24);
}

bool Preferences::markPowerDefaults()
{
    bool shellError;
    const auto policy = PowerPolicy::load(&shellError);
    if (shellError) {
        m_shellSaveFailed = true;
        publishSaveError();
        return false;
    }
    if (policy.valid && (policy.marked || policy.edit(QStringLiteral("mark"), 0))) return true;
    noteSaveFailure();
    return false;
}

void Preferences::setBatteryNotify(bool on)
{
    if (on != m_batteryNotify) {
        if (markPowerDefaults() && setShell(QStringLiteral("battery/notify"), on)) {
            m_batteryNotify = on;
        }
        emit batteryChanged();
    }
}

void Preferences::setBatteryLowLevel(int percent)
{
    if (percent < vela::battery::minimumLowLevel || percent > vela::battery::maximumLowLevel) {
        return;
    }
    if (percent != m_batteryLowLevel) {
        if (markPowerDefaults() && setShell(QStringLiteral("battery/lowLevel"), percent)) {
            m_batteryLowLevel = percent;
        }
        emit batteryChanged();
    }
}

QVariantList Preferences::batteryLowLevels() const
{
    QVariantList levels;
    bool current = false;
    for (const int level : vela::battery::lowLevels) {
        if (!current && m_batteryLowLevel < level) {
            levels.append(m_batteryLowLevel); // set by hand in the file
        }
        current |= m_batteryLowLevel <= level;
        levels.append(level);
    }
    if (!current) {
        levels.append(m_batteryLowLevel);
    }
    return levels;
}

void Preferences::setDeviceBatteryNotify(bool on)
{
    if (on != m_deviceBatteryNotify) {
        if (markPowerDefaults() && setShell(QStringLiteral("battery/devices"), on)) {
            m_deviceBatteryNotify = on;
        }
        emit batteryChanged();
    }
}

// ------------------------------------------------------- compositor --

void Preferences::publishSaveError()
{
    QStringList paths;
    if (m_shellSaveFailed) {
        paths.append(shellSettings().fileName());
    }
    if (m_compositorSaveFailed) {
        paths.append(compositorConfigPath());
    }
    if (!m_kdeSaveFailed.isEmpty()) {
        paths.append(m_kdeSaveFailed);
    }
    const QString message = paths.isEmpty() ? QString() : tr("Check that you can write %1.").arg(paths.join(u'\n'));
    if (m_saveError == message) {
        return;
    }
    m_saveError = message;
    emit saveErrorChanged();
}

void Preferences::noteSaveFailure()
{
    m_compositorSaveFailed = true;
    publishSaveError();
    if (m_reportingSaveFailure) {
        return;
    }
    const QFileInfo info(compositorConfigPath());
    if (!info.isFile() || !info.isReadable()) {
        return;
    }
    // The file is still the previous save. Memory can be older than that when
    // the watcher never attached, so read it back instead of the copy taken
    // before this attempt.
    m_reportingSaveFailure = true;
    reloadCompositor();
    m_reportingSaveFailure = false;
    m_restoredFromFile = true;
}

void Preferences::clearSaveError()
{
    m_compositorSaveFailed = false;
    publishSaveError();
}

bool Preferences::saveCompositor(const QList<QPair<QString, QString>>& changes)
{
    // The file as it is now (the compositor may have changed it), with these
    // new keys.
    const QString path = compositorConfigPath();
    QLockFile lock(path + QStringLiteral(".lock"));
    if (!QDir().mkpath(QFileInfo(path).absolutePath()) || !lock.tryLock(0)) {
        noteSaveFailure();
        return false;
    }
    const int fd = vela_config_lock_directory(QFile::encodeName(QFileInfo(path).absolutePath()).constData());
    if (fd < 0) {
        noteSaveFailure();
        return false;
    }
    const auto release = qScopeGuard([fd] { ::close(fd); });
    QStringList lines;
    {
        QFile in(path);
        if (in.open(QIODevice::ReadOnly | QIODevice::Text)) {
            lines = QString::fromUtf8(in.readAll()).split(u'\n');
            for (QString& line : lines) {
                line = modernLine(line); // the old Italian names, if the compositor hasn't changed them already
            }
            while (!lines.isEmpty() && lines.last().isEmpty()) {
                lines.removeLast();
            }
        }
    }
    if (lines.isEmpty()) {
        lines << QStringLiteral("# Vela settings (written by the Settings app)");
    }
    for (const auto& [key, value] : changes) {
        // The last line of the key: the one the compositor and the shell read.
        bool found = false;
        for (auto line = lines.rbegin(); line != lines.rend(); ++line) {
            if (line->startsWith(key + u'=')) {
                *line = key + u'=' + value;
                found = true;
                break;
            }
        }
        if (!found) {
            lines << key + u'=' + value;
        }
    }
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    // Existing settings may have been created with mode 0644.
    if (!vela::openPrivateFile(file, QIODevice::WriteOnly | QIODevice::Text)) {
        noteSaveFailure();
        return false;
    }
    const QByteArray data = (lines.join(u'\n') + u'\n').toUtf8();
    if (file.write(data) != data.size()) {
        file.cancelWriting();
        noteSaveFailure();
        return false;
    }
    if (!file.commit()) {
        noteSaveFailure();
        return false;
    }
    // The compositor rereads (and our copy of the file updates from the
    // watcher).
    clearSaveError();
    sendToCompositor("reload-config");
    return true;
}

// For these fields a changed request still writes the clamped value
// when it equals the current value.
void Preferences::setClampedNumber(int& slot, int requested, int value, const QString& key, Changed notify)
{
    if (requested != slot) {
        const int previous = slot;
        slot = value;
        keepOrRestore(saveCompositor({ { key, QString::number(value) } }), slot, previous);
        (this->*notify)();
    }
}

void Preferences::setScreenOffMinutes(int minutes)
{
    setClampedNumber(
        m_screenOffMinutes, minutes, std::max(0, minutes), QStringLiteral("screen-off"), &Preferences::idleChanged);
}

QVariantList Preferences::languages() const
{
    QVariantList entries;
    for (const QString& code : vela::language::available()) {
        QString label = QLocale(code).nativeLanguageName();
        if (label.isEmpty() || label == QLatin1String("C")) {
            label = code;
        } else if (code == QLatin1String("en")) {
            label = QStringLiteral("English");
        } else if (code == QLatin1String("pt")) {
            label = QStringLiteral("Português (Brasil)");
        } else if (code == QLatin1String("es_150") || code == QLatin1String("es-150")) {
            label = QStringLiteral("Español (Europa)");
        } else if (code.contains(u'_') || code.contains(u'-')) {
            label += QStringLiteral(" (%1)").arg(code);
        }
        entries.append(QVariantMap { { QStringLiteral("code"), code }, { QStringLiteral("text"), label } });
    }
    return entries;
}

bool Preferences::isSecretBackendInstalled(const QString& backend) const
{
    if (backend != QLatin1String("gnome") && backend != QLatin1String("kwallet")) {
        return false;
    }
    // As vela_credential_program in session/credential-compat/ensure-backend:
    // GNOME's Secret Service is GNOME Keyring or oo7 (Fedora 45's default),
    // and the paths in /run are NixOS's.
    const QStringList binaries = backend == QLatin1String("gnome")
        ? QStringList { QStringLiteral("/usr/bin/gnome-keyring-daemon"), QStringLiteral("/usr/libexec/oo7-daemon"),
              QStringLiteral("/usr/lib/oo7-daemon"), QStringLiteral("/run/wrappers/bin/gnome-keyring-daemon"),
              QStringLiteral("/run/wrappers/bin/oo7-daemon") }
        : QStringList { QStringLiteral("/usr/bin/ksecretd"), QStringLiteral("/run/current-system/sw/bin/ksecretd") };
    for (const QString& binary : binaries) {
        if (QFileInfo(binary).isExecutable()) {
            return true;
        }
    }
    return false;
}

bool Preferences::secretBackendChoiceNeeded() const
{
    // With a single provider family the session picks it on its own.
    return !m_secretBackendConfigured && isSecretBackendInstalled(QStringLiteral("kwallet"))
        && isSecretBackendInstalled(QStringLiteral("gnome"));
}

QStringList Preferences::installedSecretBackends() const
{
    QStringList installed;
    for (const auto& backend : { QStringLiteral("kwallet"), QStringLiteral("gnome") }) {
        if (isSecretBackendInstalled(backend)) {
            installed.append(backend);
        }
    }
    return installed;
}

QString Preferences::activeSecretBackend() const
{
    return qEnvironmentVariable("VELA_SECRET_BACKEND", QStringLiteral("kwallet"));
}

QString Preferences::credentialStatus() const
{
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (runtime.isEmpty()) {
        return {};
    }
    QFile status(runtime + QStringLiteral("/vela-credential-compat.status"));
    if (!status.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return {};
    }
    return QString::fromUtf8(status.readLine()).trimmed();
}

void Preferences::setSecretBackend(const QString& backend)
{
    // A package can be removed while the menu or login dialog is open.
    if (!isSecretBackendInstalled(backend)) {
        emit secretBackendChanged();
        return;
    }
    // An unconfigured first login still needs to persist an explicit KWallet
    // choice, even though KWallet is the backwards-compatible fallback.
    if (backend != m_secretBackend || !m_secretBackendConfigured) {
        const auto previous = m_secretBackend;
        const bool previouslyConfigured = m_secretBackendConfigured;
        m_secretBackend = backend;
        const bool saved = saveCompositor({ { QStringLiteral("secret-backend"), m_secretBackend } });
        if (saved) {
            m_secretBackendConfigured = true;
        } else if (!m_restoredFromFile) {
            m_secretBackend = previous;
            m_secretBackendConfigured = previouslyConfigured;
        }
        // noteSaveFailure() may have reloaded vela.conf; consume that flag
        // for this save attempt so it cannot suppress a later rollback.
        m_restoredFromFile = false;
        emit secretBackendChanged();
    }
}

void Preferences::setVisualTheme(const QString& name)
{
    // Only a name themefile.h would load: a path stays out of vela.conf.
    const QString theme = name.isEmpty() ? vela::themes::defaultTheme() : name;
    if (vela::themes::validName(theme)) {
        setCompositorValue(m_visualTheme, theme, QStringLiteral("theme"), theme, &Preferences::visualThemeChanged);
    }
}

QVariantMap Preferences::resolveTheme(const QString& name) const
{
    // The same resolution as the shell's (Appearance), without applying it:
    // the theme with the styles chosen for each surface over it.
    vela::themes::Choice choice;
    choice[vela::themes::Theme] = name;
    for (int i = vela::themes::Taskbar; i < vela::themes::LayerCount; ++i) {
        choice[i] = m_surfaceStyles.value(QLatin1String(vela::themes::layerInfo(vela::themes::Layer(i)).directory)).toString();
    }
    const vela::themes::Loaded loaded = vela::themes::load(choice);
    const vela::themes::Resolved& theme = loaded.layers[vela::themes::Theme];
    QVariantList problems;
    for (int i = 0; i < vela::themes::LayerCount; ++i) {
        const auto& layer = loaded.layers[i];
        for (const auto& problem : layer.problems) {
            problems.append(vela::themes::toVariant(problem));
        }
        if (!layer.unreadable.isEmpty()) {
            problems.append(QVariantMap { { QStringLiteral("kind"), QStringLiteral("unreadable") },
                { QStringLiteral("file"), layer.unreadable } });
        } else if (i != vela::themes::Theme && !choice[i].isEmpty() && layer.files.isEmpty()
            && layer.problems.isEmpty()) {
            problems.append(QVariantMap {
                { QStringLiteral("kind"), QStringLiteral("missing-style") }, { QStringLiteral("file"), choice[i] } });
        }
    }
    const bool usable = !theme.files.isEmpty() && theme.complete();
    const bool complete = loaded.complete(choice);
    return { { QStringLiteral("installed"), !theme.files.isEmpty() }, { QStringLiteral("usable"), usable },
        { QStringLiteral("complete"), complete },
        { QStringLiteral("tokens"), complete ? loaded.merged() : QVariantMap() },
        { QStringLiteral("problems"), problems },
        { QStringLiteral("layoutFromStyle"),
            vela::themes::setsTaskbarLayout(
                loaded.layers[vela::themes::Taskbar].tokens, m_shellTheme == QLatin1String("light")) } };
}

void Preferences::setSurfaceStyle(const QString& surface, const QString& style)
{
    const QString name = style.trimmed();
    if (!m_surfaceStyles.contains(surface) || m_surfaceStyles.value(surface).toString() == name
        || (!name.isEmpty() && !vela::themes::validName(name))) {
        return;
    }
    const QString previous = m_surfaceStyles.value(surface).toString();
    m_surfaceStyles.insert(surface, name);
    if (!saveCompositor({ { surface + QStringLiteral("-style"), name } })) {
        if (!m_restoredFromFile) {
            m_surfaceStyles.insert(surface, previous);
        }
        m_restoredFromFile = false;
    }
    emit visualThemeChanged();
}

QVariantList Preferences::styleGallery(const QString& surface) const
{
    auto gallery = vela::themes::gallery(surface);
    if (!surface.isEmpty()) {
        for (auto& item : gallery) {
            auto entry = item.toMap();
            const auto resolved =
                vela::themes::resolve(entry.value(QStringLiteral("name")).toString(), vela::themes::layerFor(surface));
            entry.insert(QStringLiteral("usable"), !resolved.files.isEmpty() && resolved.complete());
            item = entry;
        }
    }
    return gallery;
}

QVariantMap Preferences::themeSurfacePictures(const QString& theme, const QString& surface) const
{
    return vela::themes::themeSurfacePictures(theme, surface);
}

void Preferences::resetThemes()
{
    setThemeAndStyles(vela::themes::defaultTheme(), {});
}

QString Preferences::displayName(const QString& surface, const QString& name) const
{
    return vela::themes::displayName(surface, name);
}

/** Create the user's theme/style directory and diagnose unavailable or failed openers. */
void Preferences::openThemesFolder(const QString& surface)
{
    const vela::themes::Layer layer = vela::themes::layerFor(surface);
    if (layer >= vela::themes::LayerCount) {
        return;
    }
    // Made, it is watched at once: the watcher keeps an eye on the directory
    // above it while it doesn't exist (watchThemes()).
    const QString dir = vela::themes::userDirectory(layer);
    if (!QDir().mkpath(dir)) {
        qWarning("vela-settings: cannot create themes folder: %s", qPrintable(dir));
        return;
    }
    const QString opener = QStandardPaths::findExecutable(QStringLiteral("xdg-open"));
    if (opener.isEmpty()) {
        qWarning("vela-settings: cannot open themes folder: xdg-open is unavailable (install xdg-utils)");
        return;
    }
    if (!vela::process::startDetached(opener, { dir })) {
        qWarning("vela-settings: failed to start xdg-open for %s", qPrintable(dir));
    }
}

void Preferences::setThemeAndStyles(const QString& theme, const QVariantMap& styles)
{
    // A theme name vela.conf had by hand and Vela can't load stays as it is;
    // the styles come back all the same.
    const QString name = theme.isEmpty() ? vela::themes::defaultTheme() : theme;
    const QString previousTheme = m_visualTheme;
    const QVariantMap previousStyles = m_surfaceStyles;
    QList<QPair<QString, QString>> changes;
    if (vela::themes::validName(name)) {
        m_visualTheme = name;
        changes.append({ QStringLiteral("theme"), name });
    }
    for (auto it = m_surfaceStyles.begin(); it != m_surfaceStyles.end(); ++it) {
        const QString style = styles.value(it.key()).toString().trimmed();
        it.value() = style.isEmpty() || vela::themes::validName(style) ? style : QString();
        changes.append({ it.key() + QStringLiteral("-style"), it.value().toString() });
    }
    if (!saveCompositor(changes)) {
        if (!m_restoredFromFile) {
            m_visualTheme = previousTheme;
            m_surfaceStyles = previousStyles;
        }
        m_restoredFromFile = false;
    }
    emit visualThemeChanged();
}

bool Preferences::saveLayouts()
{
    QStringList layouts, variants;
    for (const QVariant& value : std::as_const(m_layouts)) {
        const QVariantMap entry = value.toMap();
        layouts << entry.value(QStringLiteral("layout")).toString();
        variants << entry.value(QStringLiteral("variant")).toString();
    }
    return saveCompositor({ { QStringLiteral("keyboard-layout"), layouts.join(u',') },
        { QStringLiteral("keyboard-variant"), variants.join(u',') } });
}

void Preferences::addKeyboardLayout(const QString& layout, const QString& variant)
{
    // More than XKB's v1 keymaps hold would be ignored (docs/keyboard.md §5.1).
    if (m_layouts.size() >= KeyboardLayouts::MaxLayouts) {
        return;
    }
    for (const QVariant& value : std::as_const(m_layouts)) {
        const QVariantMap entry = value.toMap();
        if (entry[QStringLiteral("layout")] == layout && entry[QStringLiteral("variant")] == variant) {
            return;
        }
    }
    m_layouts.append(QVariantMap { { QStringLiteral("layout"), layout }, { QStringLiteral("variant"), variant } });
    if (!saveLayouts()) {
        if (!m_restoredFromFile) {
            m_layouts.removeLast();
        }
        m_restoredFromFile = false;
    }
    emit keyboardChanged();
}

void Preferences::removeKeyboardLayout(int index)
{
    if (index >= 0 && index < m_layouts.size()) {
        const QVariant previous = m_layouts.at(index);
        m_layouts.removeAt(index);
        if (!saveLayouts()) {
            if (!m_restoredFromFile) {
                m_layouts.insert(index, previous);
            }
            m_restoredFromFile = false;
        }
        emit keyboardChanged();
    }
}

void Preferences::moveKeyboardLayoutUp(int index)
{
    if (index > 0 && index < m_layouts.size()) {
        m_layouts.swapItemsAt(index, index - 1);
        if (!saveLayouts()) {
            if (!m_restoredFromFile) {
                m_layouts.swapItemsAt(index, index - 1);
            }
            m_restoredFromFile = false;
        }
        emit keyboardChanged();
    }
}

void Preferences::setNumLock(const QString& mode)
{
    if (mode == QLatin1String("off") || mode == QLatin1String("on") || mode == QLatin1String("last")) {
        setCompositorValue(m_numLock, mode, QStringLiteral("numlock"), mode, &Preferences::keyboardChanged);
    }
}

// Writes the whole option list to vela.conf, the system's options it was
// showing included, so the compositor then takes Settings' alone.
void Preferences::setKeyChoice(KeyControl which, const QString& value)
{
    // On the list as it is now: another writer may have added an option
    // since vela.conf was last loaded, and this write replaces the key.
    const QStringList shown = m_keyboardOptions;
    const QStringList current = currentKeyboardOptions();
    const QStringList changed = vela::keyboardoptions::withValue(current, which, value);
    if (value == vela::keyboardoptions::value(current, which) || changed == current) {
        if (current != shown) {
            m_keyboardOptions = current;
            emit keyboardChanged();
        }
        return; // already so, or a value the control doesn't offer
    }
    m_keyboardOptions = changed;
    keepOrRestore(saveCompositor({ { QStringLiteral("keyboard-options"), m_keyboardOptions.join(u',') } }),
        m_keyboardOptions, shown);
    emit keyboardChanged();
}

void Preferences::setRepeatDelay(int ms)
{
    setClampedNumber(m_repeatDelay, ms, std::clamp(ms, 100, 2000), QStringLiteral("keyboard-repeat-delay"),
        &Preferences::keyboardChanged);
}

void Preferences::setRepeatRate(int perSecond)
{
    setClampedNumber(m_repeatRate, perSecond, std::clamp(perSecond, 1, 100), QStringLiteral("keyboard-repeat-rate"),
        &Preferences::keyboardChanged);
}

// ------------------------------------------- night light and accessibility --

void Preferences::setNightTemperature(int kelvin)
{
    kelvin = std::clamp((kelvin + 50) / 100 * 100, VELA_NIGHT_KELVIN_MIN, VELA_NIGHT_KELVIN_MAX);
    setCompositorValue(m_nightTemperature, kelvin, QStringLiteral("night-light-temperature"), QString::number(kelvin),
        &Preferences::nightLightChanged);
}

void Preferences::setNightFrom(const QString& time)
{
    if (QTime::fromString(time, QStringLiteral("HH:mm")).isValid()) {
        setCompositorValue(
            m_nightFrom, time, QStringLiteral("night-light-from"), time, &Preferences::nightLightChanged);
    }
}

void Preferences::setNightTo(const QString& time)
{
    if (QTime::fromString(time, QStringLiteral("HH:mm")).isValid()) {
        setCompositorValue(m_nightTo, time, QStringLiteral("night-light-to"), time, &Preferences::nightLightChanged);
    }
}

void Preferences::setDirectScanout(const QString& mode)
{
    if (mode == QLatin1String("auto") || mode == QLatin1String("no")) {
        setCompositorValue(
            m_directScanout, mode, QStringLiteral("direct-scanout"), mode, &Preferences::accessibilityChanged);
    }
}

void Preferences::setMagnifier(bool on)
{
    if (on != m_magnifier) {
        m_magnifier = on;
        sendToCompositor(on ? "magnifier on" : "magnifier off");
        emit accessibilityChanged();
    }
}

void Preferences::setAnimationDuration(int percent)
{
    percent = qBound(50, percent, 300);
    setCompositorValue(m_animationDuration, percent, QStringLiteral("animation-duration"), QString::number(percent),
        &Preferences::accessibilityChanged);
}

// ---------------------------------------------------- mouse and touchpad --

void Preferences::setMouseSpeed(int value)
{
    value = std::clamp(value, 1, 20);
    setCompositorValue(m_mouseSpeed, value, QStringLiteral("mouse-speed"), QString::number(value));
}

void Preferences::setMouseLeftHanded(bool on)
{
    setCompositorValue(m_mouseLeftHanded, on, QStringLiteral("mouse-primary-button"),
        on ? QStringLiteral("right") : QStringLiteral("left"));
}

void Preferences::setWheelLines(int lines)
{
    lines = std::clamp(lines, 1, 20);
    setCompositorValue(m_wheelLines, lines, QStringLiteral("mouse-scroll-lines"), QString::number(lines));
}

void Preferences::setTouchpadSpeed(int value)
{
    value = std::clamp(value, 1, 20);
    setCompositorValue(m_touchpadSpeed, value, QStringLiteral("touchpad-speed"), QString::number(value));
}

// ------------------------------------------------------------- touchscreen --

namespace {

bool validTouchOutput(const QString& name)
{
    return name.toUtf8().size() < VELA_TOUCH_OUTPUT_SIZE && !name.contains(u'\n') && !name.contains(u'\r')
        && !name.contains(QChar::Null);
}

// Normalize only the seven gesture keys. A malformed entry on one edge
// falls back to that edge's own action and never changes another setting.
QString touchGesture(const QString& key, const QString& action)
{
    const QByteArray text = action.toUtf8();
    for (const auto& edge : vela_touch_edges) {
        if (key == QLatin1String(edge.key)) {
            return QString::fromLatin1(vela_touch_actions[vela_touch_edge_action(text.constData(), edge.fallback)]);
        }
    }
    if (key == QLatin1String("touchscreen-edge-fullscreen")) {
        const auto mode = vela_touch_fullscreen(text.constData());
        return mode == VELA_FULLSCREEN_DIRECT ? QStringLiteral("yes")
            : mode == VELA_FULLSCREEN_OFF     ? QStringLiteral("no")
                                              : QStringLiteral("tab");
    }
    if (key == QLatin1String("touchscreen-three-fingers") || key == QLatin1String("touchscreen-four-fingers")) {
        const auto fallback =
            key == QLatin1String("touchscreen-three-fingers") ? VELA_TOUCH_THREE_FINGERS : VELA_TOUCH_FOUR_FINGERS;
        const auto swipe = vela_swipe_parse(text.constData(), fallback);
        return swipe == VELA_SWIPE_APP    ? QStringLiteral("app")
            : swipe == VELA_SWIPE_DESKTOP ? QStringLiteral("desktop")
                                          : QStringLiteral("no");
    }
    return {};
}

} // namespace

void Preferences::readTouchSettings()
{
    const auto flag = [this](const QString& key, bool fallback) {
        const QString value = m_compositor.value(key);
        return value.isEmpty()
            ? fallback
            : value == QLatin1String("yes") || value == QLatin1String("1") || value == QLatin1String("true");
    };
    m_touchscreen = flag(touchscreenKey(), true);
    const QString output = m_compositor.value(QStringLiteral("touchscreen-output"));
    m_touchscreenOutput = validTouchOutput(output) ? output : QString();
    m_touchHold = flag(touchHoldKey(), true);
    m_touchHoldTime = vela_touch_hold_time(m_compositor.value(QStringLiteral("touch-hold-time")).toUtf8().constData());
    m_touchDoubleTapTime =
        vela_touch_double_tap_time(m_compositor.value(QStringLiteral("touch-double-tap-time")).toUtf8().constData());
    m_touchTolerance = vela_touch_tolerance(m_compositor.value(QStringLiteral("touch-tolerance")).toUtf8().constData());
    m_touchIndicator = flag(touchIndicatorKey(), false);
    const auto read = [this](const QString& key) {
        m_touchGestures.insert(key, touchGesture(key, m_compositor.value(key)));
    };
    for (const auto& edge : vela_touch_edges) {
        read(QString::fromLatin1(edge.key));
    }
    read(QStringLiteral("touchscreen-edge-fullscreen"));
    read(QStringLiteral("touchscreen-three-fingers"));
    read(QStringLiteral("touchscreen-four-fingers"));
}

QVariantMap Preferences::touchLimits() const
{
    return {
        { QStringLiteral("touchHoldTimeMin"), VELA_TOUCH_HOLD_MS_MIN },
        { QStringLiteral("touchHoldTimeMax"), VELA_TOUCH_HOLD_MS_MAX },
        { QStringLiteral("touchDoubleTapTimeMin"), VELA_TOUCH_DOUBLE_TAP_MS_MIN },
        { QStringLiteral("touchDoubleTapTimeMax"), VELA_TOUCH_DOUBLE_TAP_MS_MAX },
        { QStringLiteral("touchToleranceMin"), VELA_TOUCH_TOLERANCE_MIN },
        { QStringLiteral("touchToleranceMax"), VELA_TOUCH_TOLERANCE_MAX },
    };
}

void Preferences::setTouchscreenOutput(const QString& value)
{
    if (!validTouchOutput(value)) {
        return;
    }
    setCompositorValue(m_touchscreenOutput, value, QStringLiteral("touchscreen-output"), value);
}

void Preferences::setTouchHoldTime(int value)
{
    value = std::clamp(value, VELA_TOUCH_HOLD_MS_MIN, VELA_TOUCH_HOLD_MS_MAX);
    setCompositorValue(m_touchHoldTime, value, QStringLiteral("touch-hold-time"), QString::number(value));
}

void Preferences::setTouchDoubleTapTime(int value)
{
    value = std::clamp(value, VELA_TOUCH_DOUBLE_TAP_MS_MIN, VELA_TOUCH_DOUBLE_TAP_MS_MAX);
    setCompositorValue(m_touchDoubleTapTime, value, QStringLiteral("touch-double-tap-time"), QString::number(value));
}

void Preferences::setTouchTolerance(int value)
{
    value = std::clamp(value, VELA_TOUCH_TOLERANCE_MIN, VELA_TOUCH_TOLERANCE_MAX);
    setCompositorValue(m_touchTolerance, value, QStringLiteral("touch-tolerance"), QString::number(value));
}

void Preferences::setTouchGesture(const QString& key, const QString& action)
{
    if (!m_touchGestures.contains(key) || touchGesture(key, action) != action) {
        return;
    }
    QVariantMap updated = m_touchGestures;
    updated.insert(key, action);
    setCompositorValue(m_touchGestures, updated, key, action);
}

// --------------------------------------------------------------- clipboard --

void Preferences::clearClipboard()
{
    // To the shell, on its socket.
    const QString runtimeDir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    const QString display = qEnvironmentVariable("WAYLAND_DISPLAY", QStringLiteral("wayland-0"));
    QLocalSocket socket;
    socket.connectToServer(runtimeDir + QStringLiteral("/vela-shell-") + display + QStringLiteral(".sock"));
    if (socket.waitForConnected(200)) {
        socket.write("clipboard-clear\n");
        socket.waitForBytesWritten(200);
    }
}

#include "moc_preferences.cpp"
