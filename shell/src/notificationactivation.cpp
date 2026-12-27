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
#include <QTouchEvent>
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

    void requestToken(QWindow* clicked, uint touchSerial)
    {
        auto* wayland = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
        const quint64 generation = m_activation->seatGeneration();
        if (!generation || !wayland || !wayland->lastInputSeat() || !clicked || !m_activation->isActive()) {
            tokenDone({});
            return;
        }
        // The click's, now: another may come before the surface does.
        wl_seat* seat = wayland->lastInputSeat();
        if (touchSerial) {
            // A native touch on a popup leaves both pointer and keyboard
            // where they are. Ask with the touch serial alone: wlroots
            // rejects a source surface that has neither kind of focus.
            init(m_activation->get_activation_token());
            set_serial(touchSerial, seat);
            commit();
            return;
        }
        const uint serial = wayland->lastInputSerial();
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

void NotificationActivation::watch(QWindow* window, bool popups)
{
    if (popups) {
        m_popups = window;
    } else {
        m_center = window;
    }
    window->installEventFilter(this);
}

// lastInputSerial() already names the last press in the batch when
// Qt dispatches the first. Keep the actual serial for each contact.
void NotificationActivation::touchDown(wl_surface* surface, int id, uint serial)
{
    if (surface && m_popups && SurfaceWatch::get(m_popups)->surface() == surface) {
        m_popupInput.pending.insert(id, serial);
    } else if (surface && m_center && SurfaceWatch::get(m_center)->surface() == surface) {
        m_centerInput.pending.insert(id, serial);
    }
}

// Observe the window before Quick turns a touch into a click, including
// clicks on action buttons, whose clicked() carries no device.
bool NotificationActivation::eventFilter(QObject* window, QEvent* event)
{
    Input& input = window == m_popups ? m_popupInput : m_centerInput;
    switch (event->type()) {
    case QEvent::TouchBegin:
    case QEvent::TouchUpdate:
    case QEvent::TouchEnd: {
        // Several fingers may lift in this event. Quick tells us which
        // one triggered the button when it invokes the action.
        const auto* touch = static_cast<QTouchEvent*>(event);
        input.released.clear();
        for (const auto& point : touch->points()) {
            if (point.state() == QEventPoint::State::Pressed) {
                input.contacts.insert(point.id(), input.pending.take(point.id()));
            } else if (point.state() == QEventPoint::State::Released) {
                input.released.insert(point.id(), input.contacts.take(point.id()));
            }
        }
        break;
    }
    case QEvent::TouchCancel:
        // The Wayland listener may already have the next sequence.
        // Cancel only the contacts that Qt has started delivering.
        input.contacts.clear();
        input.released.clear();
        break;
    case QEvent::Hide: input = {}; break;
    default: break;
    }
    // TouchEnd is the last contact on this window, even over different
    // buttons. A PointHandler on the stack would only follow the first.
    if (window == m_popups
        && (event->type() == QEvent::TouchBegin || event->type() == QEvent::TouchEnd
            || event->type() == QEvent::TouchCancel || event->type() == QEvent::Hide)) {
        window->setProperty("touching", event->type() == QEvent::TouchBegin);
    }
    return false;
}

void NotificationActivation::prepare(
    const QString& sender, QWindow* clicked, int contactId, std::function<void(const QString& token)> done)
{
    auto* click = new Click(this, std::move(done));
    Input& input = clicked == m_popups ? m_popupInput : m_centerInput;
    click->requestToken(clicked, input.released.take(contactId));
    click->requestX11(sender);
}

#include "notificationactivation.moc"
#include "moc_notificationactivation.cpp"
