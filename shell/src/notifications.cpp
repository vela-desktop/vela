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
#include <QRegularExpression>
#include <QStringView>
#include <QUrl>
#include <QtDebug>

#include <algorithm>
#include <cstring>

namespace {

constexpr int defaultTimeoutMs = 6000; // like Windows (about six seconds)
constexpr int maxVisible = 4; // the oldest expire early
constexpr QStringView closeLink = u"</a>";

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

// One tag of the body, without its angle brackets: what to write in its
// place, an empty string to drop it, or a null string to show it as text.
QString keptTag(const QString& tag, int& openLinks)
{
    const QString lower = tag.trimmed().toLower();
    for (const char* simple : { "b", "/b", "i", "/i", "u", "/u", "br", "br/", "br /" }) {
        if (lower == QLatin1String(simple)) {
            return QLatin1Char('<') + lower + QLatin1Char('>');
        }
    }
    if (lower == QLatin1String("/a")) {
        if (openLinks == 0) {
            return QLatin1String(""); // closes nothing: dropped (empty, not null)
        }
        --openLinks;
        return closeLink.toString();
    }
    // A delimiter of its own: the pattern contains )" itself.
    static const QRegularExpression link(QStringLiteral(R"re(^\s*a\s+href\s*=\s*(?:"([^"]*)"|'([^']*)')\s*$)re"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = link.match(tag);
    if (!match.hasMatch()) {
        return {};
    }
    QString href = match.captured(1).isNull() ? match.captured(2) : match.captured(1);
    href.replace(QLatin1String("&amp;"), QLatin1String("&"));
    const QUrl url(href, QUrl::StrictMode);
    const QString scheme = url.scheme().toLower();
    if (!url.isValid()
        || (scheme != QLatin1String("http") && scheme != QLatin1String("https") && scheme != QLatin1String("mailto"))) {
        return {};
    }
    ++openLinks;
    // StyledText takes the attribute literally and stops at either quote.
    // FullyEncoded protects double quotes and angle brackets; encode apostrophes too.
    QString encoded = url.toString(QUrl::FullyEncoded);
    encoded.replace(QLatin1Char('\''), QLatin1String("%27"));
    return QStringLiteral("<a href=\"") + encoded + QStringLiteral("\">");
}

} // namespace

QString sanitizeNotificationBody(const QString& body)
{
    const QStringView input(body);
    const QStringView prefix = input.left(std::min(input.size(), qsizetype(maxNotificationBodyChars)));
    constexpr qsizetype maxEntityLength = 34; // 32 name characters plus & and ;
    static const QRegularExpression entity(
        QStringLiteral(R"(^&(?:[A-Za-z][A-Za-z0-9]{0,31}|#[0-9]{1,10}|#[xX][0-9A-Fa-f]{1,8});$)"));

    QString out;
    out.reserve(prefix.size());
    int openLinks = 0;
    for (qsizetype i = 0; i < prefix.size();) {
        const QChar c = prefix.at(i);
        qsizetype consumed = 1;
        int nextOpenLinks = openLinks;
        QString tag;
        QStringView piece = prefix.sliced(i, 1);
        if (c == QLatin1Char('<')) {
            const qsizetype end = prefix.indexOf(QLatin1Char('>'), i + 1);
            if (end >= 0) {
                tag = keptTag(prefix.sliced(i + 1, end - i - 1).toString(), nextOpenLinks);
            }
            if (tag.isNull()) {
                piece = u"&lt;";
            } else {
                piece = tag;
                consumed = end - i + 1;
            }
        } else if (c == QLatin1Char('>')) {
            piece = u"&gt;";
        } else if (c == QLatin1Char('&')) {
            const QStringView candidate = input.sliced(i, std::min(input.size() - i, maxEntityLength));
            const qsizetype end = candidate.indexOf(QLatin1Char(';'));
            if (end >= 0 && entity.matchView(candidate.first(end + 1)).hasMatch()) {
                consumed = end + 1;
                piece = candidate.first(consumed);
            }
        } else if (c.isHighSurrogate() && i + 1 < input.size() && input.at(i + 1).isLowSurrogate()) {
            consumed = 2;
            piece = input.sliced(i, consumed);
        }
        // Append whole tokens and keep room to close every retained link.
        const qsizetype closingLength = nextOpenLinks * closeLink.size();
        if (i + consumed > prefix.size() || out.size() + piece.size() + closingLength > maxNotificationBodyChars) {
            break;
        }
        out += piece;
        openLinks = nextOpenLinks;
        i += consumed;
    }
    for (; openLinks > 0; --openLinks) {
        out += closeLink;
    }
    return out;
}

QImage decodeNotificationImage(
    int width, int height, int rowStride, int bitsPerSample, int channels, const QByteArray& pixels)
{
    if (width <= 0 || height <= 0 || width > maxNotificationImageSide || height > maxNotificationImageSide
        || bitsPerSample != 8 || (channels != 3 && channels != 4)) {
        return {};
    }
    // QImage takes a stride of zero or less as "compute it", and would then
    // read rows the buffer doesn't have: a row must fit in its stride.
    const qsizetype rowBytes = qsizetype(width) * channels;
    if (qsizetype(rowStride) < rowBytes) {
        return {};
    }
    // The last row needs only its pixels, not the padding after them: that is
    // what libnotify sends (gdk_pixbuf_get_pixels_with_length). Both terms
    // fit in 64 bits: at most 2^31 × 4096 and 4096 × 4.
    if (pixels.size() < qsizetype(rowStride) * (height - 1) + rowBytes) {
        return {};
    }
    // Row by row, only each row's pixels: a QImage over the D-Bus bytes would
    // read the whole stride of the last row too, past the buffer's end.
    const QImage::Format format = channels == 4 ? QImage::Format_RGBA8888 : QImage::Format_RGB888;
    QImage image(width, height, format);
    if (image.isNull()) {
        return {}; // out of memory
    }
    for (int y = 0; y < height; ++y) {
        std::memcpy(image.scanLine(y), pixels.constData() + qsizetype(rowStride) * y, size_t(rowBytes));
    }
    // The center draws 28 logical pixels. Keep enough for the largest
    // scale accepted by Displays, even if a larger output is attached later.
    constexpr int iconPixels = 28 * 16;
    if (width > iconPixels || height > iconPixels) {
        return image.scaled(iconPixels, iconPixels, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    return image;
}

NotificationServer::NotificationServer(QObject* parent)
    : QAbstractListModel(parent)
{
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

void NotificationServer::invoke(uint id, const QString& action, QWindow* clicked)
{
    if (const int row = rowOf(id); row >= 0) {
        run(id, action, QString(m_items[size_t(row)].sender), clicked);
    }
}

void NotificationServer::run(uint id, const QString& action, const QString& sender, QWindow* clicked)
{
    if (sender.isEmpty() || !m_activator) {
        Q_EMIT ActionInvoked(id, action);
        close(id, Reason::Dismissed);
        return;
    }
    // The app hears of the action, then of the closing, once it can raise its
    // window.
    m_activator(sender, clicked, [self = QPointer(this), id, action, sender](const QString& token) {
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
    // It leaves the screen now, but after the activator: closing the last
    // popup hides their window, and the token needs its surface.
    close(id, Reason::Dismissed, false);
}

void NotificationServer::dismiss(uint id)
{
    close(id, Reason::Dismissed);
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
    return { QStringLiteral("body"), QStringLiteral("body-markup"), QStringLiteral("body-hyperlinks"),
        QStringLiteral("actions"), QStringLiteral("icon-static") };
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
    const int existing = replaces_id ? rowOf(replaces_id) : -1;
    // A replacement keeps its id, whether it is a popup or in the center:
    // the app closes or replaces it again by that id.
    const bool known = existing >= 0 || (replaces_id && historyRow(replaces_id) >= 0);
    const uint id = known ? replaces_id : m_nextId++;

    Notification n;
    n.id = id;
    n.appName = app_name;
    n.sender = calledFromDBus() ? message().service() : QString();
    n.icon = iconFor(id, app_icon, hints);
    // Bounded before anything keeps them (popup, center, replacements).
    n.summary = summary.left(maxNotificationSummaryChars);
    n.body = sanitizeNotificationBody(body);
    n.hasDefault = false;
    for (qsizetype i = 0; i + 1 < actions.size(); i += 2) {
        if (actions[i] == QLatin1String("default")) {
            n.hasDefault = true;
        } else {
            n.actions.append(QVariantMap { { QStringLiteral("key"), actions[i] }, { QStringLiteral("label"), actions[i + 1] } });
        }
    }
    n.critical = hints.value(QStringLiteral("urgency")).toInt() == 2;
    n.transient = hints.value(QStringLiteral("transient")).toBool();
    // Vela's own hint: a critical notification that still expires (it passes
    // Do not disturb, but doesn't stay on screen until dismissed).
    const bool expires = hints.value(QStringLiteral("x-vela-expires")).toBool();

    // Already in the notification center (replaced): updated there.
    if (const int old = replaces_id ? historyRow(replaces_id) : -1; old >= 0 && existing < 0) {
        NotificationHistory::Item& item = m_history.m_items[size_t(old)];
        item.icon = n.icon;
        item.summary = n.summary;
        item.body = n.body;
        item.actions = n.actions;
        item.hasDefault = n.hasDefault;
        item.time = QDateTime::currentDateTime();
        item.sender = n.sender;
        Q_EMIT m_history.dataChanged(m_history.index(old), m_history.index(old));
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
            Q_EMIT countChanged();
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
    return id;
}

void NotificationServer::CloseNotification(uint id)
{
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
    }
    Q_EMIT silencedChanged();
}

void NotificationServer::invokeFromHistory(uint id, const QString& action, QWindow* clicked)
{
    if (const int row = historyRow(id); row >= 0) {
        run(id, action, QString(m_history.m_items[size_t(row)].sender), clicked);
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
