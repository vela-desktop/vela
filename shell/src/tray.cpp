// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tray.h"

#include "../../common/dbuscall.h"
#include "../../common/trayitem.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusServiceWatcher>
#include <QDBusVariant>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QUrl>
#include <QtDebug>
#include <QtEndian>

#include <optional>
#include <utility>
#include <unistd.h>

namespace {

const QString watcherService = QStringLiteral("org.kde.StatusNotifierWatcher");
const QString watcherPath = QStringLiteral("/StatusNotifierWatcher");
const QString itemInterface = QStringLiteral("org.kde.StatusNotifierItem");
const QString menuInterface = QStringLiteral("com.canonical.dbusmenu");

// IconPixmap and the like: a(iiay), ARGB32 in network order. The largest up to
// 64 pixels is taken (the tray draws 16-24, even at scale 2).
QImage decodePixmaps(const QVariant& value)
{
    if (!value.canConvert<QDBusArgument>()) {
        return {};
    }
    const QDBusArgument argument = value.value<QDBusArgument>();
    QImage best;
    argument.beginArray();
    while (!argument.atEnd()) {
        int width = 0;
        int height = 0;
        QByteArray bytes;
        argument.beginStructure();
        argument >> width >> height >> bytes;
        argument.endStructure();
        if (width <= 0 || height <= 0 || bytes.size() < qsizetype(width) * height * 4) {
            continue;
        }
        const bool better = best.isNull() || (width > best.width() && best.width() < 64)
            || (width <= 64 && best.width() > 64);
        if (!better) {
            continue;
        }
        QImage image(width, height, QImage::Format_ARGB32);
        const auto* source = reinterpret_cast<const quint32*>(bytes.constData());
        for (int y = 0; y < height; ++y) {
            auto* line = reinterpret_cast<quint32*>(image.scanLine(y));
            for (int x = 0; x < width; ++x) {
                line[x] = qFromBigEndian(source[y * width + x]);
            }
        }
        best = image;
    }
    argument.endArray();
    return best;
}

// An icon by name, looked up first in the directory the app gives
// (IconThemePath), then in the theme.
QString iconSource(const QString& name, const QString& themePath)
{
    if (name.isEmpty()) {
        return {};
    }
    if (name.startsWith(QLatin1Char('/'))) {
        return QUrl::fromLocalFile(name).toString();
    }
    if (!themePath.isEmpty()) {
        for (const char* extension : { ".svg", ".png" }) {
            const QString file = themePath + QLatin1Char('/') + name + QLatin1String(extension);
            if (QFileInfo::exists(file)) {
                return QUrl::fromLocalFile(file).toString();
            }
        }
        QDirIterator it(themePath, { name + QStringLiteral(".svg"), name + QStringLiteral(".png") }, QDir::Files,
            QDirIterator::Subdirectories);
        if (it.hasNext()) {
            return QUrl::fromLocalFile(it.next()).toString();
        }
    }
    return QStringLiteral("image://icon/") + QString::fromUtf8(QUrl::toPercentEncoding(name));
}

// Menu labels have "mnemonics" with an underscore.
QString menuLabel(QString label)
{
    label.replace(QLatin1String("__"), QStringLiteral("\x01"));
    label.remove(QLatin1Char('_'));
    label.replace(QStringLiteral("\x01"), QStringLiteral("_"));
    return label;
}

// A com.canonical.dbusmenu entry: (ia{sv}av), recursive.
QVariantMap parseMenuEntry(const QDBusArgument& argument)
{
    int id = 0;
    QVariantMap properties;
    QVariantList children;
    argument.beginStructure();
    argument >> id >> properties;
    argument.beginArray();
    while (!argument.atEnd()) {
        QDBusVariant child;
        argument >> child;
        const QVariantMap entry = parseMenuEntry(child.variant().value<QDBusArgument>());
        if (!entry.isEmpty()) {
            children.append(entry);
        }
    }
    argument.endArray();
    argument.endStructure();

    if (!properties.value(QStringLiteral("visible"), true).toBool()) {
        return {};
    }
    const QString toggle = properties.value(QStringLiteral("toggle-type")).toString();
    return {
        { QStringLiteral("id"), id },
        { QStringLiteral("label"), menuLabel(properties.value(QStringLiteral("label")).toString()) },
        { QStringLiteral("enabled"), properties.value(QStringLiteral("enabled"), true).toBool() },
        { QStringLiteral("separator"), properties.value(QStringLiteral("type")).toString() == QLatin1String("separator") },
        { QStringLiteral("checkable"), !toggle.isEmpty() },
        { QStringLiteral("radio"), toggle == QLatin1String("radio") },
        { QStringLiteral("checked"), properties.value(QStringLiteral("toggle-state")).toInt() == 1 },
        { QStringLiteral("icon"), iconSource(properties.value(QStringLiteral("icon-name")).toString(), {}) },
        { QStringLiteral("children"), children },
    };
}

// Receives an icon's D-Bus signals (new icon, new status...).
class ItemSignals : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
public Q_SLOTS:
    void changed() { Q_EMIT refresh(); }
    void statusChanged(const QString&) { Q_EMIT refresh(); }
Q_SIGNALS:
    void refresh();
};

} // namespace

