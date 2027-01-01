// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "bus.h"
#include <libsecret/secret.h>

#include "archive.h"
#include "store.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>
#include <QScopeGuard>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace vela::secrets {
using namespace Qt::StringLiterals;

namespace {

constexpr auto schema = "org.vela.Secrets.Password";
constexpr auto manager = "org.freedesktop.systemd1";
constexpr auto loginPath = "/org/freedesktop/secrets/collection/login";

bool persistentDefault(SecretCollection* collection)
{
    // SetAlias can redirect "default" to the ephemeral session collection.
    return collection && std::strcmp(g_dbus_proxy_get_object_path(G_DBUS_PROXY(collection)), loginPath) == 0;
}

enum class LockResult { Acquired, Busy, Failed };

LockResult takeLock(QFile& file, const QString& action)
{
    const auto path = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (path.isEmpty()) return LockResult::Failed;
    const int fd = open(QFile::encodeName(path + u"/vela-secrets.lock"_s).constData(),
        O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    if (fd < 0) return LockResult::Failed;
    if (!file.open(fd, QIODevice::ReadWrite, QFileDevice::AutoCloseHandle)) {
        close(fd);
        return LockResult::Failed;
    }
    // Keep this inode in place. The kernel releases an interrupted writer's
    // lock on exit, including when a timed-out child had to be killed.
    struct stat st { };
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_uid != geteuid()) return LockResult::Failed;
    const bool reader = action == u"list";
    if (!reader && flock(fd, LOCK_EX | LOCK_NB) != 0) return LockResult::Failed;
    // On Linux the record lock is independent of flock. Serialize only
    // snapshot versions with edits and deletions. A long import appends
    // records but never changes a version or blocks other windows' lists.
    if (!reader && action != u"update" && action != u"remove") return LockResult::Acquired;
    struct flock revisions { };
    revisions.l_type = reader ? F_RDLCK : F_WRLCK;
    revisions.l_whence = SEEK_SET;
    if (fcntl(fd, F_OFD_SETLK, &revisions) == 0) return LockResult::Acquired;
    return errno == EAGAIN || errno == EACCES ? LockResult::Busy : LockResult::Failed;
}

// A stock oo7 process can be running in another desktop. Its executable
// alone is not evidence that the user chose this prototype's private store.
bool verified(GDBusConnection* bus, const QByteArray& name, GCancellable* cancel)
{
    if (qgetenv("VELA_SECRET_BACKEND") != "oo7" || !g_dbus_is_unique_name(name.constData())
        || name != owner(bus, cancel))
        return false;
    const auto pid = ownerPid(bus, name, cancel);
    if (!pid) return false;
    g_autoptr(GVariant) result = call(bus, manager, "/org/freedesktop/systemd1", "org.freedesktop.systemd1.Manager",
        "GetUnit", g_variant_new("(s)", "vela-secrets.service"), G_VARIANT_TYPE("(o)"), cancel);
    if (!result) return false;
    const char* path = nullptr;
    g_variant_get(result, "(&o)", &path);
    g_autoptr(GVariant) mainPid =
        property(bus, manager, path, "org.freedesktop.systemd1.Service", "MainPID", G_VARIANT_TYPE_UINT32, cancel);
    const auto expected = QFileInfo(QStringLiteral(VELA_OO7_DAEMON)).canonicalFilePath();
    return mainPid && g_variant_get_uint32(mainPid) == pid && !expected.isEmpty()
        && QFile::symLinkTarget(u"/proc/%1/exe"_s.arg(pid)) == expected && name == owner(bus, cancel);
}

Attributes itemAttributes(SecretItem* item)
{
    g_autoptr(GHashTable) attrs = secret_item_get_attributes(item);
    Attributes result;
    if (!attrs) return result;
    GHashTableIter iter;
    g_hash_table_iter_init(&iter, attrs);
    void* key = nullptr;
    void* value = nullptr;
    while (g_hash_table_iter_next(&iter, &key, &value))
        result.insert(QString::fromUtf8(static_cast<char*>(key)), QString::fromUtf8(static_cast<char*>(value)));
    return result;
}

GHashTable* table(const Attributes& attrs)
{
    auto* result = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    for (auto it = attrs.cbegin(); it != attrs.cend(); ++it)
        g_hash_table_insert(result, g_strdup(it.key().toUtf8().constData()), g_strdup(it.value().toUtf8().constData()));
    return result;
}

QString itemPath(SecretItem* item)
{
    return QString::fromUtf8(g_dbus_proxy_get_object_path(G_DBUS_PROXY(item)));
}

// oo7 timestamps have one-second precision. Bind each confirmation to a
// Vela write generation as well. Keep only object paths and random stamps,
// never credential attributes or values. All writers hold the same flock.
struct Revisions {
    QJsonObject stamps;
    QString fileName;

