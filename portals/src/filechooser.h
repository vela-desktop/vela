// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QDBusAbstractAdaptor>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusServiceWatcher>
#include <QSet>

namespace vela::portal {

class Request;

class FileChooser final : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.impl.portal.FileChooser")

public:
    FileChooser(QObject* root, const QDBusConnection& bus, const QString& files);
    bool registerRequests();

public slots:
    uint OpenFile(const QDBusObjectPath& handle, const QString& appId, const QString& parent, const QString& title,
        const QVariantMap& options, const QDBusMessage& call, QVariantMap& results);
    uint SaveFile(const QDBusObjectPath& handle, const QString& appId, const QString& parent, const QString& title,
        const QVariantMap& options, const QDBusMessage& call, QVariantMap& results);
    uint SaveFiles(const QDBusObjectPath& handle, const QString& appId, const QString& parent, const QString& title,
        const QVariantMap& options, const QDBusMessage& call, QVariantMap& results);

private:
    class Handles;
    Request* find(const QString& path) const;
    uint begin(const QDBusObjectPath& handle, const QString& app, const QString& parent, const QString& title,
        const QVariantMap& options, const QDBusMessage& call);
    QDBusConnection m_bus;
    const QString m_files;
    QDBusServiceWatcher m_frontend;
    QString m_owner;
    QSet<Request*> m_active;
};

} // namespace vela::portal
