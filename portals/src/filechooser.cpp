// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "filechooser.h"

#include "options.h"
#include "wire.h"

#include <QDBusConnectionInterface>
#include <QDBusVirtualObject>
#include <QProcess>
#include <QTimer>

#include <csignal>
#include <utility>
#include <sys/prctl.h>
#include <unistd.h>

namespace vela::portal {

namespace {
constexpr QLatin1StringView desktop("org.freedesktop.portal.Desktop");
constexpr QLatin1StringView prefix("/org/freedesktop/portal/desktop/request");
constexpr QLatin1StringView requestInterface("org.freedesktop.impl.portal.Request");
constexpr int maxRequests = 8;
constexpr uint cancel = 1;
constexpr uint failed = 2;

void refuse(const QDBusConnection& bus, const QDBusMessage& call)
{
    call.setDelayedReply(true);
    bus.send(call.createErrorReply(QDBusError::AccessDenied, QStringLiteral("Expected the desktop portal")));
}
} // namespace

class Request final : public QObject {
public:
    Request(
        QObject* parent, const QDBusConnection& bus, const QDBusMessage& call, const QString& handle, Options options)
        : QObject(parent)
        , m_bus(bus)
        , m_call(call)
        , m_handle(handle)
        , m_options(std::move(options))
    {
        m_timer.setSingleShot(true);
        connect(&m_timer, &QTimer::timeout, this, [this] { finish(failed); });
        connect(&m_child, &QProcess::readyReadStandardOutput, this, &Request::receive);
        connect(&m_child, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            // A crash still produces finished(), where the pipe is drained.
            if (error != QProcess::Crashed) {
                finish(failed);
            }
        });
        connect(&m_child, &QProcess::finished, this, &Request::exited);
    }

    void start(const QString& program, const QByteArray& data)
    {
        m_call.setDelayedReply(true);
        auto env = QProcessEnvironment::systemEnvironment();
        // An imported parent belongs to one display connection. A failed
        // chooser must finish the call, never reappear on a new display.
        env.remove(QStringLiteral("QT_WAYLAND_RECONNECT"));
        env.insert(QStringLiteral("QT_NO_XDG_DESKTOP_PORTAL"), QStringLiteral("1"));
        env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("wayland"));
        m_child.setProcessEnvironment(env);
        m_child.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        // EOF asks a healthy chooser to leave the event loop. Also
        // cover a dead broker while the child is blocked before its
        // first event or inside the global thread pool at shutdown.
        m_child.setChildProcessModifier([parent = getpid()] {
            if (prctl(PR_SET_PDEATHSIG, SIGTERM) == -1 || getppid() != parent) {
                _exit(1);
            }
        });
        m_timer.start(20000);
        m_child.start(program, { QStringLiteral("--portal") });
        if (m_child.write(data) != data.size()) {
            finish(failed);
        }
        // Keep stdin open. EOF also closes the chooser if the broker dies.
    }

    void abandon() { finish(cancel); }

    bool matches(const QString& path) const { return !m_done && path == m_handle; }
    bool owns(const QDBusMessage& call) const { return call.service() == m_call.service(); }

private:
    void receive()
    {
        if (m_done) {
            m_child.readAllStandardOutput();
            return;
        }
        m_input += m_child.readAllStandardOutput();
        while (!m_input.isEmpty()) {
            QJsonObject frame;
            const auto state = chooser::take(m_input, frame);
            if (state == chooser::Frame::More) {
                if (m_ready && !m_timer.isActive()) {
                    m_timer.start(3000); // A started result must finish.
                }
                return;
            }
            if (state == chooser::Frame::Invalid) {
                finish(failed);
                return;
            }
            if (frame.value("ready").toBool()) {
                if (m_ready || frame.size() != 1) {
                    finish(failed);
                    return;
                }
                m_ready = true;
                m_timer.stop(); // The user can take as long as needed.
                continue;
            }

            // The first complete result is final. A slow directory worker
            // can hold up Qt teardown after the user has made their choice.
            // Reap the child independently of completing the D-Bus request.
            const int response = frame.value("response").toInt(-1);
            if (response == int(cancel)) {
                finish(cancel);
            } else if (m_ready && response == 0) {
                if (const auto result = m_options.result(frame)) {
                    finish(0, *result);
                } else {
                    finish(failed);
                }
            } else {
                finish(failed);
            }
            return;
        }
    }

    void exited()
    {
        if (!m_done) {
            receive();
            if (!m_done) {
                finish(failed);
            }
        }
        deleteLater();
    }

    void finish(uint response, const QVariantMap& result = {})
    {
        if (!m_done) {
            m_done = true;
            m_timer.stop();
            m_bus.send(m_call.createReply(QVariantList { response, result }));
            if (m_child.state() != QProcess::NotRunning) {
                m_child.closeWriteChannel();
                QTimer::singleShot(500, &m_child, &QProcess::terminate);
                QTimer::singleShot(1500, &m_child, &QProcess::kill);
            }
        }
        if (m_child.state() == QProcess::NotRunning) {
            deleteLater();
        }
    }

    QDBusConnection m_bus;
    QDBusMessage m_call;
    QString m_handle;
    Options m_options;
    QProcess m_child;
    QTimer m_timer;
    QByteArray m_input;
    bool m_ready = false;
    bool m_done = false;
};

