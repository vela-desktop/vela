// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// vela::kde (common/src/kdeconfig.h): KDE's configuration files read and
// written as KConfig does, and the D-Bus messages KDE apps listen to.

#include "kdeconfig.h"

#include <QByteArrayList>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QProcess>
#include <QScopeGuard>
#include <QLockFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <sys/stat.h>
#include <unistd.h>

namespace {

QByteArray contents(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool put(const QString& path, const QByteArray& data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(data) == data.size();
}

// Records the D-Bus signals it is connected to.
class Recorder : public QObject {
    Q_OBJECT
public:
    QList<QDBusMessage> messages;
public slots:
    void record(const QDBusMessage& message) { messages.append(message); }
};

} // namespace

class KdeConfigTest : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;

    QString path(const QString& name = QStringLiteral("kdeglobals")) const { return m_dir.filePath(name); }
    // The cascade's files: the user's directory, and two XDG_CONFIG_DIRS.
    QString config(const QString& name) const { return m_dir.filePath(QStringLiteral("config/") + name); }
    QString system(int which, const QString& name) const
    {
        return m_dir.filePath(QStringLiteral("system%1/").arg(which) + name);
    }

private slots:
    void initTestCase()
    {
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(m_dir.filePath(QStringLiteral("config"))));
        qputenv("XDG_CONFIG_DIRS",
            QFile::encodeName(
                m_dir.filePath(QStringLiteral("system1")) + u':' + m_dir.filePath(QStringLiteral("system2"))));
    }

    void init() { QFile::remove(path()); }

    // Plasma's own kdeglobals: the font is one comma-separated value in the
    // real [General] section (QSettings read it as a list, and as
    // "%General").
    void readsCommaValuesInGeneral()
    {
        QVERIFY(put(path(),
            "[General]\nfont=Noto Sans,14,-1,5,700,0,0,0,0,0\nmenuFont = Inter,10,-1,5,400,0,0,0,0,0 \n\n"
            "[WM]\nactiveFont=Noto Sans,11,-1,5,700,0,0,0,0,0\n"));
        QCOMPARE(vela::kde::read(path(), QStringLiteral("General"), QStringLiteral("font")),
            QStringLiteral("Noto Sans,14,-1,5,700,0,0,0,0,0"));
        QCOMPARE(vela::kde::read(path(), QStringLiteral("General"), QStringLiteral("menuFont")),
            QStringLiteral("Inter,10,-1,5,400,0,0,0,0,0"));
        QCOMPARE(vela::kde::read(path(), QStringLiteral("WM"), QStringLiteral("activeFont")),
            QStringLiteral("Noto Sans,11,-1,5,700,0,0,0,0,0"));
        QCOMPARE(vela::kde::read(path(), QStringLiteral("WM"), QStringLiteral("font")), std::nullopt);
        QCOMPARE(vela::kde::read(path(), QStringLiteral("Icons"), QStringLiteral("Theme")), std::nullopt);
        QCOMPARE(vela::kde::read(path(QStringLiteral("missing")), QStringLiteral("General"), QStringLiteral("font")),
            std::nullopt);
    }

    void readsAsKConfigDoes()
    {
        QVERIFY(put(path(),
            "# a comment\n[Icons]\nTheme=first\nTheme[it]=localized\nTheme=Papirus\\sDark\\s\n"
            "[Icons][Sub]\nTheme=subgroup\n"
            "[Mouse][$i]\ncursorTheme[$i]=locked\n"
            "[Deleted]\nkey[$d]=\n"
            "[Escapes]\nkey=a\\\\b\\tc\\x41\\q\n"));
        // The last line of the key wins; a locale and a subgroup are not it.
        QCOMPARE(
            vela::kde::read(path(), QStringLiteral("Icons"), QStringLiteral("Theme")), QStringLiteral("Papirus Dark "));
        // Immutable is still readable; deleted is missing.
        QCOMPARE(
            vela::kde::read(path(), QStringLiteral("Mouse"), QStringLiteral("cursorTheme")), QStringLiteral("locked"));
        QCOMPARE(vela::kde::read(path(), QStringLiteral("Deleted"), QStringLiteral("key")), std::nullopt);
        QCOMPARE(
            vela::kde::read(path(), QStringLiteral("Escapes"), QStringLiteral("key")), QStringLiteral("a\\b\tcA\\q"));
    }

    // The cascade KConfig reads: the user's file over a Global Theme's
    // (kdedefaults) over the system's (XDG_CONFIG_DIRS), key by key, and what
    // below is immutable over everything above it.
    void readsTheCascade()
    {
        QVERIFY(put(config(QStringLiteral("kdeglobals")), "[Icons]\nTheme=user\n[General]\nfont[$d]=\n"));
        QVERIFY(put(config(QStringLiteral("kdedefaults/kdeglobals")),
            "[Icons]\nTheme=global-theme\n[General]\nfont=Theme Font,10\nmenuFont=Theme Menu,9\n"));
        QVERIFY(put(
            system(1, QStringLiteral("kdeglobals")), "[General]\nmenuFont=System Menu,9\nsmallestReadableFont=S,8\n"));
        QCOMPARE(vela::kde::configFiles(QStringLiteral("kdeglobals")),
            (QStringList { config(QStringLiteral("kdeglobals")), config(QStringLiteral("kdedefaults/kdeglobals")),
                system(1, QStringLiteral("kdeglobals")), system(2, QStringLiteral("kdeglobals")) }));
        const auto read = [](const char* group, const char* key) {
            return vela::kde::readConfig(QStringLiteral("kdeglobals"), QLatin1String(group), QLatin1String(key));
        };
        QCOMPARE(read("Icons", "Theme"), QStringLiteral("user"));
        QCOMPARE(read("General", "font"), std::nullopt); // deleted by the user
        QCOMPARE(read("General", "menuFont"), QStringLiteral("Theme Menu,9"));
        QCOMPARE(read("General", "smallestReadableFont"), QStringLiteral("S,8"));
        // Immutable in the least important file: nothing above changes it.
        QVERIFY(put(system(2, QStringLiteral("kdeglobals")), "[Icons]\nTheme[$i]=admin\n"));
        QCOMPARE(read("Icons", "Theme"), QStringLiteral("admin"));
        QCOMPARE(read("General", "menuFont"), QStringLiteral("Theme Menu,9"));
        QVERIFY(put(system(2, QStringLiteral("kdeglobals")), "[$i]\n[General]\nmenuFont=Locked,9\n"));
        QCOMPARE(read("General", "menuFont"), QStringLiteral("Locked,9"));
        QCOMPARE(read("Icons", "Theme"), std::nullopt);
        // A missing file of the cascade is skipped.
        QVERIFY(QFile::remove(system(2, QStringLiteral("kdeglobals"))));
        QCOMPARE(read("Icons", "Theme"), QStringLiteral("user"));
    }

    // KConfig's deleted key "key[$d]" (no '=') hides the files below, and a
    // reset removes it with the key's other lines; an immutable entry keeps
    // its value over the same key later in the file.
    void deletedAndImmutableEntries()
    {
        for (const QByteArray& deleted : { QByteArray("Theme[$d]"), QByteArray("Theme[$d]=") }) {
            QVERIFY(put(config(QStringLiteral("kdeglobals")), "[Icons]\n" + deleted + "\n"));
            QVERIFY(put(config(QStringLiteral("kdedefaults/kdeglobals")), "[Icons]\nTheme=breeze\n"));
            QCOMPARE(
                vela::kde::readConfig(QStringLiteral("kdeglobals"), QStringLiteral("Icons"), QStringLiteral("Theme")),
                std::nullopt);
        }
        QVERIFY(put(path(), "[Icons]\nTheme[$d]\nOther=x\n"));
        QVERIFY(vela::kde::write(path(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), std::nullopt } }));
        QCOMPARE(contents(path()), QByteArray("[Icons]\nOther=x\n"));
        QVERIFY(put(path(), "[Icons]\nTheme[$d]\nOther=x\n"));
        QVERIFY(
            vela::kde::write(path(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("a") } }));
        QCOMPARE(contents(path()), QByteArray("[Icons]\nTheme=a\nOther=x\n"));
        // A line without '=' that isn't a deletion is no entry, and stays.
        QVERIFY(put(path(), "[Icons]\nTheme\nTheme=b\n"));
        QCOMPARE(vela::kde::read(path(), QStringLiteral("Icons"), QStringLiteral("Theme")), QStringLiteral("b"));

        QVERIFY(put(path(), "[Icons]\nTheme[$i]=locked\nTheme=later\nOther=first\nOther=last\n"));
        QCOMPARE(vela::kde::read(path(), QStringLiteral("Icons"), QStringLiteral("Theme")), QStringLiteral("locked"));
        QCOMPARE(vela::kde::read(path(), QStringLiteral("Icons"), QStringLiteral("Other")), QStringLiteral("last"));
        QVERIFY(put(path(), "[Icons][$i]\nTheme=locked\n[Icons]\nTheme=later\n"));
        QCOMPARE(vela::kde::read(path(), QStringLiteral("Icons"), QStringLiteral("Theme")), QStringLiteral("locked"));
        QFile::remove(config(QStringLiteral("kdeglobals")));
        QFile::remove(config(QStringLiteral("kdedefaults/kdeglobals")));
    }

    // The last line keeps its terminator: none when it had none and is
    // untouched, and a write that changes nothing leaves the file as it is.
    void writeKeepsTheLastLinesNewline()
    {
        QVERIFY(put(path(), "[Icons]\nTheme=a\n# tail"));
        QVERIFY(
            vela::kde::write(path(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("a") } }));
        QCOMPARE(contents(path()), QByteArray("[Icons]\nTheme=a\n# tail"));
        QVERIFY(
            vela::kde::write(path(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("b") } }));
        QCOMPARE(contents(path()), QByteArray("[Icons]\nTheme=b\n# tail"));
        QVERIFY(put(path(), "[Icons]\nTheme=a"));
        QVERIFY(
            vela::kde::write(path(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("c") } }));
        QCOMPARE(contents(path()), QByteArray("[Icons]\nTheme=c\n"));
    }

    // A FIFO where the file should be: never waited on, read as no file and
    // never written over.
    void aFifoIsNeverWaitedOn()
    {
        const QString fifo = path(QStringLiteral("kcminputrc"));
        QFile::remove(fifo);
        QCOMPARE(::mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
        const auto restore = qScopeGuard([&] { QFile::remove(fifo); });
        QCOMPARE(vela::kde::read(fifo, QStringLiteral("Mouse"), QStringLiteral("cursorTheme")), std::nullopt);
        QVERIFY(!vela::kde::write(
            fifo, { { QStringLiteral("Mouse"), QStringLiteral("cursorTheme"), QStringLiteral("a") } }));
        QVERIFY(QFileInfo(fifo).isFile() == false);
    }

    // The cursor size as the compositor takes it, no space around it; both
    // keys of kcminputrc from one read of each file.
    void cursorAsTheCompositorTakesIt()
    {
        QCOMPARE(vela::kde::cursorSizeOf(QStringLiteral("48")), 48);
        QCOMPARE(vela::kde::cursorSizeOf(QStringLiteral("+48")), 48);
        QCOMPARE(vela::kde::cursorSizeOf(QStringLiteral("48 ")), std::nullopt);
        QCOMPARE(vela::kde::cursorSizeOf(QStringLiteral(" 48")), std::nullopt);
        QCOMPARE(vela::kde::cursorSizeOf(QStringLiteral("7")), std::nullopt);
        QCOMPARE(vela::kde::cursorSizeOf(QString()), std::nullopt);
        QVERIFY(put(config(QStringLiteral("kcminputrc")), "[Mouse]\ncursorTheme=Breeze_Light\ncursorSize=48\\s\n"));
        QVERIFY(put(config(QStringLiteral("kdedefaults/kcminputrc")), "[Mouse]\ncursorSize=36\n"));
        const vela::kde::ConfiguredCursor cursor = vela::kde::configuredCursor();
        QCOMPARE(cursor.theme, QStringLiteral("Breeze_Light"));
        QCOMPARE(cursor.size, std::nullopt); // "48 " counts as no size, as in the compositor
        const QList<std::optional<QString>> both = vela::kde::read(vela::kde::configFiles(QStringLiteral("kcminputrc")),
            QStringLiteral("Mouse"), { QStringLiteral("cursorTheme"), QStringLiteral("cursorSize") });
        QCOMPARE(both.size(), 2);
        QCOMPARE(both[0], QStringLiteral("Breeze_Light"));
        QCOMPARE(both[1], QStringLiteral("48 "));
        QFile::remove(config(QStringLiteral("kcminputrc")));
        QFile::remove(config(QStringLiteral("kdedefaults/kcminputrc")));
    }

    // The user's file, refused when the system makes the key immutable:
    // KDE would ignore it.
    void writeConfigRespectsTheSystemsLock_data()
    {
        QTest::addColumn<QByteArray>("system");
        QTest::addColumn<bool>("written");
        QTest::newRow("file") << QByteArray("[$i]\n") << false;
        QTest::newRow("group") << QByteArray("[Icons][$i]\nTheme=admin\n") << false;
        QTest::newRow("key") << QByteArray("[Icons]\nTheme[$i]=admin\n") << false;
        QTest::newRow("another key") << QByteArray("[Icons]\nOther[$i]=admin\n") << true;
        QTest::newRow("another group") << QByteArray("[Mouse][$i]\ncursorTheme=admin\n") << true;
    }

    void writeConfigRespectsTheSystemsLock()
    {
        QFETCH(QByteArray, system);
        QFETCH(bool, written);
        QFile::remove(config(QStringLiteral("kdeglobals")));
        QVERIFY(put(this->system(1, QStringLiteral("kdeglobals")), system));
        QCOMPARE(vela::kde::writeConfig(QStringLiteral("kdeglobals"),
                     { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("mine") } }),
            written);
        QCOMPARE(QFile::exists(config(QStringLiteral("kdeglobals"))), written);
        QVERIFY(QFile::remove(this->system(1, QStringLiteral("kdeglobals"))));
    }

    // A key removed ("the system's default"): every line of it, nothing
    // else, and no file made when there is none.
    void writeRemovesAKey()
    {
        QVERIFY(put(path(), "[Mouse]\ncursorTheme=a\ncursorSize=32\n[Other]\ncursorTheme=x\n[Mouse]\ncursorTheme=b\n"));
        QVERIFY(vela::kde::write(path(), { { QStringLiteral("Mouse"), QStringLiteral("cursorTheme"), std::nullopt } }));
        QCOMPARE(contents(path()), QByteArray("[Mouse]\ncursorSize=32\n[Other]\ncursorTheme=x\n[Mouse]\n"));
        QVERIFY(vela::kde::write(path(), { { QStringLiteral("Mouse"), QStringLiteral("cursorTheme"), std::nullopt } }));
        const QString none = path(QStringLiteral("none"));
        QVERIFY(vela::kde::write(none, { { QStringLiteral("Mouse"), QStringLiteral("cursorTheme"), std::nullopt } }));
        QVERIFY(!QFile::exists(none));
    }

    // A line that isn't UTF-8 (written by something else) stays as it was.
    void writeKeepsBytesThatArentUtf8()
    {
        const QByteArray latin1 = "[General]\nName=Caf\xe9\n[Icons]\nTheme=a\n";
        QVERIFY(put(path(), latin1));
        QVERIFY(
            vela::kde::write(path(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("b") } }));
        QCOMPARE(contents(path()), QByteArray("[General]\nName=Caf\xe9\n[Icons]\nTheme=b\n"));
    }

    void escapesRoundTrip()
    {
        // "\xNN" are bytes of UTF-8, as KConfig reads them.
        QCOMPARE(vela::kde::unescape(QStringLiteral("Caf\\xc3\\xa9")), QStringLiteral("Caf\u00e9"));
        const QStringList values { QStringLiteral(" leading and trailing "), QStringLiteral("back\\slash"),
            QStringLiteral("tab\tnew\nline\rcr"), QStringLiteral("bell\x07"), QStringLiteral("My,Cursor;Theme"),
            QStringLiteral("Noto Sans,10,-1,5,400,0,0,0,0,0,0,0,0,0,0,1") };
        for (const QString& value : values) {
            QCOMPARE(vela::kde::unescape(vela::kde::escape(value)), value);
            QVERIFY(vela::kde::write(path(), { { QStringLiteral("General"), QStringLiteral("key"), value } }));
            QCOMPARE(vela::kde::read(path(), QStringLiteral("General"), QStringLiteral("key")), value);
        }
        // Commas stay as they are: no quotes for KDE to keep.
        QCOMPARE(vela::kde::escape(QStringLiteral("My,Cursor")), QStringLiteral("My,Cursor"));
        QCOMPARE(vela::kde::escape(QStringLiteral(" a ")), QStringLiteral("\\sa\\s"));
        // "\\x" with no two hex digits after it: kept, as KConfig keeps it.
        QCOMPARE(vela::kde::unescape(QStringLiteral("a\\xZZb")), QStringLiteral("a\\xZZb"));
        QCOMPARE(vela::kde::unescape(QStringLiteral("a\\x4")), QStringLiteral("a\\x4"));
        QCOMPARE(vela::kde::unescape(QStringLiteral("a\\")), QStringLiteral("a\\"));
    }

    // Lines KConfig itself doesn't understand: a group with no closing
    // bracket names none, and a line with no key is kept where it is, and
    // still belongs to its group.
    void oddLinesAreKept()
    {
        const QByteArray before = "[General]\nfont=A\n# note\nnot an entry\n=no key\n[broken\nfont=hidden\n";
        QVERIFY(put(path(), before));
        QCOMPARE(vela::kde::read(path(), QStringLiteral("General"), QStringLiteral("font")), QStringLiteral("A"));
        QCOMPARE(vela::kde::read(path(), QStringLiteral("broken"), QStringLiteral("font")), std::nullopt);
        QVERIFY(vela::kde::write(
            path(), { { QStringLiteral("General"), QStringLiteral("menuFont"), QStringLiteral("B") } }));
        QCOMPARE(contents(path()),
            QByteArray("[General]\nfont=A\n# note\nnot an entry\n=no key\nmenuFont=B\n[broken\nfont=hidden\n"));
    }

    // Nothing to change: no file made, and a file that already says it is
    // not replaced (same inode, so a link or a watcher sees no change).
    void writeWithNothingNewLeavesTheFile()
    {
        QVERIFY(vela::kde::write(path(), {}));
        QVERIFY(!QFile::exists(path()));

        QVERIFY(put(path(), "[Icons]\nTheme=a\n"));
        struct stat before = {};
        QCOMPARE(::stat(QFile::encodeName(path()).constData(), &before), 0);
        QVERIFY(
            vela::kde::write(path(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("a") } }));
        struct stat after = {};
        QCOMPARE(::stat(QFile::encodeName(path()).constData(), &after), 0);
        QCOMPARE(after.st_ino, before.st_ino);
        QCOMPARE(contents(path()), QByteArray("[Icons]\nTheme=a\n"));
    }

    // Everything else stays byte for byte: other groups, comments, locale
    // keys, flags, the order of the lines.
    void writeKeepsTheRestOfTheFile()
    {
        const QByteArray before = "# kept\n[General]\nColorScheme=BreezeDark\nfont=Old,10,-1,5,400,0,0,0,0,0\n"
                                  "font[it]=Localized\n\n[KDE]\nSingleClick=false\n";
        QVERIFY(put(path(), before));
        QVERIFY(vela::kde::write(path(),
            { { QStringLiteral("General"), QStringLiteral("font"), QStringLiteral("New,10,-1,5,400,0,0,0,0,0") } }));
        QCOMPARE(contents(path()),
            QByteArray("# kept\n[General]\nColorScheme=BreezeDark\nfont=New,10,-1,5,400,0,0,0,0,0\n"
                       "font[it]=Localized\n\n[KDE]\nSingleClick=false\n"));
    }

    void writeAddsMissingKeysAndGroups()
    {
        QVERIFY(put(path(), "[General]\nColorScheme=BreezeDark\n\n[KDE]\nSingleClick=false\n"));
        QVERIFY(vela::kde::write(path(),
            { { QStringLiteral("General"), QStringLiteral("menuFont"), QStringLiteral("A,9") },
                { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("breeze") } }));
        // At the end of its group (before the blank line), or a new group at
        // the end of the file.
        QCOMPARE(contents(path()),
            QByteArray("[General]\nColorScheme=BreezeDark\nmenuFont=A,9\n\n[KDE]\nSingleClick=false\n\n"
                       "[Icons]\nTheme=breeze\n"));
    }

    void writeCreatesTheFile()
    {
        const QString nested = m_dir.filePath(QStringLiteral("new/dir/kcminputrc"));
        QVERIFY(vela::kde::write(nested,
            { { QStringLiteral("Mouse"), QStringLiteral("cursorTheme"), QStringLiteral("Bibata-Modern-Ice") } }));
        QCOMPARE(contents(nested), QByteArray("[Mouse]\ncursorTheme=Bibata-Modern-Ice\n"));
        QVERIFY(!QFile::exists(nested + QStringLiteral(".lock")));
    }

    void writeRewritesEveryLineOfTheKey()
    {
        QVERIFY(put(path(), "[Icons]\nTheme=a\n[Other]\nTheme=x\n[Icons]\nTheme=b\n"));
        QVERIFY(
            vela::kde::write(path(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("c") } }));
        QCOMPARE(contents(path()), QByteArray("[Icons]\nTheme=c\n[Other]\nTheme=x\n[Icons]\nTheme=c\n"));
    }

    // KDE's immutable marks ([$i] on the file, the group or the key): the
    // administrator's choice. Nothing is written, not even the other
    // entries of the same call.
    void immutableIsLeftAlone_data()
    {
        QTest::addColumn<QByteArray>("before");
        QTest::newRow("file") << QByteArray("[$i]\n[Icons]\nTheme=a\n");
        QTest::newRow("group") << QByteArray("[Icons][$i]\nTheme=a\n");
        QTest::newRow("key") << QByteArray("[Icons]\nTheme[$i]=a\n");
    }

    void immutableIsLeftAlone()
    {
        QFETCH(QByteArray, before);
        QVERIFY(put(path(), before));
        QVERIFY(!vela::kde::write(path(),
            { { QStringLiteral("General"), QStringLiteral("font"), QStringLiteral("A") },
                { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("b") } }));
        QCOMPARE(contents(path()), before);
    }

    void failedWriteLeavesTheFile()
    {
        if (geteuid() == 0) {
            QSKIP("Root bypasses Unix permissions.");
        }
        const QByteArray before = "[Icons]\nTheme=a\n";
        QVERIFY(put(path(), before));
        QVERIFY(QFile::setPermissions(path(), QFileDevice::WriteOwner)); // unreadable
        QVERIFY(
            !vela::kde::write(path(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("b") } }));
        QVERIFY(QFile::setPermissions(path(), QFileDevice::ReadOwner | QFileDevice::WriteOwner));
        QCOMPARE(contents(path()), before);
    }

    // A busy lock (another writer): not written, never waited on long.
    void busyLockLeavesTheFile()
    {
        const QByteArray before = "[Icons]\nTheme=a\n";
        QVERIFY(put(path(), before));
        QLockFile held(path() + QStringLiteral(".lock"));
        QVERIFY(held.lock());
        QVERIFY(
            !vela::kde::write(path(), { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("b") } }));
        held.unlock();
        QCOMPARE(contents(path()), before);
    }

    // Failures no permission makes (so also as root, as in CI): a directory
    // where the file should be, a file where its directory should be.
    void writeFailsWhereNoFileCanBe()
    {
        const QString directory = path(QStringLiteral("a-directory"));
        QVERIFY(QDir().mkpath(directory));
        QVERIFY(!vela::kde::write(
            directory, { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("b") } }));
        QVERIFY(QFileInfo(directory).isDir());

        QVERIFY(put(path(QStringLiteral("a-file")), "x"));
        const QString under = path(QStringLiteral("a-file/sub/kdeglobals"));
        QVERIFY(
            !vela::kde::write(under, { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("b") } }));
        QCOMPARE(contents(path(QStringLiteral("a-file"))), QByteArray("x"));
    }

    // Dotfile managers link kdeglobals into a repository; its mode stays.
    void writeFollowsLinksAndKeepsTheMode()
    {
        const QString target = m_dir.filePath(QStringLiteral("dotfiles/kdeglobals"));
        QVERIFY(put(target, "[Icons]\nTheme=a\n"));
        QVERIFY(QFile::setPermissions(target, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
        const QString link = path(QStringLiteral("linked"));
        QVERIFY(QFile::link(target, link));
        QVERIFY(vela::kde::write(link, { { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral("b") } }));
        QVERIFY(QFileInfo(link).isSymLink());
        QCOMPARE(contents(target), QByteArray("[Icons]\nTheme=b\n"));
        const QFileDevice::Permissions others =
            QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ReadOther | QFileDevice::WriteOther;
        QCOMPARE(QFile::permissions(target) & others, QFileDevice::Permissions());
    }

    // KDE's own reader agrees, when it is installed (not a round trip
    // through our reader).
    void kreadconfigReadsWhatIsWritten()
    {
        const QString kread = QStandardPaths::findExecutable(QStringLiteral("kreadconfig6"));
        if (kread.isEmpty()) {
            QSKIP("kreadconfig6 is not installed.");
        }
        const QString font = QStringLiteral("My, Font,13,-1,5,700,0,0,0,0,0,0,0,0,0,0,1");
        QVERIFY(put(path(), "[General]\nColorScheme=BreezeDark\n"));
        QVERIFY(vela::kde::write(path(),
            { { QStringLiteral("General"), QStringLiteral("font"), font },
                { QStringLiteral("Icons"), QStringLiteral("Theme"), QStringLiteral(" Spaced Theme ") } }));
        const auto kreadconfig = [&](const QString& group, const QString& key) {
            QProcess process;
            process.start(kread,
                { QStringLiteral("--file"), path(), QStringLiteral("--group"), group, QStringLiteral("--key"), key });
            process.waitForFinished();
            return QString::fromUtf8(process.readAllStandardOutput()).chopped(1); // its newline
        };
        QCOMPARE(kreadconfig(QStringLiteral("General"), QStringLiteral("font")), font);
        QCOMPARE(kreadconfig(QStringLiteral("Icons"), QStringLiteral("Theme")), QStringLiteral(" Spaced Theme "));
        QCOMPARE(kreadconfig(QStringLiteral("General"), QStringLiteral("ColorScheme")), QStringLiteral("BreezeDark"));
    }

    // The messages KDE apps listen to, as KConfig and Plasma's settings
    // modules send them.
    void notifiesKdeApps()
    {
        // Only on a bus of the test's own: on the desktop's, KDE apps would
        // reload.
        if (!qEnvironmentVariableIsSet("VELA_TEST_PRIVATE_BUS")) {
            QSKIP("No private session bus (ctest runs the test under dbus-run-session).");
        }
        QDBusConnection bus = QDBusConnection::sessionBus();
        QVERIFY(bus.isConnected());
        Recorder recorder;
        QVERIFY(bus.connect(QString(), QStringLiteral("/kdeglobals"), QStringLiteral("org.kde.kconfig.notify"),
            QStringLiteral("ConfigChanged"), &recorder, SLOT(record(QDBusMessage))));
        QVERIFY(bus.connect(QString(), QStringLiteral("/KGlobalSettings"), QStringLiteral("org.kde.KGlobalSettings"),
            QStringLiteral("notifyChange"), &recorder, SLOT(record(QDBusMessage))));
        QVERIFY(bus.connect(QString(), QStringLiteral("/KDEPlatformTheme"), QStringLiteral("org.kde.KDEPlatformTheme"),
            QStringLiteral("refreshFonts"), &recorder, SLOT(record(QDBusMessage))));
        QVERIFY(bus.connect(QString(), QStringLiteral("/KIconLoader"), QStringLiteral("org.kde.KIconLoader"),
            QStringLiteral("iconChanged"), &recorder, SLOT(record(QDBusMessage))));

        vela::kde::notifyChanged(path(),
            { { QStringLiteral("General"), QStringLiteral("font"), QString() },
                { QStringLiteral("General"), QStringLiteral("menuFont"), QString() },
                { QStringLiteral("WM"), QStringLiteral("activeFont"), QString() } });
        vela::kde::notifyGlobalChange(vela::kde::GlobalChange::Icon);
        vela::kde::refreshFonts();
        vela::kde::iconLoaderChanged();
        QTRY_COMPARE(recorder.messages.size(), 4);

        const QDBusMessage changed = recorder.messages[0];
        QCOMPARE(changed.member(), QStringLiteral("ConfigChanged"));
        QCOMPARE(changed.signature(), QStringLiteral("a{saay}"));
        const auto changes = qdbus_cast<QHash<QString, QByteArrayList>>(changed.arguments().constFirst());
        QCOMPARE(changes.value(QStringLiteral("General")), (QByteArrayList { "font", "menuFont" }));
        QCOMPARE(changes.value(QStringLiteral("WM")), (QByteArrayList { "activeFont" }));
        QCOMPARE(recorder.messages[1].arguments(), (QVariantList { 4, 0 }));
        QCOMPARE(recorder.messages[2].member(), QStringLiteral("refreshFonts"));
        QCOMPARE(recorder.messages[3].arguments(), (QVariantList { 0 }));

        // A file name with characters no D-Bus path has: each made '_', as
        // KConfig does (and its watchers listen there).
        QVERIFY(bus.connect(QString(), QStringLiteral("/kde_globals_rc"), QStringLiteral("org.kde.kconfig.notify"),
            QStringLiteral("ConfigChanged"), &recorder, SLOT(record(QDBusMessage))));
        vela::kde::notifyChanged(path(QStringLiteral("kde-globals.rc")),
            { { QStringLiteral("General"), QStringLiteral("font"), QString() } });
        QTRY_COMPARE(recorder.messages.size(), 5);
        QCOMPARE(recorder.messages[4].path(), QStringLiteral("/kde_globals_rc"));
    }
};

QTEST_GUILESS_MAIN(KdeConfigTest)
#include "kdeconfig_test.moc"
