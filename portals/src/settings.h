// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "looksettings.h"

#include <QDBusAbstractAdaptor>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QFileSystemWatcher>
#include <QTimer>

namespace vela::portal {

struct Accent {
    double red;
    double green;
    double blue;
    bool operator==(const Accent&) const = default;
};

QDBusArgument& operator<<(QDBusArgument& out, const Accent& value);
const QDBusArgument& operator>>(const QDBusArgument& in, Accent& value);

using Namespaces = QMap<QString, QVariantMap>;

class Settings final : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.impl.portal.Settings")
    Q_PROPERTY(uint version READ version CONSTANT)

public:
    explicit Settings(QObject* root, const QDBusConnection& bus);
    uint version() const { return 1; }

public slots:
    vela::portal::Namespaces ReadAll(const QStringList& namespaces);
    QDBusVariant Read(const QString& name, const QString& key, const QDBusMessage& message);

signals:
    void SettingChanged(const QString& name, const QString& key, const QDBusVariant& value);

private:
    void refresh();
    QDBusConnection m_bus;
    QFileSystemWatcher m_files;
    QTimer m_timer;
    look::Settings m_look;
    QStringList m_sources;
    QVariantMap m_values;
};

} // namespace vela::portal
