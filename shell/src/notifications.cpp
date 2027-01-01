// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "notifications.h"

#include <QSettings>

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QPointer>
#include <QUrl>
#include <QtDebug>

#include <algorithm>

namespace {

constexpr int defaultTimeoutMs = 6000; // like Windows (about six seconds)

// "image-data" (and the old "image_data" and "icon_data"): (iiibiiay).
QImage decodeImage(const QVariant& value)
{
    if (!value.canConvert<QDBusArgument>()) {
        return {};
    }
    const QDBusArgument argument = value.value<QDBusArgument>();
    int width = 0;
    int height = 0;
    int rowStride = 0;
    bool hasAlpha = false;
    int bitsPerSample = 0;
    int channels = 0;
    QByteArray pixels;
    argument.beginStructure();
    argument >> width >> height >> rowStride >> hasAlpha >> bitsPerSample >> channels >> pixels;
    argument.endStructure();
    (void)hasAlpha; // the channel count says it
    return decodeNotificationImage(width, height, rowStride, bitsPerSample, channels, pixels);
}

// An icon for Image: file (path or file://) or theme name.
QString iconSource(const QString& icon)
{
    if (icon.isEmpty()) {
        return {};
    }
    if (icon.startsWith(QLatin1String("file://"))) {
        return icon;
    }
    if (icon.startsWith(QLatin1Char('/'))) {
        return QUrl::fromLocalFile(icon).toString();
    }
    return QStringLiteral("image://icon/") + QString::fromUtf8(QUrl::toPercentEncoding(icon));
}

} // namespace

NotificationServer::NotificationServer(QObject* parent)
    : QAbstractListModel(parent)
{
    m_replySenders.setWatchMode(QDBusServiceWatcher::WatchForUnregistration);
    connect(&m_replySenders, &QDBusServiceWatcher::serviceUnregistered, this, [this](const QString& name) {
        for (int i = 0; i < count(); ++i) {
            Notification& n = m_items[size_t(i)];
            if (n.replyRevision && n.sender == name) {
                n.replyRevision = 0;
                Q_EMIT dataChanged(index(i), index(i), { ReplyRevisionRole });
            }
        }
        watchReplySenders();
    });
}

NotificationServer::~NotificationServer() = default;

bool NotificationServer::registerService()
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        return false;
    }
    if (!bus.registerObject(QStringLiteral("/org/freedesktop/Notifications"), this,
            QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals)) {
        return false;
    }
    if (!bus.registerService(QStringLiteral("org.freedesktop.Notifications"))) {
        qInfo("vela-shell: another notification server is running (%s), notifications go to it",
            qPrintable(bus.interface()->serviceOwner(QStringLiteral("org.freedesktop.Notifications")).value()));
        bus.unregisterObject(QStringLiteral("/org/freedesktop/Notifications"));
        return false;
    }
    m_replySenders.setConnection(bus);
    return true;
}

// ---------------------------------------------------------------- model --

int NotificationServer::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : int(m_items.size());
}

QVariant NotificationServer::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() >= int(m_items.size())) {
        return {};
    }
    const Notification& n = m_items[size_t(index.row())];
    switch (role) {
    case IdRole: return n.id;
    case AppNameRole: return n.appName;
    case IconRole: return n.icon;
    case SummaryRole: return n.summary;
    case BodyRole: return n.body;
    case ActionsRole: return n.actions;
    case HasDefaultActionRole: return n.hasDefault;
    case CriticalRole: return n.critical;
    case ReplyRevisionRole: return n.replyRevision;
    case ReplyPlaceholderRole: return n.replyPlaceholder;
    case LowBatteryRole: return n.lowBattery;
    case TransferCompleteRole: return n.transferComplete;
    }
    return {};
}

QHash<int, QByteArray> NotificationServer::roleNames() const
{
    return {
        { IdRole, "notificationId" },
        { AppNameRole, "appName" },
        { IconRole, "icon" },
        { SummaryRole, "summary" },
        { BodyRole, "body" },
        { ActionsRole, "actions" },
        { HasDefaultActionRole, "hasDefaultAction" },
        { CriticalRole, "critical" },
        { ReplyRevisionRole, "replyRevision" },
        { ReplyPlaceholderRole, "replyPlaceholder" },
        { LowBatteryRole, "lowBattery" },
        { TransferCompleteRole, "transferComplete" },
    };
}