// ------------------------------------------------------------- registry --

StatusNotifierWatcher::StatusNotifierWatcher(QObject* parent)
    : QObject(parent)
    , m_owners(new QDBusServiceWatcher(this))
{
    m_owners->setConnection(QDBusConnection::sessionBus());
    m_owners->setWatchMode(QDBusServiceWatcher::WatchForUnregistration);
    connect(m_owners, &QDBusServiceWatcher::serviceUnregistered, this, [this](const QString& service) {
        m_owners->removeWatchedService(service);
        for (qsizetype i = m_items.size() - 1; i >= 0; --i) {
            if (m_items[i].section(QLatin1Char('/'), 0, 0) == service) {
                const QString address = m_items.takeAt(i);
                Q_EMIT StatusNotifierItemUnregistered(address);
            }
        }
    });
}

bool StatusNotifierWatcher::registerService()
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.registerObject(watcherPath, this,
            QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals
                | QDBusConnection::ExportAllProperties)) {
        return false;
    }
    if (!bus.registerService(watcherService)) {
        bus.unregisterObject(watcherPath);
        return false;
    }
    return true;
}

void StatusNotifierWatcher::RegisterStatusNotifierItem(const QString& service)
{
    // The app can give its bus name or only the object path (libappindicator):
    // the address is always "service/path".
    QString address;
    if (service.startsWith(QLatin1Char('/'))) {
        address = message().service() + service;
    } else if (service.contains(QLatin1Char('/'))) {
        address = service;
    } else {
        address = service + QStringLiteral("/StatusNotifierItem");
    }
    if (m_items.contains(address)) {
        return;
    }
    m_items.append(address);
    m_owners->addWatchedService(address.section(QLatin1Char('/'), 0, 0));
    Q_EMIT StatusNotifierItemRegistered(address);
}

void StatusNotifierWatcher::RegisterStatusNotifierHost(const QString&)
{
    Q_EMIT StatusNotifierHostRegistered();
}

// ---------------------------------------------------------------- icons --

struct TrayModel::Item {
    int id = 0; // this registration's: an app that comes back gets another
    QString address;
    QString service;
    QString path;
    QString title;
    QString key; // what the user's choice is saved by: Id, or the title
    QString status;
    QImage pixmap;
    QString icon; // source for Image
    QString menuPath;
    bool itemIsMenu = false;
    bool loaded = false;
    bool pending = false;
    bool refreshAgain = false;
    std::unique_ptr<ItemSignals> receiver;
};

TrayProjection::TrayProjection(QObject* parent)
    : ListDiff::Model(parent)
{
}

int TrayProjection::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : int(m_entries.size());
}

QVariant TrayProjection::data(const QModelIndex& index, int role) const
{
    if (role != Qt::UserRole || !index.isValid() || index.row() >= m_entries.size()) {
        return {};
    }
    return m_entries.at(index.row());
}

