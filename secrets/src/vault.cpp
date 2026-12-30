// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "vault.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <cstring>

using namespace Qt::StringLiterals;

namespace {
const auto service = u"org.freedesktop.secrets"_s;
const auto login = u"/org/freedesktop/secrets/collection/login"_s;
const auto collection = u"org.freedesktop.Secret.Collection"_s;
constexpr int refreshDelay = 100;
}

Vault::Vault(QObject* parent)
    : QObject(parent)
    , m_watcher(service, QDBusConnection::sessionBus(), QDBusServiceWatcher::WatchForOwnerChange)
{
    connect(&m_watcher, &QDBusServiceWatcher::serviceOwnerChanged, this, &Vault::ownerChanged);
    m_refresh.setSingleShot(true);
    connect(&m_refresh, &QTimer::timeout, this, &Vault::refresh);
    // Coalesce a burst of writes from one application. A notification never
    // carries the value. Read a fresh snapshot through the checked worker.
    auto bus = QDBusConnection::sessionBus();
    bus.connect(service, {}, u"org.freedesktop.DBus.Properties"_s, u"PropertiesChanged"_s, this,
        SLOT(propertiesChanged(QString, QVariantMap, QStringList, QDBusMessage)));
    for (const auto& member : { u"ItemCreated"_s, u"ItemDeleted"_s, u"ItemChanged"_s }) {
        bus.connect(service, login, collection, member, this, SLOT(itemChanged(QDBusObjectPath)));
    }
    m_worker.setStandardErrorFile(QProcess::nullDevice());
    connect(&m_worker, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) finish({});
    });
    connect(&m_worker, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        const auto output = m_worker.readAllStandardOutput();
        finish(status == QProcess::NormalExit && code == 0 ? QJsonDocument::fromJson(output).object() : QJsonObject());
    });
    m_deadline.setSingleShot(true);
    connect(&m_deadline, &QTimer::timeout, this, [this] {
        if (m_cancelled) {
            m_worker.kill();
        } else {
            m_expired = true;
            cancel();
        }
    });
}

Vault::~Vault()
{
    disconnect(&m_worker, nullptr, this, nullptr);
    if (m_worker.state() != QProcess::NotRunning) {
        m_worker.closeWriteChannel();
        if (!m_worker.waitForFinished(1500)) m_worker.kill();
    }
}

void Vault::clearContents()
{
    m_state = u"unavailable"_s;
    m_entries.clear();
    m_sources.clear();
    emit contentsChanged();
}

void Vault::ownerChanged()
{
    m_changed = true;
    m_owner.clear();
    clearContents();
    cancel();
    scheduleRefresh();
}

void Vault::itemChanged(const QDBusObjectPath& path)
{
    // An external writer can replace a password without changing the
    // second-resolution timestamp used in a snapshot.
    emit itemInvalidated(path.path());
    scheduleRefresh();
}

void Vault::propertiesChanged(
    const QString& interface, const QVariantMap& changed, const QStringList& invalidated, const QDBusMessage& message)
{
    const bool item = interface == u"org.freedesktop.Secret.Item" && message.path().startsWith(login + u'/');
    if (!item && (interface != collection || message.path() != login)) return;
    if (changed.value(u"Locked"_s).toBool() || invalidated.contains(u"Locked"_s)) {
        // Drop the view before waiting for a worker. Ignore an older list
        // even if its process had already finished when the signal arrived.
        if (m_busy) {
            m_lockedDuringRequest = true;
            if (m_action != u"list" && m_action != u"lock") cancel();
        }
        if (m_state == u"ready") clearContents();
    } else if (item) {
        emit itemInvalidated(message.path());
    }
    scheduleRefresh();
}

void Vault::scheduleRefresh()
{
    // Start the interval on the first notification, even under a steady
    // stream of writes. A busy worker leaves one follow-up read queued.
    if (m_dirty) return;
    m_dirty = true;
    if (!m_busy) m_refresh.start(refreshDelay);
    emit pendingChanged();
}

void Vault::beginRequest(const QString& action)
{
    m_refresh.stop();
    m_busy = true;
    m_action = action;
    m_cancelled = m_changed = m_expired = m_lockedDuringRequest = false;
    emit busyChanged();
    if (m_dirty) {
        m_dirty = false;
        emit pendingChanged();
    }
}