int NotificationServer::rowOf(uint id) const
{
    for (size_t i = 0; i < m_items.size(); ++i) {
        if (m_items[i].id == id) {
            return int(i);
        }
    }
    return -1;
}

// ------------------------------------------------------------------ QML --

void NotificationServer::invoke(uint id, const QString& action, QWindow* clicked, int contactId)
{
    if (const int row = rowOf(id); row >= 0) {
        run(id, action, QString(m_items[size_t(row)].sender), clicked, contactId);
    }
}

void NotificationServer::run(uint id, const QString& action, const QString& sender, QWindow* clicked, int contactId)
{
    if (sender.isEmpty() || !m_activator) {
        Q_EMIT ActionInvoked(id, action);
        close(id, Reason::Dismissed);
        return;
    }
    // It leaves the screen now; the app hears of the action, then of the
    // closing, once it can raise its window.
    close(id, Reason::Dismissed, false);
    m_activator(sender, clicked, contactId, [self = QPointer(this), id, action, sender](const QString& token) {
        if (!self) {
            return;
        }
        if (!token.isEmpty()) {
            QDBusMessage signal =
                QDBusMessage::createTargetedSignal(sender, QStringLiteral("/org/freedesktop/Notifications"),
                    QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("ActivationToken"));
            signal << id << token;
            QDBusConnection::sessionBus().send(signal);
        }
        Q_EMIT self->ActionInvoked(id, action);
        Q_EMIT self->NotificationClosed(id, uint(Reason::Dismissed));
    });
}

void NotificationServer::dismiss(uint id)
{
    close(id, Reason::Dismissed);
}

void NotificationServer::setInlineRepliesEnabled(bool enabled)
{
    if (m_inlineRepliesEnabled != enabled) {
        m_inlineRepliesEnabled = enabled;
        Q_EMIT inlineRepliesEnabledChanged();
    }
}

void NotificationServer::watchReplySenders()
{
    QStringList names;
    for (const Notification& n : m_items) {
        if (n.replyRevision && !names.contains(n.sender)) {
            names.append(n.sender);
        }
    }
    if (names != m_replySenders.watchedServices()) {
        m_replySenders.setWatchedServices(names);
    }
}

bool NotificationServer::reply(uint id, uint revision, const QString& text)
{
    const int row = rowOf(id);
    if (!m_inlineRepliesEnabled || row < 0 || !revision || text.size() > maxNotificationBodyChars
        || text.trimmed().isEmpty()) {
        return false;
    }
    const Notification& n = m_items[size_t(row)];
    if (n.replyRevision != revision || n.sender.isEmpty()) {
        return false;
    }
    // The text belongs only to the client that posted this exact popup.
    // ActionInvoked and a regular signal would broadcast it on the bus.
    QDBusMessage signal = QDBusMessage::createTargetedSignal(n.sender, QStringLiteral("/org/freedesktop/Notifications"),
        QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("NotificationReplied"));
    signal << id << text;
    if (!QDBusConnection::sessionBus().send(signal)) {
        return false;
    }
    close(id, Reason::Dismissed);
    return true;
}

void NotificationServer::collectPopups()
{
    std::vector<uint> ids;
    for (const Notification& n : m_items) {
        ids.push_back(n.id);
    }
    for (uint id : ids) {
        close(id, Reason::Expired); // "expired": in the center, still alive
    }
    Q_EMIT popupsVanish();
}

void NotificationServer::setHovered(bool hovered)
{
    // While being read they don't expire; when the mouse leaves they start
    // over.
    m_hovered = hovered;
    for (Notification& n : m_items) {
        if (n.timer) {
            if (hovered) {
                n.timer->stop();
            } else {
                n.timer->start();
            }
        }
    }
}

// ---------------------------------------------------------------- D-Bus --

QStringList NotificationServer::GetCapabilities()
{
    QStringList capabilities { QStringLiteral("body"), QStringLiteral("body-markup"), QStringLiteral("body-hyperlinks"),
        QStringLiteral("actions"), QStringLiteral("icon-static") };
    if (m_inlineRepliesEnabled) {
        capabilities.append(QStringLiteral("inline-reply"));
    }
    return capabilities;
}

