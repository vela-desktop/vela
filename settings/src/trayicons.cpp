// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "trayicons.h"

#include "../../common/dbusproperties.h"
#include "../../common/trayitem.h"

#include <QDBusConnection>
#include <QDBusServiceWatcher>

#include <memory>
#include <optional>

namespace {

const QString watcherService = QStringLiteral("org.kde.StatusNotifierWatcher");
const QString watcherPath = QStringLiteral("/StatusNotifierWatcher");
const QString itemInterface = QStringLiteral("org.kde.StatusNotifierItem");

} // namespace

TrayIcons::TrayIcons(QObject* parent, bool startNow)
    : QObject(parent)
{
    if (startNow) {
        ensureStarted();
    }
}

void TrayIcons::ensureStarted()
{
    if (m_started) {
        return;
    }
    m_started = true;
    QDBusConnection bus = QDBusConnection::sessionBus();
    bus.connect(watcherService, watcherPath, watcherService, QStringLiteral("StatusNotifierItemRegistered"), this,
        SLOT(onRegistered(QString)));
    bus.connect(watcherService, watcherPath, watcherService, QStringLiteral("StatusNotifierItemUnregistered"), this,
        SLOT(onRegistered(QString)));
    // The shell restarting: its new watcher knows only the apps still
    // running, and none while it is away.
    auto* owner = new QDBusServiceWatcher(watcherService, bus, QDBusServiceWatcher::WatchForOwnerChange, this);
    connect(owner, &QDBusServiceWatcher::serviceOwnerChanged, this, &TrayIcons::refresh);
    refresh();
}

void TrayIcons::onRegistered(const QString& address)
{
    Q_UNUSED(address)
    refresh();
}

void TrayIcons::refresh()
{
    // Each refresh starts over; the answers of an older one are dropped.
    const int generation = ++m_generation;
    const auto read = [this, generation](const std::optional<QVariant>& registered) {
        if (generation != m_generation) {
            return;
        }
        const QStringList addresses = registered.value_or(QVariant()).toStringList();
        auto found = std::make_shared<QList<QVariantMap>>();
        found->resize(addresses.size());
        auto pending = std::make_shared<qsizetype>(addresses.size());
        const auto finish = [this, generation, found] {
            if (generation != m_generation) {
                return;
            }
            QVariantList items;
            QStringList keys;
            for (const QVariantMap& item : std::as_const(*found)) {
                const QString key = item.value(QStringLiteral("key")).toString();
                if (!key.isEmpty() && !keys.contains(key)) {
                    keys.append(key);
                    items.append(item);
                }
            }
            if (items != m_items) {
                m_items = items;
                emit itemsChanged();
            }
        };
        if (addresses.isEmpty()) {
            finish();
            return;
        }
        for (qsizetype i = 0; i < addresses.size(); ++i) {
            const QString& address = addresses.at(i);
            const qsizetype slash = address.indexOf(QLatin1Char('/'));
            const QString service = slash < 0 ? address : address.left(slash);
            const QString path = slash < 0 ? QStringLiteral("/StatusNotifierItem") : address.mid(slash);
            vela::dbus::getAll(QDBusConnection::sessionBus(), service, path, itemInterface, this,
                [i, found, pending, finish](const std::optional<QVariantMap>& properties) {
                    if (properties) {
                        const QString icon = properties->value(QStringLiteral("IconName")).toString();
                        (*found)[i] = QVariantMap {
                            { QStringLiteral("key"), vela::tray::key(*properties) },
                            { QStringLiteral("title"), vela::tray::title(*properties) },
                            { QStringLiteral("icon"),
                                icon.isEmpty() ? QStringLiteral("application-x-executable") : icon },
                        };
                    }
                    if (--*pending == 0) {
                        finish();
                    }
                });
        }
    };
    vela::dbus::get(QDBusConnection::sessionBus(), watcherService, watcherPath, watcherService,
        QStringLiteral("RegisteredStatusNotifierItems"), this, read);
}

#include "moc_trayicons.cpp"