    bool load()
    {
        fileName = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + u"/vela-secrets.revisions"_s;
        const int fd = open(QFile::encodeName(fileName).constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0) return errno == ENOENT;
        QFile file;
        if (!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
            close(fd);
            return false;
        }
        struct stat st { };
        if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || st.st_nlink != 1) return false;
        const auto doc = QJsonDocument::fromJson(file.readAll());
        if (!doc.isObject() || file.error() != QFileDevice::NoError) return false;
        stamps = doc.object();
        return true;
    }

    bool advance(SecretItem* target, GList* items)
    {
        // Publish before the D-Bus call. A lost reply or killed worker
        // must never leave the old confirmation usable after a write.
        QJsonObject next;
        for (auto* node = items; node; node = node->next) {
            const auto path = itemPath(SECRET_ITEM(node->data));
            if (stamps.contains(path)) next.insert(path, stamps.value(path));
        }
        next.insert(itemPath(target), QUuid::createUuid().toString());
        QSaveFile file(fileName);
        const auto bytes = QJsonDocument(next).toJson(QJsonDocument::Compact);
        if (!file.open(QIODevice::WriteOnly) || !file.setPermissions(QFile::ReadOwner | QFile::WriteOwner)
            || file.write(bytes) != bytes.size() || !file.commit())
            return false;
        stamps = next;
        return true;
    }
};

// A D-Bus path can be reused after a service restart. Bind each UI action
// to the exact snapshot shown at confirmation, without ever fetching a value.
QJsonObject describe(SecretItem* item, const Revisions& revisions)
{
    const auto path = itemPath(item);
    const auto attrs = itemAttributes(item);
    g_autofree char* text = secret_item_get_label(item);
    const auto label = QString::fromUtf8(text);
    auto* proxy = G_DBUS_PROXY(item);
    QByteArray identity;
    QDataStream out(&identity, QIODevice::WriteOnly);
    out << QByteArray(g_dbus_proxy_get_name(proxy)) << QByteArray(g_dbus_proxy_get_object_path(proxy)) << label << attrs
        << quint64(secret_item_get_created(item)) << quint64(secret_item_get_modified(item))
        << revisions.stamps.value(path).toString();
    const auto id = QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex();
    return { { u"id"_s, QString::fromLatin1(id) }, { u"path"_s, path }, { u"label"_s, label },
        { u"account"_s, attrs.value(u"username"_s, attrs.value(u"user"_s)) },
        { u"service"_s, attrs.value(u"service"_s, attrs.value(u"application"_s, attrs.value(u"server"_s))) },
        { u"editable"_s, attrs.value(u"xdg:schema"_s) == QLatin1String(schema) } };
}

// CredentialSummary shows just these three fields. An invisible attribute
// like a browser profile cannot tell a user which entry they are deleting.
bool indistinguishable(const QJsonObject& a, const QJsonObject& b)
{
    for (const auto& field : { u"label"_s, u"account"_s, u"service"_s }) {
        const auto left = a.value(field).toString().normalized(QString::NormalizationForm_C);
        const auto right = b.value(field).toString().normalized(QString::NormalizationForm_C);
        // A missing label uses a translated placeholder. That exact text
        // could also be a real label in the user's locale.
        if (field == u"label" && (left.isEmpty() || right.isEmpty())) continue;
        if (left != right) return false;
    }
    return true;
}

struct Store {
    SecretService* service = nullptr;
    SecretCollection* collection = nullptr;
    GCancellable* cancel = nullptr;
    Revisions& revisions;
    QList<Attributes> existing;