QString NotificationServer::GetServerInformation(QString& vendor, QString& version, QString& spec_version)
{
    vendor = QStringLiteral("Vela");
    version = QStringLiteral("0.1");
    spec_version = QStringLiteral("1.2");
    return QStringLiteral("Vela");
}

uint NotificationServer::Notify(const QString& app_name, uint replaces_id, const QString& app_icon,
    const QString& summary, const QString& body, const QStringList& actions, const QVariantMap& hints,
    int expire_timeout)
{
    const QString caller = calledFromDBus() ? message().service() : QString();
    int existing = replaces_id ? rowOf(replaces_id) : -1;
    if (existing >= 0 && m_items[size_t(existing)].sender != caller) {
        existing = -1;
    }
    int oldHistory = (replaces_id && existing < 0) ? historyRow(replaces_id) : -1;
    if (oldHistory >= 0 && m_history.m_items[size_t(oldHistory)].sender != caller) {
        oldHistory = -1;
    }
    // A replacement keeps its id only for the connection that owns it (or for
    // the shell's own notifications when called in-process): another bus client
    // cannot hijack a notification's sender or activation token.
    const bool known = existing >= 0 || oldHistory >= 0;
    const uint id = known ? replaces_id : m_nextId++;

    Notification n;
    n.id = id;
    n.appName = app_name;
    n.sender = caller;
    n.icon = iconFor(id, app_icon, hints);
    // Bounded before anything keeps them (popup, center, replacements).
    n.summary = summary.left(maxNotificationSummaryChars);
    n.body = sanitizeNotificationBody(body);
    n.hasDefault = false;
    for (qsizetype i = 0; i + 1 < actions.size(); i += 2) {
        if (actions[i] == QLatin1String("default")) {
            n.hasDefault = true;
        } else if (actions[i] == QLatin1String("inline-reply") && !caller.isEmpty() && m_inlineRepliesEnabled) {
            n.replyRevision = m_nextReplyRevision++;
            n.replyPlaceholder = hints.value(QStringLiteral("x-kde-reply-placeholder-text"))
                                     .toString()
                                     .left(maxNotificationSummaryChars);
        } else {
            n.actions.append(QVariantMap { { QStringLiteral("key"), actions[i] }, { QStringLiteral("label"), actions[i + 1] } });
        }
    }
    n.critical = hints.value(QStringLiteral("urgency")).toInt() == 2;
    n.lowBattery = caller.isEmpty() && !n.critical && hints.value(QStringLiteral("x-vela-low-battery")).toBool();
    n.transferComplete = caller.isEmpty() && hints.value(QStringLiteral("x-vela-transfer-complete")).toBool();
    n.transient = hints.value(QStringLiteral("transient")).toBool();
    // Vela's own hint: a critical notification that still expires (it passes
    // Do not disturb, but doesn't stay on screen until dismissed).
    const bool expires = hints.value(QStringLiteral("x-vela-expires")).toBool();

    // Already in the notification center (replaced): updated there.
    if (oldHistory >= 0) {
        NotificationHistory::Item& item = m_history.m_items[size_t(oldHistory)];
        item.appName = n.appName;
        item.icon = n.icon;
        item.summary = n.summary;
        item.body = n.body;
        item.actions = n.actions;
        item.hasDefault = n.hasDefault;
        item.time = QDateTime::currentDateTime();
        Q_EMIT m_history.dataChanged(m_history.index(oldHistory), m_history.index(oldHistory));
        return id;
    }
    // Do not disturb, the user's or a rule's: straight into the center, no
    // popup (critical ones pass).
    if (silenced() && !n.critical) {
        // Replacing a popup still shown: it goes, not into the center (the
        // replacement does), and nothing tells the app it closed.
        if (existing >= 0) {
            beginRemoveRows({}, existing, existing);
            m_items.erase(m_items.begin() + existing);
            endRemoveRows();
            watchReplySenders();
            Q_EMIT countChanged();
            Q_EMIT popupsVanish();
        }
        if (n.transient) {
            m_images.remove(id); // iconFor() stored it; nothing will show it
            Q_EMIT NotificationClosed(id, uint(Reason::Expired));
        } else {
            toHistory(n);
        }
        return id;
    }

    // Expiry: the requested one, or ours; 0 and critical ones stay (unless
    // x-vela-expires).
    const int timeout = expire_timeout < 0 ? defaultTimeoutMs : expire_timeout;
    if (timeout > 0 && (!n.critical || expires)) {
        n.timer = std::make_unique<QTimer>();
        n.timer->setSingleShot(true);
        n.timer->setInterval(timeout);
        connect(n.timer.get(), &QTimer::timeout, this, [this, id] { close(id, Reason::Expired); });
        if (!m_hovered) {
            n.timer->start();
        }
    }

    if (existing >= 0) {
        m_items[size_t(existing)] = std::move(n);
        Q_EMIT dataChanged(index(existing), index(existing));
    } else {
        beginInsertRows({}, int(m_items.size()), int(m_items.size()));
        m_items.push_back(std::move(n));
        endInsertRows();
        Q_EMIT countChanged();
        // Too many: the oldest goes into the center, but not a critical one
        // that stays, unless they all are.
        while (int(m_items.size()) > maxVisible) {
            const auto stays = [](const Notification& item) { return item.critical && !item.timer; };
            auto oldest = std::find_if_not(m_items.begin(), m_items.end(), stays);
            close((oldest != m_items.end() ? *oldest : m_items.front()).id, Reason::Expired);
        }
    }
    watchReplySenders();
    return id;
}

