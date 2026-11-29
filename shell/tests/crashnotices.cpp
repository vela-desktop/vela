// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// After Vela recovered from an unexpected failure (src/crashnotices.h,
// docs/post-crash-notification.md): the record is told once, only when the
// session is unlocked, and "Create report" opens Vela Report with the
// incident's time and only a log known to be the failure's.

#include "crashnotices.h"
#include "notifications.h"
#include "privatehome.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QSignalSpy>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>

#include <sys/stat.h>
#include <unistd.h>

using namespace vela::test;

namespace {

QString boot()
{
    return QStringLiteral("0123abcd0123abcd0123abcd0123abcd");
}

// As incident.c writes it: always a numeric offset, "+00:00" in UTC too
// (Qt's ISODate would write "Z" there, which a record never holds).
QString iso(const QDateTime& when)
{
    const int minutes = when.offsetFromUtc() / 60;
    return when.toString(QStringLiteral("yyyy-MM-ddTHH:mm:ss"))
        + QStringLiteral("%1%2:%3")
              .arg(minutes < 0 ? u'-' : u'+')
              .arg(qAbs(minutes) / 60, 2, 10, QLatin1Char('0'))
              .arg(qAbs(minutes) % 60, 2, 10, QLatin1Char('0'));
}

QByteArray record(const QString& component = QStringLiteral("compositor"), int count = 1,
    const QDateTime& when = QDateTime::currentDateTime(), const QString& recordBoot = boot())
{
    return QStringLiteral("vela-incident 1\nid=%1\ncomponent=%2\nreason=signal Segmentation fault\ntime=%3\n"
                          "first=%4\ncount=%5\nboot=%6\nsession=4242\n")
        .arg(QStringLiteral("ab").repeated(16), component, iso(when), iso(when.addSecs(-30)))
        .arg(count)
        .arg(recordBoot)
        .toLatin1();
}

void write(const QString& path, const QByteArray& text, int mode = 0600)
{
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(text);
    file.close();
    QCOMPARE(::chmod(QFile::encodeName(path).constData(), mode_t(mode)), 0);
}

QVariant popup(NotificationServer& server, int role)
{
    return server.data(server.index(0), role);
}

} // namespace

class CrashNoticesTest : public QObject {
    Q_OBJECT

private:
    QTemporaryDir dir;
    QString path() const { return dir.filePath(QStringLiteral("vela-incident-wayland-1")); }
    QString log() const { return dir.filePath(QStringLiteral("vela.log")); }
    QStringList opened;
    bool openSucceeds = true;
    std::function<bool(const QStringList&)> opener()
    {
        return [this](const QStringList& arguments) {
            opened = arguments;
            return openSucceeds;
        };
    }

private slots:
    void init()
    {
        QDir(dir.path()).removeRecursively();
        QDir().mkpath(dir.path());
        opened.clear();
        openSucceeds = true;
    }

    void toldOnceWhenUnlocked()
    {
        write(path(), record());
        NotificationServer server;
        CrashNotices notices(&server, path(), opener(), log(), boot());
        notices.setUnlocked(false); // locked: the desktop isn't shown, nor is this
        QCOMPARE(server.count(), 0);
        QVERIFY(QFile::exists(path()));

        notices.setUnlocked(true);
        QCOMPARE(server.count(), 1);
        QVERIFY(notices.notification() != 0);
        QCOMPARE(
            popup(server, NotificationServer::SummaryRole).toString(), QStringLiteral("Vela recovered from an error"));
        QVERIFY(popup(server, NotificationServer::BodyRole).toString().contains(QStringLiteral("display server")));
        const QVariantList actions = popup(server, NotificationServer::ActionsRole).toList();
        QCOMPARE(actions.size(), 1);
        QCOMPARE(actions.at(0).toMap().value(QStringLiteral("key")).toString(), QStringLiteral("report"));
        QVERIFY(!popup(server, NotificationServer::HasDefaultActionRole).toBool()); // a click isn't consent
        // Taken and told: nothing is left to tell again.
        QVERIFY(!QFile::exists(path()));
        QVERIFY(!QFile::exists(path() + QStringLiteral(".taken")));
        notices.setUnlocked(false);
        notices.setUnlocked(true);
        QCOMPARE(server.count(), 1);
        QVERIFY(opened.isEmpty()); // never opened by itself
    }