    bool current() const
    {
        auto* proxy = G_DBUS_PROXY(service);
        if (g_cancellable_is_cancelled(cancel)
            || owner(g_dbus_proxy_get_connection(proxy), cancel) != g_dbus_proxy_get_name(proxy))
            return false;
        g_autoptr(GVariant) alias = call(g_dbus_proxy_get_connection(proxy), g_dbus_proxy_get_name(proxy),
            "/org/freedesktop/secrets", "org.freedesktop.Secret.Service", "ReadAlias",
            g_variant_new("(s)", SECRET_COLLECTION_DEFAULT), G_VARIANT_TYPE("(o)"), cancel);
        if (!alias) return false;
        const char* path = nullptr;
        g_variant_get(alias, "(&o)", &path);
        return std::strcmp(path, loginPath) == 0;
    }

    bool unique(SecretItem* item) const
    {
        // oo7 0.7.3 deletes from disk by attribute subset. A path alone
        // cannot disambiguate two records, even with separate object IDs.
        const auto attributes = itemAttributes(item);
        if (lookupAttributes(attributes).isEmpty()) return false;
        g_autoptr(GHashTable) query = table(attributes);
        g_autoptr(GError) error = nullptr;
        g_autolist(SecretItem) matches =
            secret_collection_search_sync(collection, nullptr, query, SECRET_SEARCH_ALL, cancel, &error);
        return !error && matches && !matches->next
            && std::strcmp(g_dbus_proxy_get_object_path(G_DBUS_PROXY(item)),
                   g_dbus_proxy_get_object_path(G_DBUS_PROXY(matches->data)))
            == 0;
    }

    // Test both directions. Adding a more specific entry could shadow a
    // browser's existing lookup even if an exact attribute match fails.
    QString create(const ImportMetadata& entry, QByteArrayView bytes)
    {
        const auto lookup = lookupAttributes(entry.attributes);
        if (entry.label.isEmpty() || lookup.isEmpty() || bytes.isEmpty()) return u"failed"_s;
        if (!current()) return u"interrupted"_s;
        for (const auto& attrs : std::as_const(existing)) {
            if (matchesLookup(attrs, lookup) || matchesLookup(entry.attributes, lookupAttributes(attrs)))
                return u"duplicate"_s;
        }
        // Also check other collections and concurrent application writes.
        g_autoptr(GHashTable) query = table(lookup);
        g_autoptr(GError) error = nullptr;
        g_autolist(SecretItem) matches =
            secret_service_search_sync(service, nullptr, query, SECRET_SEARCH_ALL, cancel, &error);
        if (error || !current()) return u"interrupted"_s;
        if (matches) return u"duplicate"_s;
        g_autoptr(GHashTable) attributes = table(entry.attributes);
        g_autoptr(SecretValue) value =
            secret_value_new(bytes.data(), bytes.size(), entry.contentType.toUtf8().constData());
        // Never ask oo7 to replace an item, even if a writer raced the check.
        g_autoptr(SecretItem) item = secret_item_create_sync(collection, nullptr, attributes,
            entry.label.toUtf8().constData(), value, SECRET_ITEM_CREATE_NONE, cancel, nullptr);
        // The daemon can commit before a cancellation or a lost reply.
        // An unconfirmed write must not count as a failed credential.
        if (!item) return u"unconfirmed"_s;
        existing.append(entry.attributes);
        return u"ok"_s;
    }

