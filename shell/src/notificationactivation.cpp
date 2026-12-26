// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "notificationactivation.h"

#include "compositorsocket.h"
#include "surfacewatch.h"
#include "waylandpresence.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QGuiApplication>
#include <QLocalSocket>
#include <QTimer>
#include <QWindow>
#include <QtDebug>
#include <QtGui/qguiapplication_platform.h>

#include <utility>
#include <wayland-client-protocol.h>

namespace {

// One click: the token and the compositor's answer about the process, asked
// for together. Deletes itself once it has told `done`.
class Click : public QObject, public QtWayland::xdg_activation_token_v1 {
    Q_OBJECT

public:
    Click(NotificationActivation* activation, std::function<void(const QString&)> done)
        : QObject(activation)
        , m_activation(activation)
        , m_done(std::move(done))
    {
        QTimer::singleShot(NotificationActivation::timeoutMs, this, [this] {
            qWarning("vela-shell: the compositor is late, a notification's app may not come to the front");
            finish();
        });
    }

    ~Click() override
    {
        if (isInitialized()) {
            destroy();
        }
    }

    void requestToken(QWindow* clicked)
    {
        auto* wayland = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
        const quint64 generation = m_activation->seatGeneration();
        if (!generation || !wayland || !wayland->lastInputSeat() || !clicked || !m_activation->isActive()) {
            tokenDone({});
            return;
        }
        // The click's, now: another may come before the surface does.
        const uint serial = wayland->lastInputSerial();
        wl_seat* seat = wayland->lastInputSeat();
        SurfaceWatch* watch = SurfaceWatch::get(clicked);
        if (wl_surface* surface = watch->surface()) {
            // Queue the token synchronously while the pointer is still on the
            // clicked popup, avoiding an extra round-trip race.
            init(m_activation->get_activation_token());
            set_serial(serial, seat);
            set_surface(surface);
            commit();
            return;
        }
        if (!watch->isWatching()) {
            tokenDone({});
            return;
        }
        connect(watch, &SurfaceWatch::ready, this, [this, watch, serial, seat, generation](wl_surface* surface) {
            disconnect(watch, nullptr, this, nullptr);
            auto* current = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
            if (!m_done) {
                return;
            }
            if (!m_activation->isActive() || !current || generation != m_activation->seatGeneration()
                || current->seat() != seat) {
                tokenDone({});
                return;
            }
            init(m_activation->get_activation_token());
            set_serial(serial, seat);
            set_surface(surface);
            commit();
        });
        connect(watch, &SurfaceWatch::lost, this, [this, watch] {
            disconnect(watch, nullptr, this, nullptr);
            tokenDone({});
        });
        watch->refresh();
    }

    void requestX11(const QString& sender)
    {
        const QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.interface()) {
            x11Done();
            return;
        }
        auto* lookup = new QDBusPendingCallWatcher(
            bus.interface()->asyncCall(QStringLiteral("GetConnectionUnixProcessID"), sender), this);
        connect(lookup, &QDBusPendingCallWatcher::finished, this, [this, lookup] {
            const QDBusPendingReply<uint> pid = *lookup;
            if (pid.isError()) {
                x11Done(); // it has left the bus
                return;
            }
            connect(&m_socket, &QLocalSocket::connected, this,
                [this, line = QByteArray("allow-activation ") + QByteArray::number(pid.value()) + '\n'] {
                    m_socket.write(line);
                });
            connect(&m_socket, &QLocalSocket::readyRead, this, [this] {
                if (m_socket.canReadLine()) {
                    x11Done();
                }
            });
            connect(&m_socket, &QLocalSocket::errorOccurred, this, [this] { x11Done(); });
            m_socket.connectToServer(compositor::socketPath());
        });
    }

protected:
    void xdg_activation_token_v1_done(const QString& token) override { tokenDone(token); }

private:
    void tokenDone(const QString& token)
    {
        m_token = token;
        m_tokenDone = true;
        finishIfReady();
    }
    void x11Done()
    {
        m_x11Done = true;
        finishIfReady();
    }
    void finishIfReady()
    {
        if (m_tokenDone && m_x11Done) {
            finish();
        }
    }
    void finish()
    {
        if (const auto done = std::exchange(m_done, nullptr)) {
            deleteLater();
            done(m_token);
        }
    }

    NotificationActivation* m_activation;
    std::function<void(const QString&)> m_done;
    QLocalSocket m_socket;
    QString m_token;
    bool m_tokenDone = false;
    bool m_x11Done = false;
};

} // namespace

NotificationActivation::NotificationActivation()
    : QWaylandClientExtensionTemplate(1)
    , m_seat(new WaylandPresence(&wl_seat_interface, this))
{
    initialize();
}

NotificationActivation::~NotificationActivation()
{
    qDeleteAll(findChildren<Click*>(Qt::FindDirectChildrenOnly)); // before the manager they came from
    if (isInitialized()) {
        destroy();
    }
}

quint64 NotificationActivation::seatGeneration() const
{
    return m_seat->generation();
}

void NotificationActivation::prepare(
    const QString& sender, QWindow* clicked, std::function<void(const QString& token)> done)
{
    auto* click = new Click(this, std::move(done));
    click->requestToken(clicked);
    click->requestX11(sender);
}

#include "notificationactivation.moc"
#include "moc_notificationactivation.cpp"
