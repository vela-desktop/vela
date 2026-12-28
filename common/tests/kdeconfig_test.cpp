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

using namespace Qt::StringLiterals;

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

    QString path(const QString& name = u"kdeglobals"_s) const { return m_dir.filePath(name); }
    // The cascade's files: the user's directory, and two XDG_CONFIG_DIRS.
    QString config(const QString& name) const { return m_dir.filePath(u"config/"_s + name); }
    QString system(int which, const QString& name) const { return m_dir.filePath(u"system%1/"_s.arg(which) + name); }

private slots:
    void initTestCase()
    {
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(m_dir.filePath(u"config"_s)));
        qputenv(
            "XDG_CONFIG_DIRS", QFile::encodeName(m_dir.filePath(u"system1"_s) + u':' + m_dir.filePath(u"system2"_s)));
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
        QCOMPARE(vela::kde::read(path(), u"General"_s, u"font"_s), u"Noto Sans,14,-1,5,700,0,0,0,0,0"_s);
        QCOMPARE(vela::kde::read(path(), u"General"_s, u"menuFont"_s), u"Inter,10,-1,5,400,0,0,0,0,0"_s);
        QCOMPARE(vela::kde::read(path(), u"WM"_s, u"activeFont"_s), u"Noto Sans,11,-1,5,700,0,0,0,0,0"_s);
        QCOMPARE(vela::kde::read(path(), u"WM"_s, u"font"_s), std::nullopt);
        QCOMPARE(vela::kde::read(path(), u"Icons"_s, u"Theme"_s), std::nullopt);
        QCOMPARE(vela::kde::read(path(u"missing"_s), u"General"_s, u"font"_s), std::nullopt);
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
        QCOMPARE(vela::kde::read(path(), u"Icons"_s, u"Theme"_s), u"Papirus Dark "_s);
        // Immutable is still readable; deleted is missing.
        QCOMPARE(vela::kde::read(path(), u"Mouse"_s, u"cursorTheme"_s), u"locked"_s);
        QCOMPARE(vela::kde::read(path(), u"Deleted"_s, u"key"_s), std::nullopt);
        QCOMPARE(vela::kde::read(path(), u"Escapes"_s, u"key"_s), u"a\\b\tcA\\q"_s);
    }

    // The cascade KConfig reads: the user's file over a Global Theme's
    // (kdedefaults) over the system's (XDG_CONFIG_DIRS), key by key, and what
    // below is immutable over everything above it.
    void readsTheCascade()
    {
        QVERIFY(put(config(u"kdeglobals"_s), "[Icons]\nTheme=user\n[General]\nfont[$d]=\n"));
        QVERIFY(put(config(u"kdedefaults/kdeglobals"_s),
            "[Icons]\nTheme=global-theme\n[General]\nfont=Theme Font,10\nmenuFont=Theme Menu,9\n"));
        QVERIFY(put(system(1, u"kdeglobals"_s), "[General]\nmenuFont=System Menu,9\nsmallestReadableFont=S,8\n"));
        QCOMPARE(vela::kde::configFiles(u"kdeglobals"_s),
            (QStringList { config(u"kdeglobals"_s), config(u"kdedefaults/kdeglobals"_s), system(1, u"kdeglobals"_s),
                system(2, u"kdeglobals"_s) }));
        const auto read = [](const char* group, const char* key) {
            return vela::kde::readConfig(u"kdeglobals"_s, QLatin1String(group), QLatin1String(key));
        };
        QCOMPARE(read("Icons", "Theme"), u"user"_s);
        QCOMPARE(read("General", "font"), std::nullopt); // deleted by the user
        QCOMPARE(read("General", "menuFont"), u"Theme Menu,9"_s);
        QCOMPARE(read("General", "smallestReadableFont"), u"S,8"_s);
        // Immutable in the least important file: nothing above changes it.
        QVERIFY(put(system(2, u"kdeglobals"_s), "[Icons]\nTheme[$i]=admin\n"));
        QCOMPARE(read("Icons", "Theme"), u"admin"_s);
        QCOMPARE(read("General", "menuFont"), u"Theme Menu,9"_s);
        QVERIFY(put(system(2, u"kdeglobals"_s), "[$i]\n[General]\nmenuFont=Locked,9\n"));
        QCOMPARE(read("General", "menuFont"), u"Locked,9"_s);
        QCOMPARE(read("Icons", "Theme"), std::nullopt);
        // A missing file of the cascade is skipped.
        QVERIFY(QFile::remove(system(2, u"kdeglobals"_s)));
        QCOMPARE(read("Icons", "Theme"), u"user"_s);
    }

    // KConfig's deleted key "key[$d]" (no '=') hides the files below, and a
    // reset removes it with the key's other lines; an immutable entry keeps
    // its value over the same key later in the file.
    void deletedAndImmutableEntries()
    {
        for (const QByteArray& deleted : { QByteArray("Theme[$d]"), QByteArray("Theme[$d]=") }) {
            QVERIFY(put(config(u"kdeglobals"_s), "[Icons]\n" + deleted + "\n"));
            QVERIFY(put(config(u"kdedefaults/kdeglobals"_s), "[Icons]\nTheme=breeze\n"));
            QCOMPARE(vela::kde::readConfig(u"kdeglobals"_s, u"Icons"_s, u"Theme"_s), std::nullopt);
        }
        QVERIFY(put(path(), "[Icons]\nTheme[$d]\nOther=x\n"));
        QVERIFY(vela::kde::write(path(), { { u"Icons"_s, u"Theme"_s, std::nullopt } }));
        QCOMPARE(contents(path()), QByteArray("[Icons]\nOther=x\n"));
        QVERIFY(put(path(), "[Icons]\nTheme[$d]\nOther=x\n"));
        QVERIFY(vela::kde::write(path(), { { u"Icons"_s, u"Theme"_s, u"a"_s } }));
        QCOMPARE(contents(path()), QByteArray("[Icons]\nTheme=a\nOther=x\n"));
        // A line without '=' that isn't a deletion is no entry, and stays.
        QVERIFY(put(path(), "[Icons]\nTheme\nTheme=b\n"));
        QCOMPARE(vela::kde::read(path(), u"Icons"_s, u"Theme"_s), u"b"_s);

        QVERIFY(put(path(), "[Icons]\nTheme[$i]=locked\nTheme=later\nOther=first\nOther=last\n"));
        QCOMPARE(vela::kde::read(path(), u"Icons"_s, u"Theme"_s), u"locked"_s);
        QCOMPARE(vela::kde::read(path(), u"Icons"_s, u"Other"_s), u"last"_s);
        QVERIFY(put(path(), "[Icons][$i]\nTheme=locked\n[Icons]\nTheme=later\n"));
        QCOMPARE(vela::kde::read(path(), u"Icons"_s, u"Theme"_s), u"locked"_s);
        QFile::remove(config(u"kdeglobals"_s));
        QFile::remove(config(u"kdedefaults/kdeglobals"_s));
    }

    // The last line keeps its terminator: none when it had none and is
    // untouched, and a write that changes nothing leaves the file as it is.
    void writeKeepsTheLastLinesNewline()
    {
        QVERIFY(put(path(), "[Icons]\nTheme=a\n# tail"));
        QVERIFY(vela::kde::write(path(), { { u"Icons"_s, u"Theme"_s, u"a"_s } }));
        QCOMPARE(contents(path()), QByteArray("[Icons]\nTheme=a\n# tail"));
        QVERIFY(vela::kde::write(path(), { { u"Icons"_s, u"Theme"_s, u"b"_s } }));
        QCOMPARE(contents(path()), QByteArray("[Icons]\nTheme=b\n# tail"));
        QVERIFY(put(path(), "[Icons]\nTheme=a"));
        QVERIFY(vela::kde::write(path(), { { u"Icons"_s, u"Theme"_s, u"c"_s } }));
        QCOMPARE(contents(path()), QByteArray("[Icons]\nTheme=c\n"));
    }

    // A FIFO where the file should be: never waited on, read as no file and
    // never written over.
    void aFifoIsNeverWaitedOn()
    {
        const QString fifo = path(u"kcminputrc"_s);
        QFile::remove(fifo);
        QCOMPARE(::mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
        const auto restore = qScopeGuard([&] { QFile::remove(fifo); });
        QCOMPARE(vela::kde::read(fifo, u"Mouse"_s, u"cursorTheme"_s), std::nullopt);
        QVERIFY(!vela::kde::write(fifo, { { u"Mouse"_s, u"cursorTheme"_s, u"a"_s } }));
        QVERIFY(QFileInfo(fifo).isFile() == false);
    }

    // The cursor size as the compositor takes it, no space around it; both
    // keys of kcminputrc from one read of each file.
    void cursorAsTheCompositorTakesIt()
    {
        QCOMPARE(vela::kde::cursorSizeOf(u"48"_s), 48);
        QCOMPARE(vela::kde::cursorSizeOf(u"+48"_s), 48);
        QCOMPARE(vela::kde::cursorSizeOf(u"48 "_s), std::nullopt);
        QCOMPARE(vela::kde::cursorSizeOf(u" 48"_s), std::nullopt);
        QCOMPARE(vela::kde::cursorSizeOf(u"7"_s), std::nullopt);
        QCOMPARE(vela::kde::cursorSizeOf(QString()), std::nullopt);
        QVERIFY(put(config(u"kcminputrc"_s), "[Mouse]\ncursorTheme=Breeze_Light\ncursorSize=48\\s\n"));
        QVERIFY(put(config(u"kdedefaults/kcminputrc"_s), "[Mouse]\ncursorSize=36\n"));
        const vela::kde::ConfiguredCursor cursor = vela::kde::configuredCursor();
        QCOMPARE(cursor.theme, u"Breeze_Light"_s);
        QCOMPARE(cursor.size, std::nullopt); // "48 " counts as no size, as in the compositor
        const QList<std::optional<QString>> both =
            vela::kde::read(vela::kde::configFiles(u"kcminputrc"_s), u"Mouse"_s, { u"cursorTheme"_s, u"cursorSize"_s });
        QCOMPARE(both.size(), 2);
        QCOMPARE(both[0], u"Breeze_Light"_s);
        QCOMPARE(both[1], u"48 "_s);
        QFile::remove(config(u"kcminputrc"_s));
        QFile::remove(config(u"kdedefaults/kcminputrc"_s));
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
        QFile::remove(config(u"kdeglobals"_s));
        QVERIFY(put(this->system(1, u"kdeglobals"_s), system));
        QCOMPARE(vela::kde::writeConfig(u"kdeglobals"_s, { { u"Icons"_s, u"Theme"_s, u"mine"_s } }), written);
        QCOMPARE(QFile::exists(config(u"kdeglobals"_s)), written);
        QVERIFY(QFile::remove(this->system(1, u"kdeglobals"_s)));
    }

    // A key removed ("the system's default"): every line of it, nothing
    // else, and no file made when there is none.
    void writeRemovesAKey()
    {
        QVERIFY(put(path(), "[Mouse]\ncursorTheme=a\ncursorSize=32\n[Other]\ncursorTheme=x\n[Mouse]\ncursorTheme=b\n"));
        QVERIFY(vela::kde::write(path(), { { u"Mouse"_s, u"cursorTheme"_s, std::nullopt } }));
        QCOMPARE(contents(path()), QByteArray("[Mouse]\ncursorSize=32\n[Other]\ncursorTheme=x\n[Mouse]\n"));
        QVERIFY(vela::kde::write(path(), { { u"Mouse"_s, u"cursorTheme"_s, std::nullopt } }));
        const QString none = path(u"none"_s);
        QVERIFY(vela::kde::write(none, { { u"Mouse"_s, u"cursorTheme"_s, std::nullopt } }));
        QVERIFY(!QFile::exists(none));
    }

    // A line that isn't UTF-8 (written by something else) stays as it was.
    void writeKeepsBytesThatArentUtf8()
    {
        const QByteArray latin1 = "[General]\nName=Caf\xe9\n[Icons]\nTheme=a\n";
        QVERIFY(put(path(), latin1));
        QVERIFY(vela::kde::write(path(), { { u"Icons"_s, u"Theme"_s, u"b"_s } }));
        QCOMPARE(contents(path()), QByteArray("[General]\nName=Caf\xe9\n[Icons]\nTheme=b\n"));
    }

    void escapesRoundTrip()
    {
        // "\xNN" are bytes of UTF-8, as KConfig reads them.
        QCOMPARE(vela::kde::unescape(u"Caf\\xc3\\xa9"_s), u"Caf\u00e9"_s);
        const QStringList values { u" leading and trailing "_s, u"back\\slash"_s, u"tab\tnew\nline\rcr"_s,
            u"bell\x07"_s, u"My,Cursor;Theme"_s, u"Noto Sans,10,-1,5,400,0,0,0,0,0,0,0,0,0,0,1"_s };
        for (const QString& value : values) {
            QCOMPARE(vela::kde::unescape(vela::kde::escape(value)), value);
            QVERIFY(vela::kde::write(path(), { { u"General"_s, u"key"_s, value } }));
            QCOMPARE(vela::kde::read(path(), u"General"_s, u"key"_s), value);
        }
        // Commas stay as they are: no quotes for KDE to keep.
        QCOMPARE(vela::kde::escape(u"My,Cursor"_s), u"My,Cursor"_s);
        QCOMPARE(vela::kde::escape(u" a "_s), u"\\sa\\s"_s);
        // "\\x" with no two hex digits after it: kept, as KConfig keeps it.
        QCOMPARE(vela::kde::unescape(u"a\\xZZb"_s), u"a\\xZZb"_s);
        QCOMPARE(vela::kde::unescape(u"a\\x4"_s), u"a\\x4"_s);
        QCOMPARE(vela::kde::unescape(u"a\\"_s), u"a\\"_s);
    }

    // Lines KConfig itself doesn't understand: a group with no closing
    // bracket names none, and a line with no key is kept where it is, and
    // still belongs to its group.
    void oddLinesAreKept()
    {
        const QByteArray before = "[General]\nfont=A\n# note\nnot an entry\n=no key\n[broken\nfont=hidden\n";
        QVERIFY(put(path(), before));
        QCOMPARE(vela::kde::read(path(), u"General"_s, u"font"_s), u"A"_s);
        QCOMPARE(vela::kde::read(path(), u"broken"_s, u"font"_s), std::nullopt);
        QVERIFY(vela::kde::write(path(), { { u"General"_s, u"menuFont"_s, u"B"_s } }));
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
        QVERIFY(vela::kde::write(path(), { { u"Icons"_s, u"Theme"_s, u"a"_s } }));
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
        QVERIFY(vela::kde::write(path(), { { u"General"_s, u"font"_s, u"New,10,-1,5,400,0,0,0,0,0"_s } }));
        QCOMPARE(contents(path()),
            QByteArray("# kept\n[General]\nColorScheme=BreezeDark\nfont=New,10,-1,5,400,0,0,0,0,0\n"
                       "font[it]=Localized\n\n[KDE]\nSingleClick=false\n"));
    }

    void writeAddsMissingKeysAndGroups()
    {
        QVERIFY(put(path(), "[General]\nColorScheme=BreezeDark\n\n[KDE]\nSingleClick=false\n"));
        QVERIFY(vela::kde::write(
            path(), { { u"General"_s, u"menuFont"_s, u"A,9"_s }, { u"Icons"_s, u"Theme"_s, u"breeze"_s } }));
        // At the end of its group (before the blank line), or a new group at
        // the end of the file.
        QCOMPARE(contents(path()),
            QByteArray("[General]\nColorScheme=BreezeDark\nmenuFont=A,9\n\n[KDE]\nSingleClick=false\n\n"
                       "[Icons]\nTheme=breeze\n"));
    }

    void writeCreatesTheFile()
    {
        const QString nested = m_dir.filePath(u"new/dir/kcminputrc"_s);
        QVERIFY(vela::kde::write(nested, { { u"Mouse"_s, u"cursorTheme"_s, u"Bibata-Modern-Ice"_s } }));
        QCOMPARE(contents(nested), QByteArray("[Mouse]\ncursorTheme=Bibata-Modern-Ice\n"));
        QVERIFY(!QFile::exists(nested + u".lock"_s));
    }

    void writeRewritesEveryLineOfTheKey()
    {
        QVERIFY(put(path(), "[Icons]\nTheme=a\n[Other]\nTheme=x\n[Icons]\nTheme=b\n"));
        QVERIFY(vela::kde::write(path(), { { u"Icons"_s, u"Theme"_s, u"c"_s } }));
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
        QVERIFY(!vela::kde::write(path(), { { u"General"_s, u"font"_s, u"A"_s }, { u"Icons"_s, u"Theme"_s, u"b"_s } }));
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
        QVERIFY(!vela::kde::write(path(), { { u"Icons"_s, u"Theme"_s, u"b"_s } }));
        QVERIFY(QFile::setPermissions(path(), QFileDevice::ReadOwner | QFileDevice::WriteOwner));
        QCOMPARE(contents(path()), before);
    }

    // A busy lock (another writer): not written, never waited on long.
    void busyLockLeavesTheFile()
    {
        const QByteArray before = "[Icons]\nTheme=a\n";
        QVERIFY(put(path(), before));
        QLockFile held(path() + u".lock"_s);
        QVERIFY(held.lock());
        QVERIFY(!vela::kde::write(path(), { { u"Icons"_s, u"Theme"_s, u"b"_s } }));
        held.unlock();
        QCOMPARE(contents(path()), before);
    }

    // Failures no permission makes (so also as root, as in CI): a directory
    // where the file should be, a file where its directory should be.
    void writeFailsWhereNoFileCanBe()
    {
        const QString directory = path(u"a-directory"_s);
        QVERIFY(QDir().mkpath(directory));
        QVERIFY(!vela::kde::write(directory, { { u"Icons"_s, u"Theme"_s, u"b"_s } }));
        QVERIFY(QFileInfo(directory).isDir());

        QVERIFY(put(path(u"a-file"_s), "x"));
        const QString under = path(u"a-file/sub/kdeglobals"_s);
        QVERIFY(!vela::kde::write(under, { { u"Icons"_s, u"Theme"_s, u"b"_s } }));
        QCOMPARE(contents(path(u"a-file"_s)), QByteArray("x"));
    }

    // Dotfile managers link kdeglobals into a repository; its mode stays.
    void writeFollowsLinksAndKeepsTheMode()
    {
        const QString target = m_dir.filePath(u"dotfiles/kdeglobals"_s);
        QVERIFY(put(target, "[Icons]\nTheme=a\n"));
        QVERIFY(QFile::setPermissions(target, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
        const QString link = path(u"linked"_s);
        QVERIFY(QFile::link(target, link));
        QVERIFY(vela::kde::write(link, { { u"Icons"_s, u"Theme"_s, u"b"_s } }));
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
        const QString kread = QStandardPaths::findExecutable(u"kreadconfig6"_s);
        if (kread.isEmpty()) {
            QSKIP("kreadconfig6 is not installed.");
        }
        const QString font = u"My, Font,13,-1,5,700,0,0,0,0,0,0,0,0,0,0,1"_s;
        QVERIFY(put(path(), "[General]\nColorScheme=BreezeDark\n"));
        QVERIFY(vela::kde::write(
            path(), { { u"General"_s, u"font"_s, font }, { u"Icons"_s, u"Theme"_s, u" Spaced Theme "_s } }));
        const auto kreadconfig = [&](const QString& group, const QString& key) {
            QProcess process;
            process.start(kread, { u"--file"_s, path(), u"--group"_s, group, u"--key"_s, key });
            process.waitForFinished();
            return QString::fromUtf8(process.readAllStandardOutput()).chopped(1); // its newline
        };
        QCOMPARE(kreadconfig(u"General"_s, u"font"_s), font);
        QCOMPARE(kreadconfig(u"Icons"_s, u"Theme"_s), u" Spaced Theme "_s);
        QCOMPARE(kreadconfig(u"General"_s, u"ColorScheme"_s), u"BreezeDark"_s);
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
        QVERIFY(bus.connect(QString(), u"/kdeglobals"_s, u"org.kde.kconfig.notify"_s, u"ConfigChanged"_s, &recorder,
            SLOT(record(QDBusMessage))));
        QVERIFY(bus.connect(QString(), u"/KGlobalSettings"_s, u"org.kde.KGlobalSettings"_s, u"notifyChange"_s,
            &recorder, SLOT(record(QDBusMessage))));
        QVERIFY(bus.connect(QString(), u"/KDEPlatformTheme"_s, u"org.kde.KDEPlatformTheme"_s, u"refreshFonts"_s,
            &recorder, SLOT(record(QDBusMessage))));
        QVERIFY(bus.connect(QString(), u"/KIconLoader"_s, u"org.kde.KIconLoader"_s, u"iconChanged"_s, &recorder,
            SLOT(record(QDBusMessage))));

        vela::kde::notifyChanged(path(),
            { { u"General"_s, u"font"_s, QString() }, { u"General"_s, u"menuFont"_s, QString() },
                { u"WM"_s, u"activeFont"_s, QString() } });
        vela::kde::notifyGlobalChange(vela::kde::GlobalChange::Icon);
        vela::kde::refreshFonts();
        vela::kde::iconLoaderChanged();
        QTRY_COMPARE(recorder.messages.size(), 4);

        const QDBusMessage changed = recorder.messages[0];
        QCOMPARE(changed.member(), u"ConfigChanged"_s);
        QCOMPARE(changed.signature(), u"a{saay}"_s);
        const auto changes = qdbus_cast<QHash<QString, QByteArrayList>>(changed.arguments().constFirst());
        QCOMPARE(changes.value(u"General"_s), (QByteArrayList { "font", "menuFont" }));
        QCOMPARE(changes.value(u"WM"_s), (QByteArrayList { "activeFont" }));
        QCOMPARE(recorder.messages[1].arguments(), (QVariantList { 4, 0 }));
        QCOMPARE(recorder.messages[2].member(), u"refreshFonts"_s);
        QCOMPARE(recorder.messages[3].arguments(), (QVariantList { 0 }));

        // A file name with characters no D-Bus path has: each made '_', as
        // KConfig does (and its watchers listen there).
        QVERIFY(bus.connect(QString(), u"/kde_globals_rc"_s, u"org.kde.kconfig.notify"_s, u"ConfigChanged"_s, &recorder,
            SLOT(record(QDBusMessage))));
        vela::kde::notifyChanged(path(u"kde-globals.rc"_s), { { u"General"_s, u"font"_s, QString() } });
        QTRY_COMPARE(recorder.messages.size(), 5);
        QCOMPARE(recorder.messages[4].path(), u"/kde_globals_rc"_s);
    }
};

QTEST_GUILESS_MAIN(KdeConfigTest)
#include "kdeconfig_test.moc"