void Vault::refresh()
{
    if (m_busy || qgetenv("VELA_SECRET_BACKEND") != "oo7") return;
    beginRequest(u"list"_s);
    auto query = QDBusMessage::createMethodCall(
        u"org.freedesktop.DBus"_s, u"/org/freedesktop/DBus"_s, u"org.freedesktop.DBus"_s, u"GetNameOwner"_s);
    query << service;
    auto* watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(query, 2000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher] {
        const QDBusPendingReply<QString> reply = *watcher;
        watcher->deleteLater();
        if (m_cancelled || reply.isError() || !reply.value().startsWith(u':')) {
            finish({});
            return;
        }
        m_owner = reply.value();
        start({ { u"action"_s, u"list"_s } });
    });
}

void Vault::start(QJsonObject request, const QString& password)
{
    const auto action = request.value(u"action"_s).toString();
    if (action != u"list") {
        if (m_busy || m_owner.isEmpty() || m_state != (action == u"unlock" ? u"locked" : u"ready")) return;
        if (m_dirty && action != u"lock" && action != u"unlock") return;
        if (action == u"add" || action == u"update" || action == u"import") {
            if ((password.isEmpty() && action != u"import") || password.size() > 4096 || password.contains(QChar::Null)
                || !password.isValidUtf16()) {
                showMessage(tr("Enter a valid password."), true);
                return;
            }
        }
        beginRequest(action);
        clearMessage();
    }

    // libsecret 0.21 reads its bus name from the process environment. Set
    // it only on our child so a replacement service cannot receive a write.
    auto env = QProcessEnvironment::systemEnvironment();
    env.remove(u"G_DBUS_DEBUG"_s);
    env.remove(u"G_MESSAGES_DEBUG"_s);
    env.insert(u"SECRET_SERVICE_BUS_NAME"_s, m_owner);
    if (action == u"import") {
        // The parent can still remove the worker's temporary copy if the
        // worker had to be killed. A normal cancellation also cleans up in
        // the worker, even if the manager itself exited unexpectedly.
        const auto runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        if (runtime.isEmpty()) return finish({});
        m_importDir = std::make_unique<QTemporaryDir>(runtime + u"/vela-import-XXXXXX"_s);
        if (!m_importDir->isValid()) return finish({});
        env.insert(u"VELA_IMPORT_RUNTIME"_s, m_importDir->path());
    }
    m_worker.setProcessEnvironment(env);
    m_worker.start(QCoreApplication::applicationFilePath(), { u"--worker"_s });
    QByteArray bytes = password.toUtf8();
    request.insert(u"size"_s, bytes.size());
    m_worker.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    m_worker.write(bytes);
    explicit_bzero(bytes.data(), bytes.size());
    // EOF on this private pipe cancels the worker, including on UI exit.
    m_deadline.start(action == u"list" ? 15000 : 120000);
}

void Vault::cancel()
{
    if (!m_busy || m_cancelled) return;
    m_cancelled = true;
    if (m_worker.state() != QProcess::NotRunning) {
        m_worker.closeWriteChannel();
        m_deadline.start(3000);
    }
}

void Vault::finish(const QJsonObject& response)
{
    m_deadline.stop();
    m_importDir.reset();
    const auto state = response.value(u"state"_s).toString();
    const bool mutation = m_action != u"list";
    // A concurrent Vela writer can briefly prevent a coherent list. Keep
    // drafts and disable submission until a new snapshot arrives. Limit
    // retries so a stalled writer cannot leave old information on screen.
    const bool retry = !mutation && !m_changed && !m_cancelled && response.value(u"result"_s).toString() == u"busy"
        && m_readRetries < 10;
    if (retry) {
        ++m_readRetries;
        scheduleRefresh();
        m_refresh.start(500);
        m_busy = false;
        emit busyChanged();
        return;
    }
    m_readRetries = 0;
    const bool usable = state == u"locked" || (state == u"ready" && !m_lockedDuringRequest);
    if (m_changed || m_cancelled || !usable) {
        clearContents();
    } else {
        m_state = state;
        m_entries = response.value(u"entries"_s).toArray().toVariantList();
        m_sources = response.value(u"sources"_s).toArray().toVariantList();
        emit contentsChanged();
    }

    // A refresh after a service disappearance can fail too. Keep the
    // operation's outcome visible until dismissed or a new operation starts.
    if (mutation || m_message.isEmpty()) report(response, state);
    m_busy = false;
    emit busyChanged();
    if (m_dirty || (mutation && (m_cancelled || m_state == u"unavailable"))) m_refresh.start(refreshDelay);
}