QHash<int, QByteArray> TrayProjection::roleNames() const
{
    return { { Qt::UserRole, "entry" } };
}

void TrayProjection::setEntries(const QVariantList& entries)
{
    QList<QVariantMap> next;
    QList<int> from;
    QList<int> to;
    for (const auto& entry : std::as_const(m_entries)) {
        from.append(entry.value(QStringLiteral("item")).toInt());
    }
    for (const auto& entry : entries) {
        const auto map = entry.toMap();
        to.append(map.value(QStringLiteral("item")).toInt());
        next.append(map);
    }
    QList<ListDiff::Step> steps;
    constexpr int maxSteps = 64;
    if (!ListDiff::plan(from, to, steps, maxSteps)) {
        beginResetModel();
        m_entries = next;
        endResetModel();
    } else {
        applySteps(m_entries, steps, next);
    }
    m_rows.clear();
    for (int row = 0; row < next.size(); ++row) {
        m_rows.insert(to.at(row), row);
        updateEntry(next.at(row));
    }
}

void TrayProjection::updateEntry(const QVariantMap& entry)
{
    const int row = m_rows.value(entry.value(QStringLiteral("item")).toInt(), -1);
    if (row >= 0 && m_entries.at(row) != entry) {
        m_entries[row] = entry;
        Q_EMIT dataChanged(index(row), index(row), { Qt::UserRole });
    }
}

TrayModel::TrayModel(QObject* parent)
    : QAbstractListModel(parent)
{
    connect(this, &QAbstractItemModel::rowsRemoved, this, &TrayModel::placementsChanged);
    connect(this, &TrayModel::placementsChanged, this, &TrayModel::entriesChanged);
    connect(this, &TrayModel::presentationChanged, this, &TrayModel::entriesChanged);
}

QObject* TrayModel::createProjection(QObject* owner)
{
    auto* projection = new TrayProjection(owner);
    connect(this, &TrayModel::presentationChanged, projection, &TrayProjection::updateEntry);
    return projection;
}

QVariantMap TrayModel::entryAt(int row) const
{
    const Item* item = itemAt(row);
    if (!item || !item->loaded || item->icon.isEmpty()) {
        return {};
    }
    return {
        { QStringLiteral("row"), row },
        { QStringLiteral("item"), item->id },
        { QStringLiteral("icon"), item->icon },
        { QStringLiteral("title"), item->title },
        { QStringLiteral("key"), item->key },
        { QStringLiteral("attention"), item->status == QLatin1String("NeedsAttention") },
        { QStringLiteral("passive"), item->status == QLatin1String("Passive") },
    };
}

QVariantList TrayModel::entries() const
{
    QVariantList result;
    for (int row = 0; row < rowCount(); ++row) {
        const auto entry = entryAt(row);
        if (!entry.isEmpty()) {
            result.append(entry);
        }
    }
    return result;
}

QVariantList TrayModel::placements() const
{
    QVariantList result;
    for (int row = 0; row < rowCount(); ++row) {
        auto entry = entryAt(row);
        if (!entry.isEmpty()) {
            entry.remove(QStringLiteral("icon"));
            entry.remove(QStringLiteral("title"));
            result.append(entry);
        }
    }
    return result;
}

TrayModel::~TrayModel() = default;

