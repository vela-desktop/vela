// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "options.h"
#include "service.h"
#include "wire.h"

#include <QCoreApplication>
#include <QDBusConnectionInterface>
#include <QDBusPendingReply>
#include <QFile>
#include <QJsonArray>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

#include <sys/file.h>
#include <unistd.h>

using namespace vela;

namespace {

constexpr QLatin1StringView service("org.freedesktop.impl.portal.desktop.vela.apps");
constexpr QLatin1StringView desktop("org.freedesktop.portal.Desktop");
constexpr QLatin1StringView object("/org/freedesktop/portal/desktop");
constexpr QLatin1StringView iface("org.freedesktop.impl.portal.FileChooser");
constexpr QLatin1StringView handle("/org/freedesktop/portal/desktop/request/1_2/");
portal::Filter imageFilter()
{
    return { "Images", { { 1, "image/*" }, { 0, "*.[Pp]ng" } } };
}
using Reply = QDBusPendingReply<uint, QVariantMap>;

void send(const QByteArray& data)
{
    if (write(STDOUT_FILENO, data.constData(), size_t(data.size())) != data.size()) {
        _exit(4);
    }
}

// Exercise the same pipes, method signatures and exit handling as a real
// chooser, with no GUI or dependence on a particular scheduling order.
int simulated()
{
    if (qEnvironmentVariableIsSet("QT_WAYLAND_RECONNECT")) {
        return 2;
    }
    QByteArray data;
    QJsonObject request;
    char buffer[8192];
    while (chooser::take(data, request) == chooser::Frame::More) {
        const auto n = read(STDIN_FILENO, buffer, sizeof(buffer));
        if (n <= 0) {
            return 2;
        }
        data.append(buffer, n);
    }
    const auto title = request.value("title").toString();
    if (title == "blocked") {
        // Simulate a worker holding up Qt teardown after losing its
        // broker. A process-scoped lock reports exit without using PIDs.
        QFile marker(request.value("folder").toString() + "/alive");
        if (!marker.open(QIODevice::NewOnly | QIODevice::WriteOnly) || ::flock(marker.handle(), LOCK_EX | LOCK_NB)
            || marker.write("1") != 1 || !marker.flush()) {
            return 4;
        }
        ::sleep(12);
        return 2;
    }
    if (title == "failure") {
        return 3;
    }
    if (title == "cancel" || title == "cancel-blocked") {
        send(chooser::encode({ { "response", 1 } }));
        if (title == "cancel-blocked") {
            ::sleep(8);
        }
        return 0;
    }
    const auto ready = chooser::encode({ { "ready", true } });
    send(ready.first(2));
    send(ready.mid(2));
    if (title == "wait") {
        while (read(STDIN_FILENO, buffer, sizeof(buffer)) > 0) { }
        // A late accept racing Request.Close cannot replace cancellation.
    }
    const auto filters = request.value("filters").toArray();
    if (title == "open"
        && (request["method"] != "OpenFile" || request["folder"] != "/test/a & b" || request["modal"].toBool(true)
            || request["filter"] != 1 || request["app"] != "org.example.App" || request["parent"] != "wayland:owner"
            || filters.size() != 2 || request["accept"] != "_Open"
            || filters[1].toObject().value("types").toArray() != QJsonArray { "image/*" }
            || filters[1].toObject().value("globs").toArray() != QJsonArray { "*.[Pp]ng" })) {
        return 4;
    }
    QJsonArray paths;
    if (request["method"] == "SaveFiles") {
        const auto files = request["files"].toArray();
        for (const auto& name : files) {
            const QByteArray path = "/test/" + chooser::unbase64(name.toString());
            paths.append(QString::fromLatin1(path.toBase64()));
        }
    } else {
        const QByteArray path = title == "relative" ? "relative.txt" : "/test/one & #%.txt";
        paths.append(QString::fromLatin1(path.toBase64()));
        if (request["multiple"].toBool() || title == "extra") {
            paths.append(QString::fromLatin1(QByteArray("/test/è.txt").toBase64()));
        }
    }
    QJsonArray choices;
    const auto offered = request["choices"].toArray();
    for (const auto& choice : offered) {
        choices.append(choice.toObject().value("initial"));
    }
    const auto response = chooser::encode({ { "response", 0 }, { "paths", paths }, { "choices", choices },
        { "filter", request.value("filter") }, { "writable", title == "edit" } });
    if (title == "partial") {
        send(response.chopped(1));
    } else if (title == "duplicate") {
        send(response + response);
    } else if (title == "large") {
        send(QByteArray::fromHex("56464331ffffffff"));
    } else {
        send(response);
    }
    if (title == "accept-blocked") {
        ::sleep(8);
    }
    return title == "failed-after-accept" ? 1 : 0;
}

QDBusMessage makeCall(const QString& title, const QString& id, const QVariantMap& options = {},
    const QString& method = QStringLiteral("OpenFile"))
{
    auto call = QDBusMessage::createMethodCall(service, object, iface, method);
    call << QVariant::fromValue(QDBusObjectPath(handle + id)) << QStringLiteral("org.example.App")
         << QStringLiteral("wayland:owner") << title << options;
    return call;
}

QDBusMessage closeRequest(const QString& id)
{
    return QDBusMessage::createMethodCall(
        service, handle + id, QStringLiteral("org.freedesktop.impl.portal.Request"), QStringLiteral("Close"));
}

} // namespace

