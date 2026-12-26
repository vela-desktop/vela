// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Unprivileged desktop adapter. No permission dialogs, portals
// or alternate capture routes. A missing API is an explicit failure.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "vela-bench-capture.h"
#include <QGuiApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusReply>
#include <QDBusArgument>
#include <QDBusVariant>
#include <QDBusUnixFileDescriptor>
#include <QEventLoop>
#include <QImage>
#include <QBuffer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QThread>
#include <QFile>
#include <QDir>
#include <QSet>
#include <KScreen/Config>
#include <KScreen/GetConfigOperation>
#include <KScreen/SetConfigOperation>
#include <KScreen/Output>
#include <KScreen/Mode>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static quint64 monotonicNs()
{
    timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) std::exit(1);
    return quint64(now.tv_sec) * 1000000000ull + now.tv_nsec;
}
static void fail(const QString &message)
{
    std::fprintf(stderr, "vela-bench-desktop: %s\n", qPrintable(message));
    std::exit(1);
}
static void print(const QJsonObject &value)
{
    const auto text = QJsonDocument(value).toJson(QJsonDocument::Compact);
    std::fwrite(text.constData(), 1, text.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}
static void resolveWaylandSocket()
{
    QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    while (runtime.size() > 1 && runtime.endsWith(QLatin1Char('/'))) runtime.chop(1);
    struct stat info;
    if (runtime.isEmpty() || lstat(QFile::encodeName(runtime).constData(), &info) || !S_ISDIR(info.st_mode)
        || info.st_uid != getuid() || (info.st_mode & 0777) != 0700)
        fail("invalid owned runtime directory");
    auto interface = QDBusConnection::sessionBus().interface();
    if (!interface) fail("no user bus interface");
    const auto pid = interface->servicePid(QStringLiteral("org.kde.KWin"));
    const auto uid = interface->serviceUid(QStringLiteral("org.kde.KWin"));
    if (!pid.isValid() || !uid.isValid() || !pid.value() || uid.value() != getuid())
        fail("KWin bus owner is not this UID");
    QStringList matches;
    const auto names = QDir(runtime).entryList(
        { QStringLiteral("wayland-*") }, QDir::System | QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
    if (names.size() > 64) fail("too many candidate Wayland endpoints");
    for (const auto &name : names) {
        const QByteArray path = QFile::encodeName(runtime + QLatin1Char('/') + name);
        if (lstat(path.constData(), &info) || !S_ISSOCK(info.st_mode) || info.st_uid != getuid()) continue;
        sockaddr_un address {};
        address.sun_family = AF_UNIX;
        if (size_t(path.size()) >= sizeof(address.sun_path)) continue;
        std::memcpy(address.sun_path, path.constData(), path.size() + 1);
        const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) fail("cannot allocate endpoint validation socket");
        ucred peer {};
        socklen_t size = sizeof(peer);
        const bool verified = !connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address))
            && !getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) && size == sizeof(peer) && peer.uid == uid.value()
            && peer.pid > 0 && uint(peer.pid) == pid.value();
        close(fd);
        if (verified) matches.append(name);
    }
    const auto currentPid = interface->servicePid(QStringLiteral("org.kde.KWin"));
    if (!currentPid.isValid() || currentPid.value() != pid.value())
        fail("KWin owner changed during endpoint validation");
    if (matches.size() != 1) fail("expected one live Wayland socket belonging to the KWin bus owner");
    print({ { "schema", 1 }, { "method", "kwin-socket-peer-v1" }, { "wayland_display", matches[0] },
        { "uid", qint64(uid.value()) }, { "pid", qint64(pid.value()) } });
}
static QJsonArray markers(const QImage &image)
{
    QJsonArray found;
    auto close = [](QRgb pixel, int r, int g, int b) {
        return std::abs(qRed(pixel) - r) <= 20 && std::abs(qGreen(pixel) - g) <= 20 && std::abs(qBlue(pixel) - b) <= 20;
    };
    for (int y = 0; y + 32 <= image.height(); ++y) {
        const auto row = reinterpret_cast<const QRgb *>(image.constScanLine(y));
        const auto prev = y ? reinterpret_cast<const QRgb *>(image.constScanLine(y - 1)) : nullptr;
        const auto bottom = reinterpret_cast<const QRgb *>(image.constScanLine(y + 31));
        const auto bits = reinterpret_cast<const QRgb *>(image.constScanLine(y + 16));
        for (int x = 0; x + 320 <= image.width(); ++x) {
            if (!close(row[x], 208, 32, 208) || !close(row[x + 15], 208, 32, 208) || !close(row[x + 16], 32, 208, 32)
                || !close(row[x + 31], 32, 208, 32))
                continue;
            if ((prev && close(prev[x], 208, 32, 208)) || !close(bottom[x], 208, 32, 208)) continue;
            for (int stride : { 17, 8 }) {
                if (x + 64 + 32 * stride > image.width()) continue;
                const int tail = x + 48 + 32 * stride;
                if (!close(row[x + 32 + 32 * stride], 32, 64, 224) || !close(row[tail], 224, 128, 32)
                    || !close(bottom[tail], 224, 128, 32))
                    continue;
                quint32 frame = 0;
                bool valid = true;
                for (int bit = 0; bit < 32; ++bit) {
                    const QRgb pixel = bits[x + 32 + bit * stride + stride / 2];
                    if (qRed(pixel) > 200 && qGreen(pixel) > 200 && qBlue(pixel) > 200)
                        frame |= quint32(1) << bit;
                    else if (!close(pixel, 32, 40, 48)) {
                        valid = false;
                        break;
                    }
                }
                if (valid) {
                    found.append(QJsonObject {
                        { "x", x }, { "y", y }, { "frame", qint64(frame) }, { "marker", "vela-frame-id-v2" } });
                    break;
                }
            }
            if (found.size() > 16) fail("ambiguous capture markers");
        }
    }
    return found;
}
// The scene's resize grip (a 16x16 square of its identity colour, inside its
// bottom-right corner) and its marker give its rectangle. Colours match within
// the markers' tolerance (desktop_pixels.py keeps the same rules): a colour
// pipeline may move a channel by a step or two. Only squares below the marker
// and not left of it count, where the window's corner can be.
static QJsonObject sceneRectangles(const QImage &image, const QJsonArray &found)
{
    QJsonObject result;
    for (const qint64 id : { qint64(0x715000), qint64(0x715002) }) {
        int headerCount = 0;
        QJsonObject header;
        for (const auto value : found) {
            const auto m = value.toObject();
            if (m["frame"].toInteger() == id) {
                ++headerCount;
                header = m;
            }
        }
        if (headerCount != 1) continue;
        const QRgb color = id == 0x715000 ? qRgb(200, 80, 120) : qRgb(200, 120, 80);
        const auto near = [color](QRgb pixel) {
            return std::abs(qRed(pixel) - qRed(color)) <= 20 && std::abs(qGreen(pixel) - qGreen(color)) <= 20
                && std::abs(qBlue(pixel) - qBlue(color)) <= 20;
        };
        int matches = 0, cx = 0, cy = 0;
        const int height = image.height(), width = image.width();
        const int left = header["x"].toInt(), below = header["y"].toInt() + 32;
        for (int y = below; y + 16 <= height && matches < 2; ++y) {
            const auto row = reinterpret_cast<const QRgb *>(image.constScanLine(y));
            const auto prev = reinterpret_cast<const QRgb *>(image.constScanLine(y - 1));
            const auto mid = reinterpret_cast<const QRgb *>(image.constScanLine(y + 8));
            const auto bottom = reinterpret_cast<const QRgb *>(image.constScanLine(y + 15));
            for (int x = left; x + 16 <= width && matches < 2; ++x) {
                if (!near(row[x]) || (x && near(row[x - 1])) || near(prev[x])) continue;
                if (!near(row[x + 15]) || !near(bottom[x]) || !near(bottom[x + 15]) || !near(mid[x + 8])) continue;
                ++matches;
                cx = x + 8;
                cy = y + 8;
            }
        }
        if (matches == 1) {
            const int x = header["x"].toInt() - 16, y = header["y"].toInt() - 16;
            result[QString::number(id)] = QJsonArray { x, y, cx - x + 16, cy - y + 16 };
        }
    }
    return result;
}
static QImage rgbImage(const QImage &image)
{
    if (image.isNull() || image.width() > 8192 || image.height() > 8192
        || quint64(image.width()) * image.height() > 16777216)
        fail("invalid image dimensions");
    // KWin may supply a borrowed pipe buffer, including an already packed image.
    // Always own the normalized bytes once the capture buffer is released.
    const QImage encoded =
        image.format() == QImage::Format_RGB888 ? image.copy() : image.convertToFormat(QImage::Format_RGB888);
    if (encoded.isNull()) fail("cannot convert capture to 8-bit RGB");
    return encoded;
}
static QJsonObject imageRecord(const QImage &encoded, bool includePng)
{
    // Match the exact 8-bit RGB pixels that the offline audit will decode.
    const QImage rgb32 = encoded.convertToFormat(QImage::Format_RGB32);
    if (rgb32.isNull()) fail("cannot prepare 8-bit detector pixels");
    QJsonArray tiles;
    for (int y = 0; y < 18; ++y) {
        const auto row = reinterpret_cast<const QRgb *>(rgb32.constScanLine((2 * y + 1) * rgb32.height() / 36));
        for (int x = 0; x < 32; ++x) tiles.append(int(row[(2 * x + 1) * rgb32.width() / 64] & 0xffffffu));
    }
    const auto found = markers(rgb32);
    QJsonObject record { { "width", encoded.width() }, { "height", encoded.height() }, { "markers", found },
        { "tiles", tiles }, { "rectangles", sceneRectangles(rgb32, found) } };
    if (includePng) {
        QByteArray png;
        QBuffer buffer(&png);
        if (!encoded.save(&buffer, "PNG")) fail("cannot encode capture");
        if (png.size() > 12 * 1024 * 1024) fail("capture exceeds the fixed 12 MiB PNG budget");
        record.insert("png_base64", QString::fromLatin1(png.toBase64()));
    }
    return record;
}
static KScreen::ConfigPtr wait(KScreen::ConfigOperation *operation, bool setting = false)
{
    QEventLoop loop;
    KScreen::ConfigPtr result;
    QString error;
    bool failed = false;
    QObject::connect(operation, &KScreen::ConfigOperation::finished, &loop, [&](KScreen::ConfigOperation *finished) {
        failed = finished->hasError();
        error = finished->errorString();
        result = finished->config();
        loop.quit();
    });
    loop.exec();
    if (failed || !result) {
        // Validation/GetConfig failures must not authorize a greeter restart.
        // KWin's error text is translated and is not a stable error category.
        if (setting)
            print({ { "schema", 1 }, { "event", "output-configuration-failed" }, { "stage", "kscreen-set-config" },
                { "error", error } });
        fail(error.isEmpty() ? QStringLiteral("display operation returned no configuration") : error);
    }
    return result;
}
static KScreen::ConfigPtr config()
{
    return wait(new KScreen::GetConfigOperation);
}
static QJsonObject outputs(const KScreen::ConfigPtr &config)
{
    QJsonArray rows;
    const auto configOutputs = config->outputs();
    for (const auto &output : configOutputs) {
        if (!output->isConnected()) continue;
        QJsonArray modes;
        const auto outputModes = output->modes();
        for (const auto &mode : outputModes) {
            modes.append(QJsonObject { { "id", mode->id() }, { "width", mode->size().width() },
                { "height", mode->size().height() }, { "refresh_mhz", qRound(mode->refreshRate() * 1000) },
                { "preferred", output->preferredModes().contains(mode->id()) } });
        }
        rows.append(QJsonObject { { "name", output->name() }, { "enabled", output->isEnabled() },
            { "priority", int(output->priority()) }, { "scale", output->scale() }, { "x", output->pos().x() },
            { "y", output->pos().y() }, { "rotation", int(output->rotation()) }, { "vrr", int(output->vrrPolicy()) },
            { "current_mode_id", output->currentModeId() }, { "modes", modes } });
    }
    return { { "schema", 1 }, { "backend", "libkscreen-wayland-v1" }, { "outputs", rows } };
}
static void apply(const KScreen::ConfigPtr &config, const QByteArray &raw)
{
    if (raw.size() > 65536) fail("oversized output configuration");
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(raw, &error);
    if (error.error != QJsonParseError::NoError || !document.isArray()) fail("expected output configuration array");
    int enabled = 0;
    int lastPriority = 0;
    QSet<QString> connectors;
    const auto requestedOutputs = document.array();
    for (const auto &value : requestedOutputs) {
        const auto wanted = value.toObject();
        const QString name = wanted["name"].toString();
        if (name.isEmpty() || connectors.contains(name)) fail("duplicate or empty configured connector");
        if (!wanted["enabled"].isBool()) fail("missing boolean enabled state");
        connectors.insert(name);
        if (wanted["enabled"].toBool()) {
            const int priority = wanted["priority"].toInt(-1);
            if (priority < 0 || priority > 1000) fail("invalid output priority");
            lastPriority = qMax(lastPriority, priority);
        }
    }
    const auto configOutputs = config->outputs();
    for (const auto &value : requestedOutputs) {
        const auto wanted = value.toObject();
        KScreen::OutputPtr output;
        for (const auto &candidate : configOutputs) {
            if (candidate->name() == wanted["name"].toString() && candidate->isConnected()) output = candidate;
        }
        if (!output) fail("configured connector is not connected");
        const bool on = wanted["enabled"].toBool();
        output->setEnabled(on);
        if (!on) {
            output->setPriority(0);
            continue;
        }
        ++enabled;
        // KScreen mode IDs belong to one backend/configuration instance.
        // Resolve the physical mode again inside this very apply operation;
        // even a query immediately before this process can have different IDs.
        const QString wantedModeId = wanted["current_mode_id"].toString();
        if (wantedModeId.isEmpty()) fail("missing configured mode id");
        QJsonObject physicalMode;
        const auto requestedModes = wanted["modes"].toArray();
        for (const auto &row : requestedModes) {
            const auto mode = row.toObject();
            if (mode["id"].toString() == wantedModeId) {
                if (!physicalMode.isEmpty()) fail("ambiguous configured mode");
                physicalMode = mode;
            }
        }
        if (physicalMode["width"].toInt() <= 0 || physicalMode["height"].toInt() <= 0
            || physicalMode["refresh_mhz"].toInt() <= 0)
            fail("invalid configured physical mode");
        QString modeId;
        const auto outputModes = output->modes();
        for (const auto &mode : outputModes) {
            if (mode->size() == QSize(physicalMode["width"].toInt(), physicalMode["height"].toInt())
                && qRound(mode->refreshRate() * 1000) == physicalMode["refresh_mhz"].toInt()) {
                modeId = mode->id();
                break;
            }
        }
        if (modeId.isEmpty()) fail("configured physical mode is not advertised");
        const double scale = wanted["scale"].toDouble();
        const int rotation = wanted["rotation"].toInt();
        const int vrr = wanted["vrr"].toInt(-1);
        if (!(scale >= .5 && scale <= 4) || rotation < 1 || rotation > 128 || (rotation & (rotation - 1)) || vrr < 0
            || vrr > 2)
            fail("invalid display condition");
        output->setCurrentModeId(modeId);
        output->setScale(scale);
        output->setPos(QPoint(wanted["x"].toInt(), wanted["y"].toInt()));
        output->setRotation(KScreen::Output::Rotation(rotation));
        // A greeter can report enabled outputs with priority 0 (no known
        // ordering). KScreen treats setting 0 as disabled; retain these heads
        // after the explicitly ordered ones instead of switching them off.
        const int priority = wanted["priority"].toInt();
        output->setPriority(priority > 0 ? priority : ++lastPriority);
        output->setVrrPolicy(KScreen::Output::VrrPolicy(vrr));
    }
    if (!enabled) fail("refusing to disable every output");
    wait(new KScreen::SetConfigOperation(config), true);
}
static QImage kwinFrame(const QString &name, quint64 begin, quint64 &end)
{
    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) < 0) fail("cannot allocate capture pipe");
    auto message = QDBusMessage::createMethodCall(
        "org.kde.KWin.ScreenShot2", "/org/kde/KWin/ScreenShot2", "org.kde.KWin.ScreenShot2", "CaptureScreen");
    message << name
            << QVariantMap { { "native-resolution", true }, { "include-cursor", false },
                   { "hide-caller-windows", false } }
            << QVariant::fromValue(QDBusUnixFileDescriptor(pipefd[1]));
    QDBusReply<QVariantMap> reply = QDBusConnection::sessionBus().call(message, QDBus::Block, 10000);
    // Release the descriptor copy held by the D-Bus argument too, so a
    // short write from the service gives EOF instead of a timeout.
    message = QDBusMessage();
    close(pipefd[1]);
    if (!reply.isValid()) {
        close(pipefd[0]);
        fail(reply.error().message());
    }
    const auto metadata = reply.value();
    const quint64 width = metadata["width"].toUInt(), height = metadata["height"].toUInt();
    const quint64 stride = metadata["stride"].toUInt(), size = stride * height;
    bool formatOk = false;
    const uint fmt = metadata["format"].toUInt(&formatOk);
    const quint64 minimumStride = width * (fmt == uint(QImage::Format_RGB888) ? 3 : 4);
    if (metadata["type"].toString() != "raw" || !width || !height || width > 8192 || height > 8192
        || width * height > 16777216 || stride < minimumStride || stride > width * 16 || size > 268435456) {
        close(pipefd[0]);
        fail("invalid capture geometry");
    }
    if (!formatOk || fmt <= uint(QImage::Format_Invalid) || fmt >= uint(QImage::NImageFormats)) {
        close(pipefd[0]);
        fail("unsupported capture format");
    }
    QByteArray rawPixels(qsizetype(size), Qt::Uninitialized);
    quint64 received = 0;
    while (received < size) {
        const quint64 elapsed = monotonicNs() - begin;
        if (elapsed > 12000000000ull) {
            close(pipefd[0]);
            fail("capture writer deadline");
        }
        const int remainingMs = int((12000000000ull - elapsed) / 1000000ull) + 1;
        struct pollfd descriptor = { .fd = pipefd[0], .events = POLLIN, .revents = 0 };
        const int ready = poll(&descriptor, 1, qMin(remainingMs, 1000));
        if (ready < 0) {
            if (errno == EINTR) continue;
            close(pipefd[0]);
            fail("capture pipe poll failed");
        }
        if (ready == 0) continue;
        const ssize_t chunk = read(pipefd[0], rawPixels.data() + received, size - received);
        if (chunk < 0) {
            if (errno == EINTR) continue;
            close(pipefd[0]);
            fail("capture pipe read failed");
        }
        if (chunk == 0) {
            close(pipefd[0]);
            fail("capture writer closed early");
        }
        received += quint64(chunk);
    }
    close(pipefd[0]);
    end = monotonicNs();
    QImage image(reinterpret_cast<const uchar *>(rawPixels.constData()), int(width), int(height), qsizetype(stride),
        QImage::Format(fmt));
    if (image.isNull()) fail("unsupported capture format");
    return rgbImage(image);
}

