// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "bus.h"
#include "archive.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/magic.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

namespace vela::secrets {
using namespace Qt::StringLiterals;

namespace {

constexpr qint64 maxFile = 32 * 1024 * 1024;
constexpr auto collectionInterface = "org.freedesktop.Secret.Collection";
constexpr auto itemInterface = "org.freedesktop.Secret.Item";
constexpr auto servicePath = "/org/freedesktop/secrets";
constexpr auto serviceInterface = "org.freedesktop.Secret.Service";

struct Archive {
    QString name;
    bool wallet = false;
    QString id;
};

int openDirectory(bool wallet)
{
    const auto path = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
        + (wallet ? u"/kwalletd"_s : u"/keyrings"_s);
    return open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
}

// Fingerprint file identities, not contents. Enumeration never opens a
// credential file. Reject links, devices and changes since the user selected it.
bool inspect(Archive& archive, const QString& target = {}, QJsonObject* sidecar = nullptr)
{
    const int dir = openDirectory(archive.wallet);
    if (dir < 0) return false;
    const auto closeDir = qScopeGuard([dir] { close(dir); });
    QByteArray identity;
    QDataStream out(&identity, QIODevice::WriteOnly);
    out << archive.wallet << archive.name;
    const auto suffixes =
        archive.wallet ? QStringList { u".kwl"_s, u".salt"_s, u"_attributes.json"_s } : QStringList { u".keyring"_s };
    for (const auto& suffix : suffixes) {
        const auto file = QFile::encodeName(archive.name + suffix);
        struct stat st { };
        if (fstatat(dir, file.constData(), &st, AT_SYMLINK_NOFOLLOW)) {
            if (errno == ENOENT && suffix != suffixes.first()) continue;
            return false;
        }
        if (!S_ISREG(st.st_mode) || st.st_uid != geteuid() || st.st_size <= 0 || st.st_size > maxFile) return false;
        out << suffix << quint64(st.st_dev) << quint64(st.st_ino) << quint64(st.st_size) << qint64(st.st_ctim.tv_sec)
            << qint64(st.st_ctim.tv_nsec);
        if (target.isEmpty()) continue;
        const int fd = openat(dir, file.constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) return false;
        const auto closeFile = qScopeGuard([fd] { close(fd); });
        struct stat opened { };
        if (fstat(fd, &opened) || opened.st_dev != st.st_dev || opened.st_ino != st.st_ino
            || opened.st_size != st.st_size || !S_ISREG(opened.st_mode))
            return false;
        QFile source;
        if (!source.open(fd, QIODevice::ReadOnly)) return false;
        if (suffix == u"_attributes.json") {
            const auto json = QJsonDocument::fromJson(source.read(st.st_size));
            if (!json.isObject() || !sidecar) return false;
            *sidecar = json.object();
        } else {
            QFile copy(target + suffix);
            if (!copy.open(QIODevice::NewOnly | QIODevice::WriteOnly)) return false;
            QByteArray buffer(65536, Qt::Uninitialized);
            const auto wipe = qScopeGuard([&] { explicit_bzero(buffer.data(), buffer.size()); });
            for (qint64 left = st.st_size; left > 0;) {
                const auto n = source.read(buffer.data(), qMin<qint64>(left, buffer.size()));
                if (n <= 0 || copy.write(buffer.constData(), n) != n) return false;
                left -= n;
            }
            if (!copy.flush()) return false;
        }
        if (fstat(fd, &opened) || opened.st_ctim.tv_sec != st.st_ctim.tv_sec
            || opened.st_ctim.tv_nsec != st.st_ctim.tv_nsec)
            return false;
    }
    const auto id = QString::fromLatin1(QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex());
    if (!archive.id.isEmpty() && archive.id != id) return false;
    archive.id = id;
    return true;
}

QList<Archive> archives()
{
    QList<Archive> result;
    for (const bool wallet : { true, false }) {
        const int dir = openDirectory(wallet);
        if (dir < 0) continue;
        const auto closeDir = qScopeGuard([dir] { close(dir); });
        const auto suffix = wallet ? u".kwl"_s : u".keyring"_s;
        const QDir folder(u"/proc/self/fd/%1"_s.arg(dir));
        const auto names = folder.entryList({ u'*' + suffix }, QDir::Files | QDir::NoSymLinks);
        for (const auto& name : names) {
            Archive archive { name.chopped(suffix.size()), wallet, {} };
            if (!archive.name.isEmpty() && inspect(archive)) result.append(archive);
        }
    }
    return result;
}

void configureChild(QProcess& child, const QProcessEnvironment& environment)
{
    child.setProcessEnvironment(environment);
    child.setStandardOutputFile(QProcess::nullDevice());
    child.setStandardErrorFile(QProcess::nullDevice());
    const auto parent = getpid();
    child.setChildProcessModifier([parent] {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || getppid() != parent) _exit(1);
    });
}

void stopChild(QProcess& child)
{
    if (child.state() == QProcess::NotRunning) return;
    child.terminate();
    if (!child.waitForFinished(500)) {
        child.kill();
        child.waitForFinished(500);
    }
}

bool readMetadata(GDBusConnection* bus, const char* name, const char* path, GCancellable* cancel, ImportMetadata& meta)
{
    g_autoptr(GVariant) label = property(bus, name, path, itemInterface, "Label", G_VARIANT_TYPE_STRING, cancel);
    g_autoptr(GVariant) attrs = property(bus, name, path, itemInterface, "Attributes", G_VARIANT_TYPE("a{ss}"), cancel);
    if (!label || !attrs) return false;
    meta.label = QString::fromUtf8(g_variant_get_string(label, nullptr));
    GVariantIter iter;
    g_variant_iter_init(&iter, attrs);
    const char* key = nullptr;
    const char* value = nullptr;
    while (g_variant_iter_next(&iter, "{&s&s}", &key, &value))
        meta.attributes.insert(QString::fromUtf8(key), QString::fromUtf8(value));
    meta.contentType = meta.attributes.take(u"xdg:content-type"_s);
    return true;
}

bool copyEntry(GDBusConnection* bus, const char* name, const char* path, const char* session, ImportMetadata meta,
    GCancellable* cancel, const CopyItem& copy, int& failed)
{
    g_autoptr(GVariant) result = call(bus, name, path, itemInterface, "GetSecret", g_variant_new("(o)", session),
        G_VARIANT_TYPE("((oayays))"), cancel);
    if (!result) return false;
    const char* returnedSession = nullptr;
    const char* mime = nullptr;
    g_autoptr(GVariant) params = nullptr;
    g_autoptr(GVariant) data = nullptr;
    g_variant_get(result, "((&o@ay@ay&s))", &returnedSession, &params, &data, &mime);
    if (std::strcmp(session, returnedSession) || g_variant_n_children(params)) return false;
    if (meta.contentType.isEmpty()) meta.contentType = QString::fromUtf8(mime);
    gsize size = 0;
    const auto* buffer = static_cast<const char*>(g_variant_get_fixed_array(data, &size, 1));
    if (size > maxFile) return false;
    const QByteArrayView bytes(buffer, qsizetype(size));
    if (!meta.decodeBase64) return copy(meta, bytes);
    auto decoded = QByteArray::fromBase64Encoding(
        QByteArray::fromRawData(bytes.data(), bytes.size()), QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded) {
        ++failed;
        return true;
    }
    const auto wipe = qScopeGuard([&] { explicit_bzero(decoded.decoded.data(), decoded.decoded.size()); });
    return copy(meta, decoded.decoded);
}

bool readItems(GDBusConnection* bus, const char* name, bool wallet, const QJsonObject& sidecar, GCancellable* cancel,
    const CopyItem& copy, int& skipped, int& failed)
{
    g_autoptr(GVariant) alias = call(bus, name, servicePath, serviceInterface, "ReadAlias",
        g_variant_new("(s)", "source"), G_VARIANT_TYPE("(o)"), cancel);
    if (!alias) return false;
    const char* path = nullptr;
    g_variant_get(alias, "(&o)", &path);
    g_autoptr(GVariant) locked =
        property(bus, name, path, collectionInterface, "Locked", G_VARIANT_TYPE_BOOLEAN, cancel);
    if (!locked || g_variant_get_boolean(locked)) return false;
    g_autoptr(GVariant) objects = property(bus, name, path, collectionInterface, "Items", G_VARIANT_TYPE("ao"), cancel);
    if (!objects) return false;
    // Keep the original path order for both passes. Only the metadata is
    // retained. Rejected items never need a GetSecret call.
    const auto cancelled = [cancel] { return g_cancellable_is_cancelled(cancel); };
    gsize count = 0;
    g_autofree const char** paths = g_variant_get_objv(objects, &count);
    QList<ImportEntry> entries(static_cast<qsizetype>(count));
    for (qsizetype i = 0; i < entries.size(); ++i) {
        if (cancelled() || !readMetadata(bus, name, paths[i], cancel, entries[i].metadata)) return false;
    }
    if (!prepareImport(entries, wallet ? &sidecar : nullptr, cancelled)) return false;

    // The import bus admits just this worker and its oo7 child. No real
    // session clients or activation directories participate in this transfer.
    g_autoptr(GVariant) opened = call(bus, name, servicePath, serviceInterface, "OpenSession",
        g_variant_new("(sv)", "plain", g_variant_new_string("")), G_VARIANT_TYPE("(vo)"), cancel);
    if (!opened) return false;
    const char* session = nullptr;
    g_variant_get_child(opened, 1, "&o", &session);
    for (qsizetype i = 0; i < entries.size(); ++i) {
        if (cancelled()) return false;
        const auto& entry = entries.at(i);
        if (entry.action == ImportAction::Skip) {
            ++skipped;
            continue;
        }
        if (entry.action == ImportAction::Fail) {
            ++failed;
            continue;
        }
        if (!copyEntry(bus, name, paths[i], session, entry.metadata, cancel, copy, failed)) return false;
    }
    return true;
}
} // namespace