class ChooserTest : public QObject {
    Q_OBJECT

    QDBusConnection bus = QDBusConnection::sessionBus();
    QProcess broker;

    bool start(const QString& files)
    {
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("XDG_CURRENT_DESKTOP"), QStringLiteral("Vela"));
        env.insert(QStringLiteral("QT_WAYLAND_RECONNECT"), QStringLiteral("1"));
        broker.setProcessEnvironment(env);
        broker.setProcessChannelMode(QProcess::ForwardedChannels);
        broker.start(QCoreApplication::applicationFilePath(), { "--serve", files });
        return broker.waitForStarted(5000);
    }

    Reply invoke(const QDBusMessage& request) { return bus.asyncCall(request, 7000); }

    void expect(Reply& reply, uint code)
    {
        QTRY_VERIFY_WITH_TIMEOUT(reply.isFinished(), 8000);
        QVERIFY2(!reply.isError(), qPrintable(reply.error().message()));
        QCOMPARE(reply.value(), code);
        if (code != 0) {
            QVERIFY(reply.argumentAt<1>().isEmpty());
        }
    }

private slots:
    void initTestCase()
    {
        QVERIFY(qEnvironmentVariableIntValue("VELA_TEST_PRIVATE_BUS"));
        QVERIFY(bus.isConnected());
        QVERIFY(!bus.interface()->isServiceRegistered(service).value());
        QVERIFY(bus.registerService(desktop));
        portal::registerTypes();
    }

    void init()
    {
        QVERIFY(start(QCoreApplication::applicationFilePath()));
        QTRY_VERIFY(bus.interface()->isServiceRegistered(service).value());
    }

    void cleanup()
    {
        if (broker.state() != QProcess::NotRunning) {
            broker.terminate();
            QVERIFY(broker.waitForFinished(5000));
        }
        QTRY_VERIFY(!bus.interface()->isServiceRegistered(service).value());
    }

    void options()
    {
        using namespace portal;
        QList<Choice> choices { { "format", "Format", { { "text", "Same" }, { "ini", "Same" } }, "ini" },
            { "read", "Read only", {}, "true" } };
        QList<Filter> filters { { "Images", { { 0, "*.txt" } } }, imageFilter() };
        auto reply = invoke(makeCall("open", "options",
            {
                { "accept_label", "_Open" },
                { "current_folder", QByteArray("/test/a & b") + '\0' },
                { "modal", false },
                { "multiple", true },
                { "choices", QVariant::fromValue(choices) },
                { "filters", QVariant::fromValue(filters) },
                { "current_filter", QVariant::fromValue(imageFilter()) },
            }));
        expect(reply, 0);
        const auto out = reply.argumentAt<1>();
        const QList<Pair> answers { { "format", "ini" }, { "read", "true" } };
        QVERIFY(qdbus_cast<QList<Pair>>(out["choices"]) == answers);
        QVERIFY(qdbus_cast<Filter>(out["current_filter"]) == imageFilter());
        QCOMPARE(out["uris"].toStringList(),
            (QStringList { "file:///test/one%20%26%20%23%25.txt", "file:///test/%C3%A8.txt" }));
        QCOMPARE(out["writable"].typeId(), QMetaType::Bool);
        QVERIFY(!out["writable"].toBool());

        auto editable = invoke(makeCall("edit", "editable"));
        expect(editable, 0);
        const auto grant = editable.argumentAt<1>().value("writable");
        QCOMPARE(grant.typeId(), QMetaType::Bool);
        QVERIFY(grant.toBool());
    }

    void saves()
    {
        auto reply =
            invoke(makeCall("save", "one", { { "current_filter", QVariant::fromValue(imageFilter()) } }, "SaveFile"));
        expect(reply, 0);
        QVERIFY(qdbus_cast<portal::Filter>(reply.argumentAt<1>().value("current_filter")) == imageFilter());
        QVERIFY(!reply.argumentAt<1>().contains("writable"));
        const QByteArrayList batch { QByteArray("\xff\0", 2), QByteArray("two.jpg\0", 8) };
        reply = invoke(makeCall("many", "many", { { "files", QVariant::fromValue(batch) } }, "SaveFiles"));
        expect(reply, 0);
        QCOMPARE(reply.argumentAt<1>().value("uris").toStringList(),
            (QStringList { "file:///test/%FF", "file:///test/two.jpg" }));
        const QByteArrayList invalid { ".", "..", "sub/file", "/file", QByteArray("a\0b", 3) };
        for (const QByteArray& name : invalid) {
            reply = invoke(
                makeCall("many", "many", { { "files", QVariant::fromValue(QByteArrayList { name }) } }, "SaveFiles"));
            expect(reply, 2);
        }
    }

    void cancellationsAndFailures()
    {
        for (const auto* title : { "cancel", "partial", "large", "failure", "relative", "extra" }) {
            auto result = invoke(makeCall(QString::fromLatin1(title), "again"));
            expect(result, qstrcmp(title, "cancel") == 0 ? 1u : 2u);
        }
    }

    void completeResponseIsFinal()
    {
        for (const auto* title : { "duplicate", "failed-after-accept" }) {
            auto result = invoke(makeCall(QString::fromLatin1(title), "final"));
            expect(result, 0);
        }
    }

    void blockedAfterResponse()
    {
        // A pool worker may still be waiting on a mount during Qt teardown.
        auto result = invoke(makeCall("accept-blocked", "accept"));
        expect(result, 0);
        result = invoke(makeCall("cancel-blocked", "cancel"));
        expect(result, 1);
    }

    void concurrentClose()
    {
        auto waiting = invoke(makeCall("wait", "first"));
        auto duplicate = invoke(makeCall("another", "first"));
        auto second = invoke(makeCall("second", "second"));
        expect(duplicate, 2);
        expect(second, 0);
        QVERIFY(!waiting.isFinished());
        const QString otherName = "unrelated-client";
        {
            auto other = QDBusConnection::connectToBus(QDBusConnection::SessionBus, otherName);
            QCOMPARE(other.call(closeRequest("first")).errorName(), "org.freedesktop.DBus.Error.AccessDenied");
            QCOMPARE(other.call(makeCall("wait", "other")).errorName(), "org.freedesktop.DBus.Error.AccessDenied");
        }
        QDBusConnection::disconnectFromBus(otherName);
        QCOMPARE(bus.call(closeRequest("first")).type(), QDBusMessage::ReplyMessage);
        expect(waiting, 1);
        QCOMPARE(bus.call(closeRequest("first")).type(), QDBusMessage::ErrorMessage);

        for (int i = 0; i < 4; ++i) {
            auto quick = invoke(makeCall("wait", "first"));
            const auto closed = bus.call(closeRequest("first"));
            QVERIFY2(closed.type() == QDBusMessage::ReplyMessage, qPrintable(closed.errorMessage()));
            expect(quick, 1);
        }
    }

    void ownerChange()
    {
        auto waiting = invoke(makeCall("wait", "owner"));
        QVERIFY(bus.unregisterService(desktop));
        expect(waiting, 1);
        QVERIFY(bus.registerService(desktop));
        auto next = invoke(makeCall("again", "owner"));
        expect(next, 0);
    }

    void brokerLostDuringBlockedRead()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        auto reply =
            invoke(makeCall("blocked", "paused", { { "current_folder", QFile::encodeName(root.path()) + '\0' } }));
        QFile marker(root.filePath("alive"));
        QTRY_VERIFY(marker.size() > 0);
        QVERIFY(marker.open(QIODevice::ReadOnly));
        QVERIFY(::flock(marker.handle(), LOCK_EX | LOCK_NB) < 0 && errno == EWOULDBLOCK);
        broker.kill();
        QVERIFY(broker.waitForFinished(5000));
        QTRY_VERIFY(reply.isFinished());
        QVERIFY(reply.isError());
        QTRY_VERIFY_WITH_TIMEOUT(::flock(marker.handle(), LOCK_EX | LOCK_NB) == 0, 2000);
    }

    void missingProgram()
    {
        broker.terminate();
        QVERIFY(broker.waitForFinished(5000));
        QTemporaryDir empty;
        QVERIFY(empty.isValid());
        QVERIFY(start(empty.filePath("does-not-exist")));
        QTRY_VERIFY(bus.interface()->isServiceRegistered(service).value());
        auto reply = invoke(makeCall("call", "one"));
        expect(reply, 2);
    }
};

int main(int argc, char** argv)
{
    if (argc == 3 && qstrcmp(argv[1], "--serve") == 0) {
        return portal::run(argc, argv, QFile::decodeName(argv[2]));
    }
    if (argc == 2 && qstrcmp(argv[1], "--portal") == 0) {
        return simulated();
    }
    QCoreApplication app(argc, argv);
    ChooserTest tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "chooser_test.moc"