void TrayModel::start()
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        return;
    }
    m_watcher = new StatusNotifierWatcher(this);
    if (m_watcher->registerService()) {
        connect(m_watcher, &StatusNotifierWatcher::StatusNotifierItemRegistered, this, &TrayModel::addItem);
        connect(m_watcher, &StatusNotifierWatcher::StatusNotifierItemUnregistered, this, &TrayModel::removeItem);
    } else {
        // The registry already exists (Plasma): we sign up as a host.
        delete m_watcher;
        m_watcher = nullptr;
        bus.connect(watcherService, watcherPath, watcherService, QStringLiteral("StatusNotifierItemRegistered"), this,
            SLOT(onItemRegistered(QString)));
        bus.connect(watcherService, watcherPath, watcherService, QStringLiteral("StatusNotifierItemUnregistered"),
            this, SLOT(onItemUnregistered(QString)));
        const auto add = [this](const std::optional<QVariant>& items) {
            const QStringList addresses = items.value_or(QVariant()).toStringList();
            for (const QString& address : addresses) {
                addItem(address);
            }
        };
        vela::dbus::get(bus, watcherService, watcherPath, watcherService,
            QStringLiteral("RegisteredStatusNotifierItems"), this, add);
    }
    const QString host = QStringLiteral("org.kde.StatusNotifierHost-%1").arg(getpid());
    bus.registerService(host);
    QDBusMessage hello = QDBusMessage::createMethodCall(watcherService, watcherPath, watcherService,
        QStringLiteral("RegisterStatusNotifierHost"));
    hello << host;
    bus.asyncCall(hello);
}

void TrayModel::addItem(const QString& address)
{
    for (const auto& item : m_items) {
        if (item->address == address) {
            return;
        }
    }
    auto item = std::make_unique<Item>();
    item->id = ++m_lastItem;
    item->address = address;
    const qsizetype slash = address.indexOf(QLatin1Char('/'));
    item->service = slash < 0 ? address : address.left(slash);
    item->path = slash < 0 ? QStringLiteral("/StatusNotifierItem") : address.mid(slash);
    item->receiver = std::make_unique<ItemSignals>();
    Item* raw = item.get();
    connect(item->receiver.get(), &ItemSignals::refresh, this, [this, raw] { refresh(raw); });
    QDBusConnection bus = QDBusConnection::sessionBus();
    for (const char* name : { "NewIcon", "NewAttentionIcon", "NewOverlayIcon", "NewTitle", "NewToolTip", "NewMenu" }) {
        bus.connect(item->service, item->path, itemInterface, QLatin1String(name), item->receiver.get(),
            SLOT(changed()));
    }
    bus.connect(item->service, item->path, itemInterface, QStringLiteral("NewStatus"), item->receiver.get(),
        SLOT(statusChanged(QString)));

    beginInsertRows({}, int(m_items.size()), int(m_items.size()));
    m_items.push_back(std::move(item));
    endInsertRows();
    refresh(raw);
}

void TrayModel::removeItem(const QString& address)
{
    for (size_t i = 0; i < m_items.size(); ++i) {
        if (m_items[i]->address == address) {
            beginRemoveRows({}, int(i), int(i));
            m_items.erase(m_items.begin() + qsizetype(i));
            endRemoveRows();
            return;
        }
    }
}