void Vault::report(const QJsonObject& response, const QString& state)
{
    const auto result = response.value(u"result"_s).toString();
    const bool unlocking = m_action == u"unlock";
    const bool mutation = m_action != u"list";
    QStringList summary;
    if (m_changed)
        summary << tr("The password service changed. Check the list before trying again.");
    else if (result == u"unlockFailed" || (unlocking && (m_cancelled || result == u"cancelled"))) {
        summary << tr(
            "Unlock did not finish. Close any open password prompt. If you cannot retry, sign out and back in.");
    } else if (m_expired)
        summary << tr("The service timed out. Check which changes were saved.");
    else if (m_cancelled || result == u"cancelled")
        summary << tr("Cancelled. Check which changes were saved.");

    if (response.contains(u"copied"_s)) {
        const int copied = response.value(u"copied"_s).toInt();
        const int skipped = response.value(u"skipped"_s).toInt();
        const int failed = response.value(u"failed"_s).toInt();
        const bool interrupted = result == u"interrupted";
        if (interrupted) {
            if (copied) summary << tr("Imported at least %n credential(s).", nullptr, copied);
        } else if (copied || (!skipped && !failed)) {
            summary << tr("Imported %n credential(s).", nullptr, copied);
        }
        if (skipped) summary << tr("Skipped %n matching credential(s).", nullptr, skipped);
        if (failed) summary << tr("Could not copy %n credential(s).", nullptr, failed);
        if (interrupted && !m_cancelled) summary << tr("Import interrupted. Check the list before trying again.");
        showMessage(summary.join(u' '), failed > 0 || interrupted || m_expired || m_changed);
    } else if (!summary.isEmpty()) {
        showMessage(summary.first(), m_changed || m_expired || unlocking || result == u"unlockFailed");
    } else if (result == u"duplicate") {
        showMessage(tr("A matching credential already exists."), true);
    } else if (result == u"stale") {
        showMessage(tr("This item changed. Select it again."), true);
    } else if (result == u"ambiguous") {
        showMessage(tr("Could not identify a single credential. No changes were made."), true);
    } else if (result == u"archive") {
        showMessage(tr("Could not open the archive. Check its password and format."), true);
    } else if (result == u"unconfirmed" || (mutation && result.isEmpty())) {
        showMessage(tr("The service did not confirm the change. Check the list before trying again."), true);
    } else if (result != u"ok") {
        showMessage(tr("The operation failed. Check that the Vela Secrets session is running and refresh."), true);
    } else if (mutation && !unlocking && state != u"locked") {
        showMessage(tr("Changes saved."), false);
    }
}

void Vault::showMessage(const QString& text, bool error)
{
    m_message = text;
    m_error = error;
    emit messageChanged();
}

void Vault::clearMessage()
{
    showMessage({}, false);
}

void Vault::lock()
{
    start({ { u"action"_s, u"lock"_s } });
}

void Vault::unlock()
{
    start({ { u"action"_s, u"unlock"_s } });
}

void Vault::add(const QString& label, const QString& account, const QString& password)
{
    start({ { u"action"_s, u"add"_s }, { u"label"_s, label }, { u"account"_s, account } }, password);
}

void Vault::update(const QString& id, const QString& password)
{
    start({ { u"action"_s, u"update"_s }, { u"id"_s, id } }, password);
}

void Vault::remove(const QString& id)
{
    start({ { u"action"_s, u"remove"_s }, { u"id"_s, id } });
}

void Vault::importFrom(const QString& id, const QString& password)
{
    start({ { u"action"_s, u"import"_s }, { u"id"_s, id } }, password);
}