// Qt routes a D-Bus message before dispatching it to the object's thread.
// When Close immediately follows OpenFile, the thread need not have run
// OpenFile yet. Register the whole subtree once, then resolve live handles
// in dispatch order on the same thread.
class FileChooser::Handles final : public QDBusVirtualObject {
public:
    explicit Handles(FileChooser* chooser)
        : QDBusVirtualObject(chooser)
        , m_chooser(chooser)
    {
    }

    QString introspect(const QString& path) const override
    {
        return m_chooser->find(path)
            ? QStringLiteral(
                  "<interface name=\"org.freedesktop.impl.portal.Request\"><method name=\"Close\"/></interface>")
            : QString();
    }

    bool handleMessage(const QDBusMessage& call, const QDBusConnection& bus) override
    {
        if (call.interface() != requestInterface || call.member() != QLatin1String("Close")
            || !call.signature().isEmpty()) {
            return false;
        }
        auto* request = m_chooser->find(call.path());
        if (!request) {
            bus.send(call.createErrorReply(QDBusError::UnknownObject, QStringLiteral("No pending request")));
        } else if (!request->owns(call)) {
            refuse(bus, call);
        } else {
            request->abandon();
            bus.send(call.createReply());
        }
        return true;
    }

private:
    FileChooser* m_chooser;
};

Request* FileChooser::find(const QString& path) const
{
    for (auto* request : m_active) {
        if (request->matches(path)) {
            return request;
        }
    }
    return nullptr;
}

bool FileChooser::registerRequests()
{
    return m_bus.registerVirtualObject(prefix, new Handles(this), QDBusConnection::SubPath);
}

FileChooser::FileChooser(QObject* root, const QDBusConnection& bus, const QString& files)
    : QDBusAbstractAdaptor(root)
    , m_bus(bus)
    , m_files(files)
    , m_frontend(desktop, bus, QDBusServiceWatcher::WatchForOwnerChange)
{
    registerTypes();
    connect(&m_frontend, &QDBusServiceWatcher::serviceOwnerChanged, this,
        [this](const QString&, const QString& previous, const QString& next) {
            if (!previous.isEmpty()) {
                for (auto* request : std::as_const(m_active)) {
                    request->abandon();
                }
            }
            m_owner = next;
        });
    m_owner = m_bus.interface()->serviceOwner(desktop).value();
}

uint FileChooser::begin(const QDBusObjectPath& handle, const QString& app, const QString& parent, const QString& title,
    const QVariantMap& options, const QDBusMessage& call)
{
    if (m_owner.isEmpty() || call.service() != m_owner) {
        refuse(m_bus, call);
        return failed;
    }
    if (m_active.size() >= maxRequests || !handle.path().startsWith(QString(prefix) + u'/') || find(handle.path())) {
        return failed;
    }
    auto parsed = Options::parse(call.member(), app, parent, title, options);
    if (!parsed) {
        return failed;
    }
    const auto packet = chooser::encode(parsed->request());
    if (packet.isEmpty()) {
        return failed;
    }
    auto* request = new Request(this, m_bus, call, handle.path(), std::move(*parsed));
    m_active.insert(request);
    connect(request, &QObject::destroyed, this, [this, request] { m_active.remove(request); });
    request->start(m_files, packet);
    return 0;
}

uint FileChooser::OpenFile(const QDBusObjectPath& handle, const QString& app, const QString& parent,
    const QString& title, const QVariantMap& options, const QDBusMessage& call, QVariantMap&)
{
    return begin(handle, app, parent, title, options, call);
}

uint FileChooser::SaveFile(const QDBusObjectPath& handle, const QString& app, const QString& parent,
    const QString& title, const QVariantMap& options, const QDBusMessage& call, QVariantMap&)
{
    return begin(handle, app, parent, title, options, call);
}

uint FileChooser::SaveFiles(const QDBusObjectPath& handle, const QString& app, const QString& parent,
    const QString& title, const QVariantMap& options, const QDBusMessage& call, QVariantMap&)
{
    return begin(handle, app, parent, title, options, call);
}

} // namespace vela::portal