    void createReportOpensTheGuidedReporter()
    {
        // One record, written and expected: two would differ across a second.
        const QByteArray text = record(QStringLiteral("shell"), 2);
        write(path(), text);
        NotificationServer server;
        CrashNotices notices(&server, path(), opener(), log(), boot());
        notices.setUnlocked(true);
        QVERIFY(popup(server, NotificationServer::BodyRole).toString().contains(QStringLiteral("2 times")));
        server.invoke(notices.notification(), QStringLiteral("report"));
        QCOMPARE(opened.value(0), QStringLiteral("--gui"));
        const qsizetype time = opened.indexOf(QStringLiteral("--incident-time"));
        QVERIFY(time > 0);
        const auto incident = CrashNotices::parse(text);
        QVERIFY(incident);
        QCOMPARE(opened.value(time + 1), incident->first); // the first failure
        QCOMPARE(opened.value(opened.indexOf(QStringLiteral("--category")) + 1), QStringLiteral("Crash"));
        QCOMPARE(opened.value(opened.indexOf(QStringLiteral("--title")) + 1),
            QStringLiteral("Vela's shell stopped unexpectedly (signal Segmentation fault, 2 times)"));
        QVERIFY(opened.contains(QStringLiteral("--still-running")));
        // No log: not guessed, and the reporter doesn't preselect one either.
        QVERIFY(!opened.contains(QStringLiteral("--log")));
        QVERIFY(opened.contains(QStringLiteral("--no-log")));
    }

    void theLogOnlyWhenItIsTheFailures()
    {
        const auto incident = CrashNotices::parse(record());
        QVERIFY(incident);
        const QDateTime before = QDateTime::currentDateTime().addSecs(-3600);
        // vela-session's first line, its time as date's "%z" writes it: +0100.
        const int minutes = before.offsetFromUtc() / 60;
        const QString zone = QStringLiteral("%1%2%3")
                                 .arg(minutes < 0 ? u'-' : u'+')
                                 .arg(qAbs(minutes) / 60, 2, 10, QLatin1Char('0'))
                                 .arg(qAbs(minutes) % 60, 2, 10, QLatin1Char('0'));
        const QByteArray header =
            QStringLiteral("vela-session: started_at=%1%2 boot_id=0123abcd-0123-abcd-0123-abcd0123abcd")
                .arg(before.toString(QStringLiteral("yyyy-MM-ddTHH:mm:ss")), zone)
                .toLatin1();
        write(log(), header + " pid=4242\nlater\n");
        QCOMPARE(incident->session, 4242);
        QCOMPARE(CrashNotices::verifiedLog(log(), *incident), QFileInfo(log()).absoluteFilePath());
        const QStringList arguments = CrashNotices::reportArguments(*incident, log());
        QVERIFY(arguments.contains(QStringLiteral("--log")));
        QVERIFY(!arguments.contains(QStringLiteral("--no-log")));

        // Another boot's log, or a session that started after the failure.
        auto other = *incident;
        other.boot = QStringLiteral("f").repeated(32);
        QVERIFY(CrashNotices::verifiedLog(log(), other).isEmpty());
        auto earlier = *incident;
        earlier.first = iso(before.addSecs(-60));
        QVERIFY(CrashNotices::verifiedLog(log(), earlier).isEmpty());
        // Another session's log in the same boot (a nested or direct launch
        // shares XDG_STATE_HOME), or a record without a supervisor.
        auto nested = *incident;
        nested.session = 4243;
        QVERIFY(CrashNotices::verifiedLog(log(), nested).isEmpty());
        const auto unsupervised = CrashNotices::parse(record().replace("session=4242\n", "session=0\n"));
        QVERIFY(unsupervised);
        QVERIFY(CrashNotices::verifiedLog(log(), *unsupervised).isEmpty());
        const auto older = CrashNotices::parse(record().replace("session=4242\n", ""));
        QVERIFY(older);
        QVERIFY(CrashNotices::verifiedLog(log(), *older).isEmpty());
        // A log from before vela-session named its PID.
        write(log(), header + "\nlater\n");
        QVERIFY(CrashNotices::verifiedLog(log(), *incident).isEmpty());
        write(log(), header + " pid=4242\nlater\n");
        // A log without vela-session's line, or a symlink to one.
        const QString alias = dir.filePath(QStringLiteral("alias.log"));
        QVERIFY(QFile::link(log(), alias));
        QVERIFY(CrashNotices::verifiedLog(alias, *incident).isEmpty());
        write(log(), "something else\n");
        QVERIFY(CrashNotices::verifiedLog(log(), *incident).isEmpty());
    }

    void withoutTheReporterAHint()
    {
        write(path(), record());
        NotificationServer server;
        CrashNotices notices(&server, path(), {}, log(), boot());
        notices.setUnlocked(true);
        QCOMPARE(server.count(), 1);
        QVERIFY(popup(server, NotificationServer::ActionsRole).toList().isEmpty());
        QVERIFY(popup(server, NotificationServer::BodyRole).toString().contains(QStringLiteral("github.com")));
    }

    void aReporterThatDoesntStartIsSaid()
    {
        write(path(), record());
        openSucceeds = false;
        NotificationServer server;
        CrashNotices notices(&server, path(), opener(), log(), boot());
        notices.setUnlocked(true);
        server.invoke(notices.notification(), QStringLiteral("report"));
        QVERIFY(!opened.isEmpty());
        QCOMPARE(
            popup(server, NotificationServer::SummaryRole).toString(), QStringLiteral("Couldn't open Vela Report"));
    }