void NotificationServer::CloseNotification(uint id)
{
    const QString caller = calledFromDBus() ? message().service() : QString();
    if (const int row = rowOf(id); row >= 0) {
        if (m_items[size_t(row)].sender != caller) {
            return;
        }
    } else if (const int old = historyRow(id); old >= 0) {
        if (m_history.m_items[size_t(old)].sender != caller) {
            return;
        }
    } else {
        return;
    }
    close(id, Reason::Closed);
}

void NotificationServer::close(uint id, Reason reason, bool announce)
{
    const int row = rowOf(id);
    if (row < 0) {
        // Maybe it's in the notification center (the app closes it, or it's
        // closed from there).
        if (const int old = historyRow(id); old >= 0) {
            m_history.beginRemoveRows({}, old, old);
            m_history.m_items.erase(m_history.m_items.begin() + old);
            m_history.endRemoveRows();
            Q_EMIT m_history.countChanged();
            m_images.remove(id);
            if (announce) {
                Q_EMIT NotificationClosed(id, uint(reason));
            }
        }
        return;
    }
    // Expired from the popup: like on Windows it moves into the notification
    // center, still alive (a click there runs its action).
    const bool keep = reason == Reason::Expired && !m_items[size_t(row)].transient;
    if (keep) {
        toHistory(m_items[size_t(row)]);
    }
    beginRemoveRows({}, row, row);
    m_items.erase(m_items.begin() + row);
    endRemoveRows();
    watchReplySenders();
    Q_EMIT countChanged();
    if (!keep) {
        m_images.remove(id);
        if (announce) {
            Q_EMIT NotificationClosed(id, uint(reason));
        }
    }
}

void NotificationServer::toHistory(const Notification& n)
{
    m_history.beginInsertRows({}, 0, 0);
    m_history.m_items.insert(m_history.m_items.begin(),
        { n.id, n.appName, n.icon, n.summary, n.body, n.actions, n.hasDefault, QDateTime::currentDateTime(),
            n.sender });
    m_history.endInsertRows();
    Q_EMIT m_history.countChanged();
    // A client that never stops would grow the center (and its images)
    // without end: past the cap the oldest leave, as if they had expired.
    while (int(m_history.m_items.size()) > maxNotificationHistory) {
        close(m_history.m_items.back().id, Reason::Expired);
    }
}

int NotificationServer::historyRow(uint id) const
{
    for (size_t i = 0; i < m_history.m_items.size(); ++i) {
        if (m_history.m_items[i].id == id) {
            return int(i);
        }
    }
    return -1;
}

void NotificationServer::setDoNotDisturb(bool on)
{
    if (on != m_doNotDisturb) {
        m_doNotDisturb = on;
        // Remembered, and shared with Settings (see config.cpp).
        if (QSettings().value(QStringLiteral("notifications/doNotDisturb"), false).toBool() != on) {
            QSettings().setValue(QStringLiteral("notifications/doNotDisturb"), on);
        }
        Q_EMIT doNotDisturbChanged();
        Q_EMIT silencedChanged();
    }
}