void TrayModel::refresh(Item* item)
{
    if (item->pending) {
        item->refreshAgain = true;
        return;
    }
    item->pending = true;
    const auto update = [this, id = item->id](const std::optional<QVariantMap>& answer) {
        Item* item = itemById(id);
        if (!item) {
            return;
        }
        item->pending = false;
        if (std::exchange(item->refreshAgain, false)) {
            refresh(item);
        }
        if (!answer) {
            return;
        }
        const int row = rowOf(item);
        const auto previous = entryAt(row);
        const QString oldTitle = item->title;
        const QString oldStatus = item->status;
        const QString oldIcon = item->icon;
        const QString oldKey = item->key;
        const QVariantMap& properties = *answer;
        item->status = properties.value(QStringLiteral("Status")).toString();
        item->title = vela::tray::tooltipTitle(properties.value(QStringLiteral("ToolTip")));
        if (item->title.isEmpty()) {
            item->title = properties.value(QStringLiteral("Title")).toString();
        }
        if (item->key.isEmpty() || vela::tray::hasId(properties)) {
            item->key = vela::tray::key(properties);
        }
        item->itemIsMenu = properties.value(QStringLiteral("ItemIsMenu")).toBool();
        item->menuPath = properties.value(QStringLiteral("Menu")).value<QDBusObjectPath>().path();

        // The icon: the "attention" one if the app asks for it; the theme
        // name, otherwise the image the app sends.
        const bool attention = item->status == QLatin1String("NeedsAttention");
        const QString themePath = properties.value(QStringLiteral("IconThemePath")).toString();
        QString name = properties.value(QLatin1String(attention ? "AttentionIconName" : "IconName")).toString();
        QImage image;
        if (name.isEmpty()) {
            image = decodePixmaps(properties.value(QLatin1String(attention ? "AttentionIconPixmap" : "IconPixmap")));
        }
        if (attention && name.isEmpty() && image.isNull()) {
            name = properties.value(QStringLiteral("IconName")).toString();
            if (name.isEmpty()) image = decodePixmaps(properties.value(QStringLiteral("IconPixmap")));
        }
        if (!name.isEmpty()) {
            item->pixmap = {};
            item->icon = iconSource(name, themePath);
        } else if (!image.isNull() && image != item->pixmap) {
            const QString key = QString::number(++m_serial);
            item->pixmap = std::move(image);
            item->icon = QStringLiteral("image://tray/") + key;
        }
        item->loaded = true;
        QList<int> roles;
        const bool statusChanged = item->status != oldStatus;
        if (item->title != oldTitle) roles << TitleRole;
        if (item->icon != oldIcon || statusChanged) roles << IconRole;
        if (statusChanged) roles << AttentionRole;
        if (!roles.isEmpty()) {
            Q_EMIT dataChanged(index(row), index(row), roles);
        }
        const auto current = entryAt(row);
        if (current != previous) {
            if (previous.isEmpty() || oldKey != item->key || statusChanged) {
                Q_EMIT placementsChanged();
            } else {
                Q_EMIT presentationChanged(current);
            }
        }
    };
    vela::dbus::getAll(QDBusConnection::sessionBus(), item->service, item->path, itemInterface, this, update);
}

QImage TrayModel::pixmap(const QString& key) const
{
    const QString url = QStringLiteral("image://tray/") + key;
    for (const auto& item : m_items) {
        if (item->icon == url) return item->pixmap;
    }
    return {};
}

int TrayModel::rowOf(const Item* item) const
{
    for (size_t i = 0; i < m_items.size(); ++i) {
        if (m_items[i].get() == item) {
            return int(i);
        }
    }
    return -1;
}

TrayModel::Item* TrayModel::itemAt(int row) const
{
    return row >= 0 && row < int(m_items.size()) ? m_items[size_t(row)].get() : nullptr;
}

TrayModel::Item* TrayModel::itemById(int id) const
{
    for (const auto& item : m_items) {
        if (item->id == id) {
            return item.get();
        }
    }
    return nullptr;
}

int TrayModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : int(m_items.size());
}

QVariant TrayModel::data(const QModelIndex& index, int role) const
{
    const Item* item = itemAt(index.row());
    if (!item) {
        return {};
    }
    switch (role) {
    case IconRole:
        // Hidden until the icon's look is known, and "passive" ones (apps use
        // them to say "no need to show me now").
        return item->loaded && item->status != QLatin1String("Passive") ? item->icon : QString();
    case TitleRole: return item->title;
    case AttentionRole: return item->status == QLatin1String("NeedsAttention");
    }
    return {};
}

QHash<int, QByteArray> TrayModel::roleNames() const
{
    return { { IconRole, "icon" }, { TitleRole, "title" }, { AttentionRole, "attention" } };
}

// ------------------------------------------------------------ commands --

void TrayModel::activate(int row, int anchorX)
{
    Item* item = itemAt(row);
    if (!item) {
        return;
    }
    if (item->itemIsMenu) {
        requestMenu(row, anchorX);
        return;
    }
    const int req = ++m_menuRequest;
    QDBusMessage call = QDBusMessage::createMethodCall(item->service, item->path, itemInterface,
        QStringLiteral("Activate"));
    call << 0 << 0;
    vela::dbus::call(
        QDBusConnection::sessionBus(), call, this, [this, id = item->id, anchorX, req](const QDBusPendingCall& reply) {
            if (req != m_menuRequest) {
                return; // a newer menu or activation superseded this click
            }
            // Many apps (libappindicator, Electron) can't Activate: on click they
            // show the menu.
            if (reply.isError()) {
                for (size_t i = 0; i < m_items.size(); ++i) {
                    if (m_items[i]->id == id) {
                        requestMenu(int(i), anchorX);
                        return;
                    }
                }
            }
        });
}

