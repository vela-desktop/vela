// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QFileInfo>
#include <QLocalSocket>
#include <QStandardPaths>
#include <QStringList>
#include <QVariantMap>

namespace vela::files {

// The shell forwards file operations to vela-files. A dedicated Explorer
// window owns the FileOps worker, conflict prompts, progress and cancellation.
// Neither clipboard paste nor desktop drops may launch cp/mv behind its back.
enum class TransferAction : int { Automatic = 0, Copy = 1, Move = 2, Compress };

struct TransferRequest {
    TransferAction action = TransferAction::Automatic;
    QString directory;
    QStringList sources;
    QString format;
    QStringList sourceKeys;
    QString directoryId;
};

// Positional paths follow "--" so filenames beginning with '-' remain safe.
// Keep encoding and decoding here, shared by the shell and Explorer.
inline bool archiveFormat(const QString& format)
{
    return format == QLatin1String("zip") || format == QLatin1String("tar") || format == QLatin1String("7z");
}

inline QStringList transferArguments(TransferAction action, const QString& directory, const QStringList& sources,
    const QString& format = {}, const QStringList& keys = {}, const QString& directoryId = {})
{
    if (action == TransferAction::Compress) {
        if (!archiveFormat(format) || keys.size() != sources.size() || keys.contains(QString())) {
            return {};
        }
        QStringList args { QStringLiteral("--vela-transfer"), format, directory, QStringLiteral("--") };
        for (qsizetype i = 0; i < sources.size(); ++i) {
            args << sources.at(i) << keys.at(i);
        }
        return args;
    }
    const QString mode = action == TransferAction::Copy ? QStringLiteral("copy")
        : action == TransferAction::Move ? QStringLiteral("move") : QStringLiteral("auto");
    QStringList arguments { QStringLiteral("--vela-transfer"), mode, directory };
    if (!directoryId.isEmpty()) {
        arguments.append(QStringLiteral("--folder=") + directoryId);
    }
    arguments.append(QStringLiteral("--"));
    arguments.append(sources);
    return arguments;
}

inline bool parseTransferArguments(const QStringList& args, TransferRequest* out)
{
    if (!out || args.size() < 5 || args.at(0) != QLatin1String("--vela-transfer") || args.at(2).isEmpty()) {
        return false;
    }
    const auto name = QStringLiteral("--folder=");
    const bool keyed = args.at(3).startsWith(name);
    const auto id = keyed ? args.at(3).mid(name.size()) : QString();
    const int first = keyed ? 5 : 4;
    if ((keyed && id.isEmpty()) || args.size() <= first || args.at(first - 1) != QLatin1String("--")
        || args.mid(first).contains(QString())) {
        return false;
    }
    if (archiveFormat(args.at(1))) {
        if (keyed || args.size() % 2 != 0) {
            return false;
        }
        TransferRequest archive { TransferAction::Compress, args.at(2), {}, args.at(1), {}, {} };
        for (qsizetype i = 4; i < args.size(); i += 2) {
            const QFileInfo item(args.at(i));
            if (!item.isAbsolute() || item.absolutePath() != archive.directory || item.fileName().isEmpty()) {
                return false;
            }
            archive.sources.append(args.at(i));
            archive.sourceKeys.append(args.at(i + 1));
        }
        *out = archive;
        return true;
    }
    TransferAction action;
    if (args.at(1) == QLatin1String("copy")) {
        action = TransferAction::Copy;
    } else if (args.at(1) == QLatin1String("move")) {
        action = TransferAction::Move;
    } else if (args.at(1) == QLatin1String("auto")) {
        action = TransferAction::Automatic;
    } else {
        return false;
    }
    *out = { action, args.at(2), args.mid(first), {}, {}, id };
    return true;
}

// Explorer acknowledges startup only after the QML transfer window exists.
// Without this acknowledgement, a successful startDetached() would hide a
// failed dynamic loader or an early process crash from the desktop.
inline void acknowledgeTransferStartup()
{
    const QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    const QString display = qEnvironmentVariable("WAYLAND_DISPLAY", QStringLiteral("wayland-0"));
    QLocalSocket socket;
    socket.connectToServer(runtime + QStringLiteral("/vela-shell-") + display + QStringLiteral(".sock"));
    if (socket.waitForConnected(300)) {
        socket.write("desktop-transfer-ready " + QByteArray::number(QCoreApplication::applicationPid()) + '\n');
        socket.waitForBytesWritten(300);
    }
}

// Both the shell (spawn failed) and Explorer (invalid startup request) use a
// visible desktop notification, rather than relying on journal-only errors.
inline void notifyTransferStartupFailure(const QString& detail)
{
    QDBusMessage message = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.Notifications"),
        QStringLiteral("/org/freedesktop/Notifications"),
        QStringLiteral("org.freedesktop.Notifications"),
        QStringLiteral("Notify"));
    message << QStringLiteral("Vela Files") << uint(0) << QStringLiteral("dialog-error")
            << QCoreApplication::translate("Files", "File transfer did not start")
            << detail << QStringList {} << QVariantMap {} << 10000;
    QDBusConnection::sessionBus().asyncCall(message);
}

} // namespace vela::files