void NotificationServer::setAutomaticDoNotDisturb(bool on)
{
    if (on == m_automaticDoNotDisturb) {
        return;
    }
    m_automaticDoNotDisturb = on;
    // The screen is shared from now on: what is on screen would be shared
    // too. Popups go into the center (transient ones close); critical ones
    // stay, as they would pop up anyway.
    if (on) {
        std::vector<uint> ids;
        for (const Notification& n : m_items) {
            if (!n.critical) {
                ids.push_back(n.id);
            }
        }
        for (uint id : ids) {
            close(id, Reason::Expired);
        }
        Q_EMIT popupsVanish();
    }
    Q_EMIT silencedChanged();
}

void NotificationServer::invokeFromHistory(uint id, const QString& action, QWindow* clicked, int contactId)
{
    if (const int row = historyRow(id); row >= 0) {
        run(id, action, QString(m_history.m_items[size_t(row)].sender), clicked, contactId);
    }
}

void NotificationServer::dismissFromHistory(uint id)
{
    close(id, Reason::Dismissed);
}

void NotificationServer::clearHistory()
{
    std::vector<uint> ids;
    for (const auto& item : m_history.m_items) {
        ids.push_back(item.id);
    }
    for (uint id : ids) {
        close(id, Reason::Dismissed);
    }
}

// ---------------------------------------------------- NotificationHistory --

int NotificationHistory::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : int(m_items.size());
}

QVariant NotificationHistory::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() >= int(m_items.size())) {
        return {};
    }
    const Item& n = m_items[size_t(index.row())];
    switch (role) {
    case NotificationServer::IdRole: return n.id;
    case NotificationServer::AppNameRole: return n.appName;
    case NotificationServer::IconRole: return n.icon;
    case NotificationServer::SummaryRole: return n.summary;
    case NotificationServer::BodyRole: return n.body;
    case NotificationServer::ActionsRole: return n.actions;
    case NotificationServer::HasDefaultActionRole: return n.hasDefault;
    case Qt::UserRole + 100: return n.time;
    default: return {};
    }
}

QHash<int, QByteArray> NotificationHistory::roleNames() const
{
    return {
        { NotificationServer::IdRole, "notificationId" },
        { NotificationServer::AppNameRole, "appName" },
        { NotificationServer::IconRole, "icon" },
        { NotificationServer::SummaryRole, "summary" },
        { NotificationServer::BodyRole, "body" },
        { NotificationServer::ActionsRole, "actions" },
        { NotificationServer::HasDefaultActionRole, "hasDefaultAction" },
        { Qt::UserRole + 100, "time" },
    };
}

QString NotificationServer::iconFor(uint id, const QString& appIcon, const QVariantMap& hints)
{
    // In order of preference (notification spec, 1.2).
    for (const char* key : { "image-data", "image_data", "icon_data" }) {
        const QImage image = decodeImage(hints.value(QLatin1String(key)));
        if (!image.isNull()) {
            m_images.insert(id, image);
            static uint serial = 0;
            return QStringLiteral("image://notification/%1/%2").arg(id).arg(++serial); // new at every replacement
        }
    }
    m_images.remove(id); // a replacement can switch from pixels to a file or theme icon
    for (const char* key : { "image-path", "image_path" }) {
        const QString path = hints.value(QLatin1String(key)).toString();
        if (!path.isEmpty()) {
            return iconSource(path);
        }
    }
    if (!appIcon.isEmpty()) {
        return iconSource(appIcon);
    }
    const QString entry = hints.value(QStringLiteral("desktop-entry")).toString();
    return iconSource(entry.isEmpty() ? QStringLiteral("dialog-information") : entry);
}

// ----------------------------------------------------------------- images --

QImage NotificationImageProvider::requestImage(const QString& id, QSize* size, const QSize& requestedSize)
{
    const QImage image = m_server->image(id.section(QLatin1Char('/'), 0, 0).toUInt());
    if (size) {
        *size = image.size();
    }
    if (image.isNull() || !requestedSize.isValid()) {
        return image;
    }
    return image.scaled(requestedSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

#include "moc_notifications.cpp"