    QString change(const QJsonObject& request, QByteArrayView password, QJsonObject& response)
    {
        const auto action = request.value(u"action"_s).toString();
        if (action == u"lock" || action == u"unlock") {
            GList targets { collection, nullptr, nullptr };
            g_autoptr(GError) error = nullptr;
            const auto operation = action == u"lock" ? secret_service_lock_sync : secret_service_unlock_sync;
            const int count = operation(service, &targets, cancel, nullptr, &error);
            if (error || count < 0) return action == u"unlock" ? u"unlockFailed"_s : u"failed"_s;
            return count == 1 ? u"ok"_s : u"cancelled"_s;
        }
        if (secret_collection_get_locked(collection) || !secret_collection_load_items_sync(collection, cancel, nullptr))
            return u"failed"_s;
        const auto id = request.value(u"id"_s).toString();
        g_autolist(SecretItem) items = secret_collection_get_items(collection);
        const bool changing = action == u"update" || action == u"remove";
        for (auto* node = items; node; node = node->next) {
            auto* item = SECRET_ITEM(node->data);
            if (secret_item_get_locked(item)) continue;
            if (!changing) {
                existing.append(itemAttributes(item));
                continue;
            }
            const auto snapshot = describe(item, revisions);
            if (snapshot.value(u"id"_s) != id) continue;
            for (auto* other = items; other; other = other->next) {
                if (other != node && indistinguishable(snapshot, describe(SECRET_ITEM(other->data), revisions)))
                    return u"ambiguous"_s;
            }
            if (!unique(item)) return u"ambiguous"_s;
            if (action == u"update" && (!snapshot.value(u"editable"_s).toBool() || password.isEmpty()))
                return u"failed"_s;
            if (!current() || !revisions.advance(item, items)) return u"failed"_s;
            if (action == u"remove") return secret_item_delete_sync(item, cancel, nullptr) ? u"ok"_s : u"unconfirmed"_s;
            g_autoptr(SecretValue) value = secret_value_new(password.data(), password.size(), "text/plain");
            return secret_item_set_secret_sync(item, value, cancel, nullptr) ? u"ok"_s : u"unconfirmed"_s;
        }
        if (changing) return u"stale"_s;
        if (action == u"add") {
            if (password.isEmpty()) return u"failed"_s;
            const auto label = request.value(u"label"_s).toString().trimmed();
            const auto account = request.value(u"account"_s).toString().trimmed();
            if (label.isEmpty() || label.size() > 256 || account.size() > 256 || label.contains(QChar::Null)
                || account.contains(QChar::Null))
                return u"failed"_s;
            return create(
                { label,
                    { { u"xdg:schema"_s, QLatin1String(schema) }, { u"service"_s, label }, { u"username"_s, account } },
                    u"text/plain"_s },
                password);
        }
        if (action != u"import") return u"failed"_s;
        int copied = 0;
        int skipped = 0;
        int failed = 0;
        const auto loaded = readArchive(
            id, password, cancel,
            [&](const ImportMetadata& meta, QByteArrayView value) {
                const auto status = create(meta, value);
                if (status == u"ok")
                    ++copied;
                else if (status == u"duplicate")
                    ++skipped;
                else if (status == u"failed")
                    ++failed;
                else
                    return false;
                return current();
            },
            skipped, failed);
        if (loaded == ArchiveResult::Unavailable) return u"archive"_s;
        response.insert(u"copied"_s, copied);
        response.insert(u"skipped"_s, skipped);
        response.insert(u"failed"_s, failed);
        return loaded == ArchiveResult::Complete ? u"imported"_s : u"interrupted"_s;
    }
};