    // CI runs in UTC: incident.c's "+00:00" is a valid offset.
    void utcRecordsAreValid()
    {
        QByteArray text = record();
        text.replace(iso(QDateTime::currentDateTime()).right(6).toLatin1(), "+00:00");
        QVERIFY(text.contains("+00:00"));
        QVERIFY(CrashNotices::parse(text));
        QVERIFY(!CrashNotices::parse(QByteArray(text).replace("+00:00", "Z")));
    }

    void neverToldWhatShouldntBe_data()
    {
        QTest::addColumn<QByteArray>("text");
        QTest::addColumn<int>("mode");
        QTest::newRow("another boot") << record(
            QStringLiteral("shell"), 1, QDateTime::currentDateTime(), QStringLiteral("f").repeated(32))
                                      << 0600;
        QTest::newRow("two days old") << record(QStringLiteral("shell"), 1, QDateTime::currentDateTime().addDays(-2))
                                      << 0600;
        QTest::newRow("readable by others") << record() << 0644;
        QTest::newRow("another component") << record(QStringLiteral("firefox")) << 0600;
        QTest::newRow("no version") << record().mid(16) << 0600;
        QTest::newRow("newer version") << record().replace("vela-incident 1", "vela-incident 2") << 0600;
        QTest::newRow("count 0") << record(QStringLiteral("shell"), 0) << 0600;
        QTest::newRow("reason with markup") << record().replace("signal Segmentation fault", "<b>\x01</b>") << 0600;
        // Either sign: west of Greenwich the offset is "-05:00".
        static const QRegularExpression offset(QStringLiteral("[+-]\\d\\d:\\d\\d\\n"));
        QTest::newRow("time without offset")
            << QString::fromLatin1(record()).replace(offset, QStringLiteral("\n")).toLatin1() << 0600;
        QTest::newRow("too long") << record() + QByteArray(1100, 'x') << 0600;
    }

    void neverToldWhatShouldntBe()
    {
        QFETCH(QByteArray, text);
        QFETCH(int, mode);
        write(path(), text, mode);
        NotificationServer server;
        CrashNotices notices(&server, path(), opener(), log(), boot());
        notices.setUnlocked(true);
        QCOMPARE(server.count(), 0);
        // Dropped: the next shell won't look at it again.
        QVERIFY(!QFile::exists(path()));
        QVERIFY(!QFile::exists(path() + QStringLiteral(".taken")));
    }

    // A shell that died while telling it: dropped, so a record can't make
    // every shell fail. A newer record is still told.
    void aShellThatDiedTellingItIsNotRetried()
    {
        write(path() + QStringLiteral(".taken"), record());
        {
            NotificationServer server;
            CrashNotices notices(&server, path(), opener(), log(), boot());
            notices.setUnlocked(true);
            QCOMPARE(server.count(), 0);
            QVERIFY(!QFile::exists(path() + QStringLiteral(".taken")));
        }
        write(path() + QStringLiteral(".taken"), record());
        write(path(), record(QStringLiteral("shell")));
        NotificationServer server;
        CrashNotices notices(&server, path(), opener(), log(), boot());
        notices.setUnlocked(true);
        QCOMPARE(server.count(), 1);
        QVERIFY(popup(server, NotificationServer::BodyRole).toString().contains(QStringLiteral("taskbar")));
    }

    void aSymlinkIsNeverFollowed()
    {
        const QString outside = dir.filePath(QStringLiteral("outside"));
        write(outside, record());
        QVERIFY(QFile::link(outside, path()));
        NotificationServer server;
        CrashNotices notices(&server, path(), opener(), log(), boot());
        notices.setUnlocked(true);
        QCOMPARE(server.count(), 0);
        QVERIFY(QFile::exists(outside)); // its target untouched
    }

    void nothingToTell()
    {
        NotificationServer server;
        CrashNotices notices(&server, path(), opener(), log(), boot());
        notices.setUnlocked(true);
        QCOMPARE(server.count(), 0);
        CrashNotices nowhere(&server, QString(), opener(), log(), boot());
        nowhere.setUnlocked(true);
        QCOMPARE(server.count(), 0);
    }

    void sessionRecordFromTheEnvironment()
    {
        qputenv("XDG_RUNTIME_DIR", "/run/user/1000");
        qputenv("WAYLAND_DISPLAY", "wayland-1");
        QCOMPARE(CrashNotices::sessionRecord(), QStringLiteral("/run/user/1000/vela-incident-wayland-1"));
        for (const char* display : { "", "..", "/run/wayland-1", "a/b" }) {
            qputenv("WAYLAND_DISPLAY", display);
            QVERIFY2(CrashNotices::sessionRecord().isEmpty(), display);
        }
        qputenv("WAYLAND_DISPLAY", "wayland-1");
        qputenv("XDG_RUNTIME_DIR", "relative");
        QVERIFY(CrashNotices::sessionRecord().isEmpty());
    }
};

int main(int argc, char** argv)
{
    if (!isolate()) {
        return 1;
    }
    QGuiApplication app(argc, argv);
    CrashNoticesTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "crashnotices.moc"
