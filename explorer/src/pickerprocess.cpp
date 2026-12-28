// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pickerprocess.h"

#include "controls.h"
#include "filethumbnails.h"
#include "foreignparent.h"
#include "picker.h"
#include "places.h"
#include "wire.h"

#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSocketNotifier>
#include <QThreadPool>
#include <QTimer>

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

namespace vela::files {
namespace {

bool prepare(int fd)
{
    struct stat status { };
    if (::fstat(fd, &status) != 0 || !S_ISFIFO(status.st_mode)) {
        return false;
    }
    const int flags = ::fcntl(fd, F_GETFL);
    return flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

class Channel final : public QObject {
public:
    explicit Channel(controls::Application& ui)
        : m_ui(ui)
    {
        m_write.setEnabled(false);
        connect(&m_read, &QSocketNotifier::activated, this, [this] { receive(); });
        connect(&m_write, &QSocketNotifier::activated, this, [this] { flush(); });
    }

private:
    // The broker writes one request, then keeps its end open. EOF closes
    // this picker even while the user is in the replacement dialog.
    void receive()
    {
        char buffer[16384];
        for (;;) {
            const ssize_t count = ::read(STDIN_FILENO, buffer, sizeof(buffer));
            if (count < 0 && errno == EINTR) {
                continue;
            }
            if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                return;
            }
            if (count <= 0 || m_picker) {
                m_read.setEnabled(false);
                QCoreApplication::exit(2);
                return;
            }
            m_input.append(buffer, count);
            QJsonObject request;
            const auto state = chooser::take(m_input, request);
            if (state == chooser::Frame::More) {
                continue;
            }
            if (state != chooser::Frame::Ready || !m_input.isEmpty() || !open(request)) {
                m_read.setEnabled(false);
                QCoreApplication::exit(2);
            }
            return;
        }
    }

    bool open(const QJsonObject& request)
    {
        const auto method = request["method"].toString();
        if (method != QLatin1String("OpenFile") && method != QLatin1String("SaveFile")
            && method != QLatin1String("SaveFiles")) {
            return false;
        }

        m_places = std::make_unique<Places>(nullptr, Places::Use::Picker);
        m_picker = std::make_unique<Picker>(request);
        connect(m_picker.get(), &Picker::mountRequested, m_places.get(), &Places::mount);
        connect(m_places.get(), &Places::mounted, m_picker.get(), &Picker::mounted);
        m_engine = std::make_unique<QQmlApplicationEngine>();
        m_ui.attach(*m_engine);
        m_engine->addImageProvider(QStringLiteral("filethumb"), new FileThumbnailProvider);
        m_engine->setInitialProperties({ { QStringLiteral("picker"), QVariant::fromValue(m_picker.get()) },
            { QStringLiteral("locations"), QVariant::fromValue(m_places.get()) } });
        auto* window = m_ui.loadWindow(*m_engine, QStringLiteral("Vela.Files"), QStringLiteral("PickerWindow"));
        if (!window) {
            return false;
        }

        connect(
            window, &QQuickWindow::frameSwapped, this,
            [this] {
                m_ready = true;
                if (m_result.isEmpty() || m_result["response"].toInt(-1) == 0) {
                    send({ { "ready", true } });
                    if (!m_result.isEmpty()) {
                        send(m_result);
                    }
                }
            },
            Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection));
        connect(m_picker.get(), &Picker::finished, this, [this](const QJsonObject& result) {
            m_result = result;
            if (m_ready || result["response"].toInt(-1) != 0) {
                send(result);
            }
        });
        // A fast listing can populate the first swap. Give it up to 12 ms
        // without blocking the event loop or waiting on a slow filesystem.
        auto* firstFrame = new QTimer(window);
        firstFrame->setSingleShot(true);
        const auto parentId = request["parent"].toString();
        const auto modal = request["modal"].toBool(true);
        firstFrame->callOnTimeout([window, firstFrame, parentId, modal] {
            firstFrame->deleteLater();
            showPicker(window, parentId, modal);
        });
        auto* folder = m_picker->folder();
        auto showOnNextTurn = [firstFrame, folder] {
            if (firstFrame->isActive() && firstFrame->interval() > 0 && (folder->count() > 0 || !folder->loading())) {
                firstFrame->start(0);
            }
        };
        connect(folder, &FolderModel::countChanged, firstFrame, showOnNextTurn);
        connect(folder, &FolderModel::loadingChanged, firstFrame, showOnNextTurn);
        firstFrame->start(12);
        m_picker->begin();
        return true;
    }

    void send(const QJsonObject& message)
    {
        const auto data = chooser::encode(message);
        if (data.isEmpty()) {
            QCoreApplication::exit(2);
            return;
        }
        m_last = message.contains("response");
        m_output.append(data);
        flush();
    }

    void flush()
    {
        while (!m_output.isEmpty()) {
            const auto count = ::write(STDOUT_FILENO, m_output.constData(), m_output.size());
            if (count < 0 && errno == EINTR) {
                continue;
            }
            if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                m_write.setEnabled(true);
                return;
            }
            if (count <= 0) {
                m_write.setEnabled(false);
                QCoreApplication::exit(2);
                return;
            }
            m_output.remove(0, count);
        }
        m_write.setEnabled(false);
        if (m_last) {
            QCoreApplication::exit(0);
        }
    }

    controls::Application& m_ui;
    QSocketNotifier m_read { STDIN_FILENO, QSocketNotifier::Read };
    QSocketNotifier m_write { STDOUT_FILENO, QSocketNotifier::Write };
    QByteArray m_input;
    QByteArray m_output;
    QJsonObject m_result;
    bool m_ready = false;
    bool m_last = false;
    std::unique_ptr<Places> m_places;
    std::unique_ptr<Picker> m_picker;
    std::unique_ptr<QQmlApplicationEngine> m_engine;
};

} // namespace

int runPicker(controls::Application& ui)
{
    if (!prepare(STDIN_FILENO) || !prepare(STDOUT_FILENO)) {
        return 2;
    }
    // Redirect a slow visit even on a single-core guest.
    auto* pool = QThreadPool::globalInstance();
    pool->setMaxThreadCount(qMax(2, pool->maxThreadCount()));
    std::signal(SIGPIPE, SIG_IGN);
    QGuiApplication::setQuitOnLastWindowClosed(false);
    Channel channel(ui);
    return QGuiApplication::exec();
}

} // namespace vela::files