static QImage velaFrame(bench_capture *source, quint64 &end)
{
    uint32_t width, height;
    if (!bench_capture_next(source, &width, &height)) fail("ext-image-copy capture failed");
    end = monotonicNs();
    if (width > 8192 || height > 8192 || quint64(width) * height > 16777216) fail("invalid image dimensions");
    QImage image(int(width), int(height), QImage::Format_RGB888);
    if (image.isNull() || !bench_capture_rgb(source, image.bits(), image.bytesPerLine(), image.sizeInBytes()))
        fail("cannot copy ext-image-copy pixels");
    return image;
}

static constexpr int actionSamples = 12;
static constexpr auto kwinBackend = "kwin-screenshot2-v1";
static constexpr auto velaBackend = "ext-image-copy-capture-v1";

static void capture(const QString &name, int count, bool raw, const char *backend)
{
    std::array<QImage, actionSamples> frames;
    bench_capture *source = nullptr;
    const auto connector = name.toLatin1();
    if (!std::strcmp(backend, velaBackend)) {
        source = bench_capture_open(connector.constData());
        if (!source) fail("cannot bind the requested ext-image-copy output");
    } else if (std::strcmp(backend, kwinBackend))
        fail("unknown capture backend");
    for (int i = 0; i < count; ++i) {
        const quint64 begin = monotonicNs();
        quint64 end;
        const QImage image = source ? velaFrame(source, end) : kwinFrame(name, begin, end);
        if (raw) {
            if (i && image.size() != frames[0].size()) fail("capture geometry changed during action");
            frames[i] = image;
        }
        auto record = imageRecord(image, !raw);
        record.insert("event", "capture");
        record.insert("backend", QString::fromLatin1(backend));
        record.insert("index", i);
        record.insert("begin_monotonic_ns", QString::number(begin));
        record.insert("end_monotonic_ns", QString::number(end));
        print(record);
        if (std::ferror(stdout)) fail("cannot deliver capture metadata");
        if (i + 1 < count) QThread::msleep(100);
    }
    bench_capture_close(source);
    if (!raw) return;
    // The controller needs the second frame's geometry to begin the action.
    // Only the JSON records are flushed during observation. The trailer is
    // exactly 12 RGB frames in index order, without QImage row padding.
    for (const auto &frame : frames) {
        const size_t row = size_t(frame.width()) * 3;
        if (row == size_t(frame.bytesPerLine())) {
            const size_t size = row * frame.height();
            if (std::fwrite(frame.constBits(), 1, size, stdout) != size) fail("short raw capture write");
            continue;
        }
        for (int y = 0; y < frame.height(); ++y) {
            if (std::fwrite(frame.constScanLine(y), 1, row, stdout) != row) fail("short raw capture write");
        }
    }
    if (std::fflush(stdout) != 0) fail("cannot flush capture data");
}
enum class VelaReply { NotSent, Missing, Received };