QJsonObject execute(const QJsonObject& request, QByteArrayView password, GCancellable* cancel)
{
    const auto name = qgetenv("SECRET_SERVICE_BUS_NAME");
    g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SESSION, cancel, nullptr);
    if (!bus || !verified(bus, name, cancel)) return {};
    g_autoptr(SecretService) service =
        secret_service_open_sync(SECRET_TYPE_SERVICE, name.constData(), SECRET_SERVICE_NONE, cancel, nullptr);
    if (!service || name != g_dbus_proxy_get_name(G_DBUS_PROXY(service))) return {};
    const auto action = request.value(u"action"_s).toString();
    QJsonObject result;
    QString status = u"ok"_s;
    const bool listing = action == u"list";
    QFile guard;
    const auto lock = takeLock(guard, action);
    if (listing && lock == LockResult::Busy) return { { u"result"_s, u"busy"_s } };
    if (lock != LockResult::Acquired) return {};
    Revisions revisions;
    // Keep locking available even if the revision file is unreadable.
    const bool versioned = revisions.load();
    if (!versioned && action != u"lock") return {};
    // Copy stamps before obtaining the metadata. A later write changes its
    // stamp, so even a racing snapshot cannot authorize a stale action.
    if (listing) guard.close();
    if (!listing) {
        g_autoptr(SecretCollection) collection = secret_collection_for_alias_sync(
            service, SECRET_COLLECTION_DEFAULT, SECRET_COLLECTION_NONE, cancel, nullptr);
        if (!persistentDefault(collection) || !verified(bus, name, cancel)) return {};
        if (!password.isEmpty() || action == u"import") {
            if (!secret_service_ensure_session_sync(service, cancel, nullptr)) return {};
            const char* algorithm = secret_service_get_session_algorithms(service);
            if (!algorithm || std::strcmp(algorithm, "plain") == 0) return {};
        }
        Store store { service, collection, cancel, revisions, {} };
        status = store.change(request, password, result);
    }
    // A follow-up list can fail even after the service accepted the write.
    // Retain the outcome, without attaching a snapshot from another owner.
    if (action == u"add" || action == u"update" || action == u"remove" || action == u"import") {
        result.insert(u"result"_s, status);
    }
    if (g_cancellable_is_cancelled(cancel) || !verified(bus, name, cancel)) return result;
    g_autoptr(SecretCollection) snapshot =
        secret_collection_for_alias_sync(service, SECRET_COLLECTION_DEFAULT, SECRET_COLLECTION_NONE, cancel, nullptr);
    if (!persistentDefault(snapshot)) return result;
    if (secret_collection_get_locked(snapshot)) {
        if (status == u"ok" && action == u"unlock") status = u"unlockFailed"_s;
        result.insert(u"result"_s, status);
        result.insert(u"state"_s, u"locked"_s);
        return result;
    }
    if (!versioned || !secret_collection_load_items_sync(snapshot, cancel, nullptr)) return result;
    if (status == u"ok" && action == u"lock") status = u"failed"_s;
    result.insert(u"result"_s, status);
    g_autolist(SecretItem) items = secret_collection_get_items(snapshot);
    QList<QJsonObject> entries;
    for (auto* node = items; node; node = node->next) {
        auto* item = SECRET_ITEM(node->data);
        if (!secret_item_get_locked(item)) entries.append(describe(item, revisions));
    }
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
        const int cmp = a.value(u"label"_s).toString().localeAwareCompare(b.value(u"label"_s).toString());
        if (cmp != 0) return cmp < 0;
        return a.value(u"id"_s).toString() < b.value(u"id"_s).toString();
    });
    QJsonArray rows;
    for (const auto& entry : std::as_const(entries)) rows.append(entry);
    result.insert(u"state"_s, u"ready"_s);
    result.insert(u"entries"_s, rows);
    result.insert(u"sources"_s, listArchives());
    return result;
}

} // namespace

int runWorker()
{
    QFile input;
    QFile output;
    if (!input.open(STDIN_FILENO, QIODevice::ReadOnly | QIODevice::Unbuffered)
        || !output.open(STDOUT_FILENO, QIODevice::WriteOnly | QIODevice::Unbuffered))
        return 1;
    const auto header = input.readLine(8192);
    if (!header.endsWith('\n')) return 1;
    const auto request = QJsonDocument::fromJson(header).object();
    const int size = request.value(u"size"_s).toInt(-1);
    if (size < 0 || size > 4 * 4096) return 1;
    QByteArray password(size, Qt::Uninitialized);
    const auto wipe = qScopeGuard([&] { explicit_bzero(password.data(), password.size()); });
    for (qsizetype offset = 0; offset < size;) {
        const auto count = input.read(password.data() + offset, size - offset);
        if (count < 1) return 1;
        offset += count;
    }

    // Closing the parent's pipe cancels even a provider-owned unlock prompt.
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    const int done = g_cancellable_get_fd(cancel);
    if (done == -1) return 1;
    std::thread watcher([&] {
        pollfd fds[] { { STDIN_FILENO, POLLIN, 0 }, { done, POLLIN, 0 } };
        int rc;
        do {
            rc = poll(fds, 2, -1);
        } while (rc < 0 && errno == EINTR);
        if (rc < 0 || fds[0].revents) g_cancellable_cancel(cancel);
    });
    const auto reply = QJsonDocument(execute(request, password, cancel)).toJson(QJsonDocument::Compact);
    g_cancellable_cancel(cancel);
    watcher.join();
    g_cancellable_release_fd(cancel);
    return output.write(reply) == reply.size() ? 0 : 1;
}

} // namespace vela::secrets