QJsonArray listArchives()
{
    QJsonArray rows;
    const auto sources = archives();
    for (const auto& source : sources) {
        rows.append(QJsonObject { { u"id"_s, source.id }, { u"kind"_s, source.wallet ? u"kwallet"_s : u"gnome"_s },
            { u"name"_s, source.name } });
    }
    return rows;
}

ArchiveResult readArchive(
    const QString& id, QByteArrayView password, GCancellable* cancel, const CopyItem& copy, int& skipped, int& failed)
{
    auto sources = archives();
    auto it = std::find_if(sources.begin(), sources.end(), [&id](const auto& source) { return source.id == id; });
    if (it == sources.end() || (it->wallet && password.isEmpty()) || g_cancellable_is_cancelled(cancel))
        return ArchiveResult::Unavailable;

    const auto runtime = qEnvironmentVariable("VELA_IMPORT_RUNTIME", qEnvironmentVariable("XDG_RUNTIME_DIR"));
    struct statfs fs { };
    const auto location = QFile::encodeName(runtime);
    struct stat runtimeStat { };
    if (!QDir::isAbsolutePath(runtime) || lstat(location.constData(), &runtimeStat) || !S_ISDIR(runtimeStat.st_mode)
        || runtimeStat.st_uid != geteuid() || (runtimeStat.st_mode & 0077) || statfs(location.constData(), &fs)
        || fs.f_type != TMPFS_MAGIC)
        return ArchiveResult::Unavailable;
    QTemporaryDir temp(runtime + u"/vela-import-XXXXXX"_s);
    if (!temp.isValid()) return ArchiveResult::Unavailable;
    const auto dir = temp.filePath(it->wallet ? u"kwalletd"_s : u"keyrings"_s);
    if (!QDir().mkdir(dir)) return ArchiveResult::Unavailable;
    QJsonObject sidecar;
    const auto target = dir + u"/source"_s;
    if (!inspect(*it, target, &sidecar) || !inspect(*it)) return ArchiveResult::Unavailable;

    // oo7 migrates a copy in a fresh data home. It can only stamp and
    // rewrite the copy. Never put the archive password in argv or the environment.
    QFile config(temp.filePath(u"bus.conf"_s));
    if (!config.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return ArchiveResult::Unavailable;
    g_autofree char* escaped = g_dbus_address_escape_value(QFile::encodeName(temp.filePath(u"bus"_s)).constData());
    const auto address = u"unix:path="_s + QString::fromUtf8(escaped);
    const auto xml = "<busconfig><type>session</type><listen>" + address.toHtmlEscaped().toUtf8()
        + "</listen><auth>EXTERNAL</auth>"
          "<limit name=\"max_connections_per_user\">2</limit>"
          "<policy context=\"default\"><allow send_destination=\"*\"/><allow receive_sender=\"*\"/>"
          "<allow own=\"org.freedesktop.secrets\"/></policy></busconfig>";
    if (config.write(xml) != xml.size() || !config.flush()) return ArchiveResult::Unavailable;
    config.close();
    QProcessEnvironment env;
    for (const auto& key : { u"HOME"_s, u"XDG_DATA_HOME"_s, u"XDG_CONFIG_HOME"_s, u"XDG_RUNTIME_DIR"_s,
             u"XDG_CACHE_HOME"_s, u"XDG_STATE_HOME"_s })
        env.insert(key, temp.path());
    env.insert(u"DBUS_SYSTEM_BUS_ADDRESS"_s, u"unix:path=/nonexistent"_s);
    env.insert(u"OO7_PAM_SOCKET"_s, temp.filePath(u"pam"_s));
    env.insert(u"RUST_LOG"_s, u"off"_s);
    env.insert(u"LANG"_s, u"C.UTF-8"_s);
    QProcess broker;
    QProcess daemon;
    const auto stop = qScopeGuard([&] {
        stopChild(daemon);
        stopChild(broker);
    });
    configureChild(broker, env);
    broker.start(u"/usr/bin/dbus-daemon"_s, { u"--nofork"_s, u"--config-file="_s + config.fileName() });
    if (!broker.waitForStarted(2000)) return ArchiveResult::Unavailable;
    QElapsedTimer timeout;
    timeout.start();
    while (!QFile::exists(temp.filePath(u"bus"_s))) {
        if (broker.waitForFinished(10) || timeout.elapsed() > 2000 || g_cancellable_is_cancelled(cancel))
            return ArchiveResult::Unavailable;
    }
    g_autoptr(GDBusConnection) bus = g_dbus_connection_new_for_address_sync(address.toUtf8().constData(),
        GDBusConnectionFlags(
            G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
        nullptr, cancel, nullptr);
    if (!bus) return ArchiveResult::Unavailable;
    env.insert(u"DBUS_SESSION_BUS_ADDRESS"_s, address);
    configureChild(daemon, env);
    daemon.start(QStringLiteral(VELA_OO7_DAEMON), { u"--login"_s });
    if (!daemon.waitForStarted(2000)) return ArchiveResult::Unavailable;
    if (!password.isEmpty() && daemon.write(password.data(), password.size()) != password.size())
        return ArchiveResult::Unavailable;
    daemon.closeWriteChannel();
    QByteArray name;
    while ((name = owner(bus, cancel)).isEmpty()) {
        if (daemon.waitForFinished(25) || timeout.elapsed() > 30000 || g_cancellable_is_cancelled(cancel))
            return ArchiveResult::Unavailable;
    }
    if (!daemon.processId() || ownerPid(bus, name, cancel) != daemon.processId()) return ArchiveResult::Unavailable;
    const auto stamp = target + (it->wallet ? u".kwl.migrated"_s : u".keyring.migrated"_s);
    if (!QFile::exists(stamp) || !inspect(*it)) return ArchiveResult::Unavailable;
    return readItems(bus, name.constData(), it->wallet, sidecar, cancel, copy, skipped, failed)
        ? ArchiveResult::Complete
        : ArchiveResult::Interrupted;
}

} // namespace vela::secrets