static VelaReply velaCommand(const QByteArray &command, QByteArray *out, QString *error, pid_t *owner = nullptr)
{
    auto setError = [&](const char *message, VelaReply result = VelaReply::NotSent) {
        if (error) *error = QString::fromLatin1(message);
        return result;
    };
    const QByteArray runtime = qgetenv("XDG_RUNTIME_DIR"), display = qgetenv("WAYLAND_DISPLAY");
    if (runtime.isEmpty() || display.isEmpty() || display.contains('/') || display.contains(".."))
        return setError("invalid Vela command endpoint");
    QByteArray path = runtime + "/vela-" + display + ".sock";
    sockaddr_un address {};
    address.sun_family = AF_UNIX;
    if (size_t(path.size()) >= sizeof(address.sun_path)) return setError("Vela command endpoint too long");
    std::memcpy(address.sun_path, path.constData(), path.size() + 1);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return setError("Vela command socket creation failed");
    timeval timeout { 3, 0 };
    ucred peer {};
    socklen_t length = sizeof peer;
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout)
        || setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout)
        || connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof address)) {
        close(fd);
        return setError("Vela command socket connection failed");
    }
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) || length != sizeof peer || peer.uid != getuid()) {
        close(fd);
        return setError("Vela command socket is not owned by this UID");
    }
    if (owner) {
        if (peer.pid <= 0 || (*owner && *owner != peer.pid)) {
            close(fd);
            return setError("Vela command socket owner changed");
        }
        *owner = peer.pid;
    }
    qsizetype written = 0;
    while (written < command.size()) {
        ssize_t n = write(fd, command.constData() + written, size_t(command.size() - written));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            close(fd);
            return setError("Vela command write failed");
        }
        written += n;
    }
    while (!out->endsWith('\n')) {
        char buffer[4096];
        ssize_t n = read(fd, buffer, sizeof buffer);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0 || out->size() + n > 262144) {
            close(fd);
            return setError("Vela command reply unavailable", VelaReply::Missing);
        }
        out->append(buffer, n);
    }
    close(fd);
    return VelaReply::Received;
}
static bool caffeineState(const QJsonObject &state, bool held)
{
    return state["caffeine"].isBool() && state["caffeine"].toBool() == held
        && state["caffeineSecs"].toInt(-2) == (held ? -1 : 0) && state["caffeineDurationSecs"].toInt(-1) == 0;
}
static bool awaitRelease(const QJsonObject &receipt)
{
    print(receipt);
    if (std::ferror(stdout)) return false;
    // The supervising unit owns the deadline. Sleep in read without a timer,
    // and unwind on EOF or a malformed request as well as a normal release.
    constexpr char request[] = "release\n";
    char buffer[sizeof request];
    size_t used = 0;
    while (used < sizeof request - 1) {
        const ssize_t count = read(STDIN_FILENO, buffer + used, sizeof buffer - used);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        used += size_t(count);
        if (used >= sizeof request || std::memcmp(buffer, request, used)) return false;
    }
    return true;
}
static bool inhibitVela(const QJsonObject &receipt)
{
    pid_t owner = 0;
    auto request = [&](const QByteArray &command) {
        QByteArray reply;
        QString error;
        const auto status = velaCommand(command, &reply, &error, &owner);
        if (status == VelaReply::NotSent) fail(error);
        // A missing caffeine-set reply can follow an applied command.
        // Recheck the same owner before unwinding, ignoring partial replies.
        if (status == VelaReply::Missing) return QJsonObject {};
        return QJsonDocument::fromJson(reply).object();
    };
    auto verify = [&](bool held) { return caffeineState(request("accessibility\n"), held); };
    auto set = [&](bool enable) {
        const auto reply = request(enable ? "caffeine-set on\n" : "caffeine-set off\n");
        return reply["ok"].toBool() && caffeineState(reply["state"].toObject(), enable);
    };
    if (!verify(false)) fail("Vela idle inhibition is already active or unavailable");
    const bool acquired = set(true);
    const bool requested = acquired && awaitRelease(receipt);
    // Do not disable an unrelated timed inhibitor or touch a new compositor.
    if (!verify(true)) fail("Vela indefinite idle inhibition is not confirmed");
    const bool acknowledged = set(false);
    if (!verify(false) || !acknowledged) fail("Vela idle inhibition release failed");
    if (!acquired) fail("Vela did not acknowledge idle inhibition");
    return requested;
}
static bool inhibitPlasma(const QJsonObject &receipt)
{
    const auto bus = QDBusConnection::sessionBus();
    const auto service = QStringLiteral("org.freedesktop.ScreenSaver");
    const auto path = QStringLiteral("/org/freedesktop/ScreenSaver");
    auto *interface = bus.interface();
    if (!interface) fail("no user bus for Plasma idle inhibition");
    const QString owner = interface->serviceOwner(service).value();
    if (!owner.startsWith(':')) fail("no Plasma screen saver bus owner");
    const auto uid = interface->serviceUid(owner);
    if (!uid.isValid() || uid.value() != getuid()) fail("Plasma screen saver belongs to another UID");
    // Address the unique owner directly so a replacement service can never
    // receive a cookie from this session.
    auto acquire = QDBusMessage::createMethodCall(owner, path, service, "Inhibit");
    acquire << QStringLiteral("Vela benchmark") << QStringLiteral("Measuring the active desktop");
    const auto held = bus.call(acquire, QDBus::Block, 3000);
    // Blocking calls are addressed to the unique owner above. Qt may omit
    // sender/signature metadata on the reply, so verify the decoded type.
    const auto arguments = held.arguments();
    if (held.type() != QDBusMessage::ReplyMessage || (!held.service().isEmpty() && held.service() != owner)
        || arguments.size() != 1 || arguments.first().metaType().id() != QMetaType::UInt || !arguments.first().toUInt())
        fail(QStringLiteral("invalid Plasma screen saver inhibition cookie (owner=%1 sender=%2 signature=%3 "
                            "arguments=%4 type=%5 error=%6)")
                 .arg(owner, held.service(), held.signature())
                 .arg(arguments.size())
                 .arg(arguments.isEmpty() ? 0 : arguments.first().metaType().id())
                 .arg(held.errorName()));
    const quint32 cookie = arguments.first().toUInt();
    const bool acquired = interface->serviceOwner(service).value() == owner;
    const bool requested = acquired && awaitRelease(receipt);
    const bool unchanged = interface->serviceOwner(service).value() == owner;
    auto release = QDBusMessage::createMethodCall(owner, path, service, "UnInhibit");
    release << cookie;
    const auto released = bus.call(release, QDBus::Block, 3000);
    if (!acquired || !unchanged || released.type() != QDBusMessage::ReplyMessage
        || (!released.service().isEmpty() && released.service() != owner) || !released.arguments().isEmpty()
        || interface->serviceOwner(service).value() != owner)
        fail("Plasma screen saver owner changed or idle inhibition release failed");
    return requested;
}
static void inhibitIdle(const QString &target)
{
    if (target != "vela" && target != "plasma") fail("unknown idle inhibition target");
    // A closed controller pipe must still allow the release operation.
    std::signal(SIGPIPE, SIG_IGN);
    QJsonObject receipt { { "target", target }, { "uid", qint64(getuid()) }, { "pid", qint64(getpid()) },
        { "backend", target == "vela" ? "vela-caffeine" : "freedesktop-screensaver" }, { "status", "held" } };
    const bool requested = target == "vela" ? inhibitVela(receipt) : inhibitPlasma(receipt);
    receipt["status"] = "released";
    print(receipt);
    if (!requested || std::ferror(stdout)) fail("idle inhibition ended without a complete release handshake");
}
static bool validPlasmaId(const QString &id)
{
    static const QRegularExpression pattern(QStringLiteral("\\A[0-9A-Za-z{}-]{1,64}\\z"));
    return pattern.match(id).hasMatch();
}
static bool tryWorkspaceState(const QString &target, const QString &owner, QJsonObject *out, QString *error)
{
    auto setError = [&](const char *message) {
        if (error) *error = QString::fromLatin1(message);
        return false;
    };
    QJsonArray names, ids;
    QString current;
    bool stableIds = true;
    if (target == "vela") {
        QByteArray reply;
        if (velaCommand("workspaces\n", &reply, error) != VelaReply::Received) return false;
        const auto value = QJsonDocument::fromJson(reply).object();
        names = value["names"].toArray();
        const int index = value["current"].toInt(-1);
        if (index < 0 || index >= names.size()) return setError("invalid Vela workspace state");
        stableIds = value.contains("ids");
        if (stableIds) {
            const QJsonArray stable = value["ids"].toArray();
            if (stable.size() != names.size()) return setError("invalid Vela workspace ids");
            for (const auto &id : stable) {
                if (id.toInteger(0) <= 0) return setError("invalid Vela workspace id");
                ids.append(QString::number(id.toInteger()));
            }
        } else {
            // Older Vela supports observing an existing pair of workspaces.
            // These indices describe the layout only and never authorize a mutation.
            for (int i = 0; i < names.size(); ++i) ids.append(QString::number(i));
        }
        current = ids[index].toString();
    } else if (target == "plasma") {
        auto message = QDBusMessage::createMethodCall(
            owner, "/VirtualDesktopManager", "org.freedesktop.DBus.Properties", "GetAll");
        message << QString("org.kde.KWin.VirtualDesktopManager");
        const auto reply = QDBusConnection::sessionBus().call(message, QDBus::Block, 3000);
        const auto arguments = reply.arguments();
        if (reply.type() == QDBusMessage::ErrorMessage || arguments.size() != 1)
            return setError("KWin workspace properties unavailable");
        const QVariantMap map = qdbus_cast<QVariantMap>(arguments[0]);
        current = map.value("current").toString();
        const QDBusArgument desks = qvariant_cast<QDBusArgument>(map.value("desktops"));
        desks.beginArray();
        while (!desks.atEnd()) {
            uint position; // a(uss)
            QString id, name;
            desks.beginStructure();
            desks >> position >> id >> name;
            desks.endStructure();
            ids.append(id);
            names.append(name);
        }
        desks.endArray();
        if (names.size() != map.value("count").toInt()) return setError("KWin workspace count differs");
    } else
        return setError("unknown workspace adapter");
    int index = -1;
    QSet<QString> seen;
    for (int i = 0; i < ids.size(); ++i) {
        const QString id = ids[i].toString();
        if (id.isEmpty() || seen.contains(id) || !names[i].isString()) return setError("invalid workspace identity");
        seen.insert(id);
        if (id == current) index = i;
    }
    if (names.isEmpty() || names.size() > 32 || index < 0) return setError("invalid workspace topology");
    *out = { { "schema", 1 }, { "event", "workspace-state" }, { "target", target }, { "uid", qint64(getuid()) },
        { "count", names.size() }, { "current_index", index }, { "ids", ids }, { "names", names },
        { "stable_ids", stableIds } };
    return true;
}
static const char fixtureName[] = "Vela benchmark fixture";