void TrayModel::secondaryActivate(int row)
{
    if (Item* item = itemAt(row)) {
        QDBusMessage call = QDBusMessage::createMethodCall(item->service, item->path, itemInterface,
            QStringLiteral("SecondaryActivate"));
        call << 0 << 0;
        QDBusConnection::sessionBus().asyncCall(call);
    }
}

void TrayModel::scroll(int row, int delta)
{
    if (Item* item = itemAt(row)) {
        QDBusMessage call = QDBusMessage::createMethodCall(item->service, item->path, itemInterface,
            QStringLiteral("Scroll"));
        call << delta << QStringLiteral("vertical");
        QDBusConnection::sessionBus().asyncCall(call);
    }
}

void TrayModel::requestMenu(int row, int anchorX, bool always)
{
    Item* item = itemAt(row);
    if (!item) {
        return;
    }
    const int req = ++m_menuRequest;
    if (item->menuPath.isEmpty() || item->menuPath == QLatin1String("/")) {
        // No menu of the app's: a right click still gets the shell's entries.
        if (always) {
            Q_EMIT menuReady(item->id, anchorX, {});
        }
        return;
    }
    QDBusConnection bus = QDBusConnection::sessionBus();
    // Some apps fill the menu only when it's about to open.
    QDBusMessage about = QDBusMessage::createMethodCall(item->service, item->menuPath, menuInterface,
        QStringLiteral("AboutToShow"));
    about << 0;
    QDBusMessage layout = QDBusMessage::createMethodCall(item->service, item->menuPath, menuInterface,
        QStringLiteral("GetLayout"));
    layout << 0 << -1 << QStringList();
    const int id = item->id;
    const auto show = [this, id, req, anchorX, always](const QDBusPendingCall& call) {
        if (req != m_menuRequest || !itemById(id)) {
            return; // a newer menu was requested, or the app left while its menu loaded
        }
        const QDBusMessage reply = call.reply();
        QVariantList entries;
        if (reply.type() == QDBusMessage::ReplyMessage && reply.arguments().size() >= 2) {
            const QVariantMap root = parseMenuEntry(reply.arguments().at(1).value<QDBusArgument>());
            entries = root.value(QStringLiteral("children")).toList();
        }
        if (!entries.isEmpty() || always) {
            Q_EMIT menuReady(id, anchorX, entries);
        }
    };
    // An app that doesn't answer in time still gets asked for its menu.
    const auto fetch = [this, bus, layout, show](
                           const QDBusPendingCall&) { vela::dbus::call(bus, layout, this, show); };
    vela::dbus::call(bus, about, this, fetch, 200);
}

void TrayModel::activateMenuEntry(int id, int entryId)
{
    Item* item = itemById(id);
    if (!item || item->menuPath.isEmpty()) {
        return;
    }
    QDBusMessage event = QDBusMessage::createMethodCall(item->service, item->menuPath, menuInterface,
        QStringLiteral("Event"));
    event << entryId << QStringLiteral("clicked") << QVariant::fromValue(QDBusVariant(QVariant(0)))
          << uint(QDateTime::currentSecsSinceEpoch());
    QDBusConnection::sessionBus().asyncCall(event);
}

// ---------------------------------------------------------------- images --

QImage TrayImageProvider::requestImage(const QString& id, QSize* size, const QSize& requestedSize)
{
    const QImage image = m_tray->pixmap(id);
    if (size) {
        *size = image.size();
    }
    if (image.isNull() || !requestedSize.isValid()) {
        return image;
    }
    return image.scaled(requestedSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

#include "tray.moc"

#include "moc_tray.cpp"
