// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// An app that sends notifications, for the tests (tests/functional): one
// window, and one notification with a default action for each line on stdin,
// the line being its summary. Like Chromium, Electron and libnotify's apps,
// it raises its window when the action comes, with the activation token that
// came just before, if one did. QT_QPA_PLATFORM chooses Wayland or X11.
// --button adds a second action, --brief requests a short timeout and
// --ignore records the action without asking for activation.
// --inline-reply asks for a reply field and prints the received text.
// --without-token asks for activation but ignores the received token.
//
// It prints "window <X11 id, or 0>", then "notified <id>", "token <id>",
// "action <id> <key>" and "closed <id> <reason>" as they happen.

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QGuiApplication>
#include <QPainter>
#include <QRasterWindow>
#include <QSocketNotifier>
#include <QVariantMap>

#include <cstdio>
#include <string>
#include <unistd.h>

namespace {

constexpr QLatin1String service("org.freedesktop.Notifications");
constexpr QLatin1String path("/org/freedesktop/Notifications");

class Notifier : public QRasterWindow {
    Q_OBJECT

public:
    Notifier()
    {
        QDBusConnection bus = QDBusConnection::sessionBus();
        bus.connect(service, path, service, QStringLiteral("ActivationToken"), this, SLOT(token(uint, QString)));
        bus.connect(service, path, service, QStringLiteral("ActionInvoked"), this, SLOT(action(uint, QString)));
        bus.connect(service, path, service, QStringLiteral("NotificationReplied"), this, SLOT(replied(uint, QString)));
        bus.connect(service, path, service, QStringLiteral("NotificationClosed"), this, SLOT(closed(uint, uint)));
    }

    void notify(const QString &summary)
    {
        QDBusMessage call = QDBusMessage::createMethodCall(service, path, service, QStringLiteral("Notify"));
        QStringList actions { QStringLiteral("default"), QStringLiteral("Open") };
        if (QCoreApplication::arguments().contains(QStringLiteral("--button"))) {
            actions << QStringLiteral("reply") << QStringLiteral("Reply");
        }
        if (QCoreApplication::arguments().contains(QStringLiteral("--inline-reply"))) {
            actions << QStringLiteral("inline-reply") << QStringLiteral("Reply");
        }
        const int timeout = QCoreApplication::arguments().contains(QStringLiteral("--brief")) ? 1200 : 120000;
        call << QStringLiteral("vela-notifier") << 0u << QString() << summary << QStringLiteral("Body") << actions
             << QVariantMap() << timeout;
        const QDBusMessage reply = QDBusConnection::sessionBus().call(call);
        std::printf("notified %u\n", reply.arguments().value(0).toUInt());
    }

public slots:
    void token(uint id, const QString &value)
    {
        std::printf("token %u\n", id);
        if (!QCoreApplication::arguments().contains(QStringLiteral("--without-token"))) {
            qputenv("XDG_ACTIVATION_TOKEN", value.toUtf8()); // requestActivate() uses it
        }
    }
    void action(uint id, const QString &key)
    {
        std::printf("action %u %s\n", id, qPrintable(key));
        if (!QCoreApplication::arguments().contains(QStringLiteral("--ignore"))) {
            requestActivate();
        }
    }
    void replied(uint id, const QString &text) { std::printf("reply %u %s\n", id, qPrintable(text)); }
    void closed(uint id, uint reason) { std::printf("closed %u %u\n", id, reason); }

protected:
    void paintEvent(QPaintEvent *) override { QPainter(this).fillRect(QRect({}, size()), QColor(0, 192, 0)); }
};

} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0); // the test reads it from a file
    QGuiApplication app(argc, argv);
    Notifier window;
    window.setTitle(QStringLiteral("vela-notifier"));
    window.resize(300, 200);
    window.show();
    std::printf("window %llu\n",
        app.platformName() == QLatin1String("xcb") ? static_cast<unsigned long long>(window.winId()) : 0ull);

    std::string pending;
    QSocketNotifier input(STDIN_FILENO, QSocketNotifier::Read);
    QObject::connect(&input, &QSocketNotifier::activated, &app, [&] {
        char buffer[256];
        const ssize_t n = read(STDIN_FILENO, buffer, sizeof(buffer));
        if (n <= 0) {
            input.setEnabled(false);
            return;
        }
        pending.append(buffer, size_t(n));
        for (size_t end; (end = pending.find('\n')) != std::string::npos; pending.erase(0, end + 1)) {
            window.notify(QString::fromStdString(pending.substr(0, end)));
        }
    });
    return app.exec();
}

#include "vela-notifier.moc"