// A replacement under the same name or at the same index is never ours.
// The unique KWin owner stays fixed for the duration of a command.
static bool removeWorkspace(
    const QString &owner, const QString &id, QJsonObject *result, const QJsonObject *expected = nullptr)
{
    quint64 deadline = monotonicNs() + 2000000000ull;
    QString error;
    bool requested = false;
    do {
        if (tryWorkspaceState("plasma", owner, result, &error)) {
            if (!result->value("ids").toArray().contains(id)) return true;
            if (!requested) {
                if (expected && *expected != *result) return false;
                auto request = QDBusMessage::createMethodCall(
                    owner, "/VirtualDesktopManager", "org.kde.KWin.VirtualDesktopManager", "removeDesktop");
                request << id;
                requested = true;
                QDBusConnection::sessionBus().call(request, QDBus::Block, 3000);
                // Even a lost reply can follow an applied command. Check the ID again.
                deadline = monotonicNs() + 2000000000ull;
            }
        }
        QThread::msleep(50);
    } while (monotonicNs() < deadline);
    return false;
}

static void workspace(const QString &target, const QString &operation, const QString &ownedId)
{
    // Vela's motion fixture must already have two desktops in its isolated profile.
    if (target == "vela" && operation != "state") fail("Vela workspace access is read-only");
    QString owner;
    if (target == "plasma") {
        const auto bus = QDBusConnection::sessionBus();
        auto *interface = bus.interface();
        if (!interface) fail("no user bus for Plasma workspaces");
        owner = interface->serviceOwner("org.kde.KWin").value();
        if (!owner.startsWith(':')) fail("no KWin owner for Plasma workspaces");
        const auto uid = interface->serviceUid(owner);
        if (!uid.isValid() || uid.value() != getuid()) fail("KWin belongs to another UID");
    }
    QJsonObject initial;
    QString error;
    if (!tryWorkspaceState(target, owner, &initial, &error)) fail(error);
    const int count = initial["count"].toInt();
    const QString firstId = initial["ids"].toArray().first().toString();
    const QString firstName = initial["names"].toArray().first().toString();
    QJsonObject settled = initial;
    QString createdId;
    const auto failCreated = [&](const QString &why) {
        QJsonObject restored;
        if (!createdId.isEmpty() && !removeWorkspace(owner, createdId, &restored))
            fail(why + "; workspace rollback not confirmed");
        fail(why);
    };
    if (operation == "create" && count == 1) {
        auto request = QDBusMessage::createMethodCall(
            owner, "/VirtualDesktopManager", "org.kde.KWin.VirtualDesktopManager", "createDesktop");
        request << quint32(1) << QString(fixtureName);
        if (QDBusConnection::sessionBus().call(request, QDBus::Block, 3000).type() != QDBusMessage::ReplyMessage)
            fail("workspace fixture creation failed");

        // Require an observed addition to the original layout. A second read
        // confirms its identity and active desktop before handing it off.
        const quint64 deadline = monotonicNs() + 3000000000ull;
        bool confirmed = false;
        do {
            if (tryWorkspaceState(target, owner, &settled, &error) && settled["count"].toInt() == 2
                && settled["ids"].toArray().first().toString() == firstId
                && settled["names"].toArray()[1].toString() == fixtureName) {
                const QString added = settled["ids"].toArray()[1].toString();
                if (createdId.isEmpty()) {
                    createdId = added;
                } else if (createdId == added && settled["current_index"].toInt() == 0
                    && settled["names"].toArray().first().toString() == firstName) {
                    confirmed = true;
                    break;
                }
            }
            QThread::msleep(50);
        } while (monotonicNs() < deadline);
        if (createdId.isEmpty()) fail("workspace creation was not acknowledged");
        if (!validPlasmaId(createdId)) failCreated(QStringLiteral("invalid KWin workspace id"));
        if (!confirmed) failCreated(QStringLiteral("workspace fixture state did not settle"));
        // A no-op create on an existing pair never grants ownership.
        settled["created_id"] = createdId;
    } else if (operation == "remove") {
        if (count != 2 || initial["ids"].toArray()[1].toString() != ownedId
            || initial["names"].toArray()[1].toString() != fixtureName || initial["current_index"].toInt() != 0)
            fail("refusing to remove a workspace not created by the fixture");
        if (!removeWorkspace(owner, ownedId, &settled, &initial) || settled["count"].toInt() != 1
            || settled["ids"].toArray().first().toString() != firstId
            || settled["names"].toArray().first().toString() != firstName)
            fail("workspace fixture removal not confirmed");
    }
    settled["begin_monotonic_ns"] = QString::number(monotonicNs());
    print(settled);
    if (std::ferror(stdout)) failCreated(QStringLiteral("workspace acknowledgement failed"));
}
int main(int argc, char **argv)
{
    if (argc == 2 && !std::strcmp(argv[1], "--help")) {
        std::puts(
            "Usage: vela-bench-desktop --resolve-wayland | --outputs | --apply JSON | --capture CONNECTOR "
            "[COUNT] | --capture-raw CONNECTOR BACKEND | --analyze PNG | "
            "--workspace vela state | --workspace plasma state|create|remove ID | "
            "--idle-inhibit vela|plasma\n"
            "Unprivileged adapter. JSONL output. --capture-raw appends 12 packed RGB888 frames. No backend fallback.");
        return 0;
    }
    if (getuid() == 0 || geteuid() == 0) fail("desktop operations must run unprivileged");
    if (argc >= 2 && !std::strcmp(argv[1], "--idle-inhibit")) {
        if (argc != 3 || getuid() != geteuid()) fail("expected --idle-inhibit vela|plasma as the login user");
        const auto target = QString::fromLocal8Bit(argv[2]);
        QCoreApplication application(argc, argv);
        inhibitIdle(target);
        return 0;
    }
    signal(SIGALRM, [](int) { _exit(124); });
    alarm(60);
    if (argc >= 2 && !std::strcmp(argv[1], "--workspace")) {
        if (argc < 4) fail("expected --workspace TARGET state|create|remove ID");
        const QString target = QString::fromLocal8Bit(argv[2]);
        const QString operation = QString::fromLocal8Bit(argv[3]);
        const QString id = argc == 5 ? QString::fromLocal8Bit(argv[4]) : QString();
        if (operation == "remove") {
            if (!validPlasmaId(id)) fail("refusing to remove a workspace without a valid id");
        } else if (argc != 4 || (operation != "state" && operation != "create"))
            fail("expected --workspace TARGET state|create|remove ID");
        std::signal(SIGPIPE, SIG_IGN);
        QCoreApplication application(argc, argv);
        workspace(target, operation, id);
        return 0;
    }
    if (argc == 2 && !std::strcmp(argv[1], "--resolve-wayland")) {
        QCoreApplication application(argc, argv);
        resolveWaylandSocket();
        return 0;
    }
    if (argc == 3 && !std::strcmp(argv[1], "--analyze")) {
        QCoreApplication application(argc, argv);
        QFile input(QString::fromLocal8Bit(argv[2]));
        struct stat info;
        if (!input.open(QIODevice::ReadOnly) || fstat(input.handle(), &info) || !S_ISREG(info.st_mode)
            || info.st_size <= 0 || info.st_size > 67108864)
            fail("invalid capture file");
        const QByteArray header = input.peek(24);
        if (header.size() != 24 || header.left(8) != QByteArray::fromHex("89504e470d0a1a0a")
            || header.mid(8, 8) != QByteArray("\x00\x00\x00\x0dIHDR", 8))
            fail("expected PNG");
        auto number = [&](int offset) {
            quint32 result = 0;
            for (int i = 0; i < 4; ++i) result = (result << 8) | quint8(header[offset + i]);
            return result;
        };
        if (!number(16) || !number(20) || number(16) > 8192 || number(20) > 8192
            || quint64(number(16)) * number(20) > 16777216)
            fail("oversized PNG");
        print(imageRecord(rgbImage(QImage::fromData(input.read(info.st_size), "PNG")), true));
        return 0;
    }
    if (argc >= 2 && !std::strcmp(argv[1], "--capture-raw")) {
        if (argc != 4) fail("expected --capture-raw CONNECTOR BACKEND");
        const auto name = QString::fromLocal8Bit(argv[2]);
        if (!QRegularExpression(QStringLiteral("\\A[A-Za-z][A-Za-z0-9_-]{0,63}\\z")).match(name).hasMatch())
            fail("invalid output connector");
        const QByteArray backend(argv[3]);
        QCoreApplication application(argc, argv);
        capture(name, actionSamples, true, backend.constData());
        return 0;
    }
    QGuiApplication application(argc, argv);
    if (argc == 2 && !std::strcmp(argv[1], "--outputs"))
        print(outputs(config()));
    else if (argc == 3 && !std::strcmp(argv[1], "--apply")) {
        apply(config(), argv[2]);
        print(outputs(config()));
    } else if ((argc == 3 || argc == 4) && !std::strcmp(argv[1], "--capture")) {
        bool valid = true;
        int count = argc == 4 ? QString::fromLocal8Bit(argv[3]).toInt(&valid) : 1;
        if (!valid || count < 1 || count > actionSamples) fail("capture count outside 1..12");
        capture(QString::fromLocal8Bit(argv[2]), count, false, kwinBackend);
    } else
        fail("unsupported operation; see --help");
}
