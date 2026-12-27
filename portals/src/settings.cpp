// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "settings.h"

#include <QDBusMetaType>
#include <QSettings>

#include <algorithm>
#include <utility>

namespace vela::portal {

namespace {
using ButtonPlacement = std::pair<QStringList, QStringList>;
constexpr QLatin1StringView appearance("org.freedesktop.appearance");

bool matches(const QString& pattern)
{
    if (pattern.isEmpty() || pattern == QLatin1String("*") || pattern == appearance) {
        return true;
    }
    return pattern.endsWith(QLatin1String(".*")) && appearance.startsWith(QStringView(pattern).chopped(1));
}

QVariantMap values(const look::Settings& look)
{
    const QColor color =
        accent::effectiveAccent(look.theme, look.light, look.accentSource, look.chosenAccent, look.wallpaperColor)
            .color.toRgb();
    return {
        { QStringLiteral("color-scheme"), look.light ? 2u : 1u },
        { QStringLiteral("accent-color"), QVariant::fromValue(Accent { color.redF(), color.greenF(), color.blueF() }) },
        // Match button_parts and layout_buttons in the compositor.
        { QStringLiteral("button-placement"),
            QVariant::fromValue(ButtonPlacement {
                {}, { QStringLiteral("minimize"), QStringLiteral("maximize"), QStringLiteral("close") } }) },
        { QStringLiteral("contrast"), 0u }, // Vela has no independent increased-contrast preference.
        { QStringLiteral("reduced-motion"), look.animationEffects ? 0u : 1u },
    };
}
} // namespace

QDBusArgument& operator<<(QDBusArgument& out, const Accent& value)
{
    out.beginStructure();
    out << value.red << value.green << value.blue;
    out.endStructure();
    return out;
}

const QDBusArgument& operator>>(const QDBusArgument& in, Accent& value)
{
    in.beginStructure();
    in >> value.red >> value.green >> value.blue;
    in.endStructure();
    return in;
}

Settings::Settings(QObject* root, const QDBusConnection& bus)
    : QDBusAbstractAdaptor(root)
    , m_bus(bus)
{
    qDBusRegisterMetaType<Accent>();
    qDBusRegisterMetaType<ButtonPlacement>();
    qDBusRegisterMetaType<Namespaces>();
    m_timer.setSingleShot(true);
    m_timer.setInterval(100);
    connect(&m_files, &QFileSystemWatcher::fileChanged, &m_timer, qOverload<>(&QTimer::start));
    connect(&m_files, &QFileSystemWatcher::directoryChanged, &m_timer, qOverload<>(&QTimer::start));
    connect(&m_timer, &QTimer::timeout, this, &Settings::refresh);
    refresh();
}

void Settings::refresh()
{
    look::watch(m_files, m_sources);
    QSettings preferences(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
    preferences.sync();
    look::Settings next;
    const auto sources = next.read(preferences, false, m_look).watchedFiles;
    if (sources != m_sources) {
        m_sources = sources;
        look::watch(m_files, sources);
        // Read after installing new watches too, in case the new theme
        // was replaced between resolution and subscription.
        m_timer.start();
    }
    m_look = std::move(next);
    const QVariantMap before = std::exchange(m_values, values(m_look));
    if (before.isEmpty()) {
        return;
    }
    for (auto it = m_values.cbegin(); it != m_values.cend(); ++it) {
        if (before.value(it.key()) != it.value()) {
            emit SettingChanged(appearance, it.key(), QDBusVariant(it.value()));
        }
    }
}

Namespaces Settings::ReadAll(const QStringList& namespaces)
{
    if (namespaces.isEmpty() || std::any_of(namespaces.cbegin(), namespaces.cend(), matches)) {
        return { { appearance, m_values } };
    }
    return {};
}

QDBusVariant Settings::Read(const QString& name, const QString& key, const QDBusMessage& message)
{
    const auto value = m_values.constFind(key);
    if (name != appearance || value == m_values.cend()) {
        message.setDelayedReply(true);
        m_bus.send(message.createErrorReply(
            QStringLiteral("org.freedesktop.portal.Error.NotFound"), QStringLiteral("Unknown setting")));
        return {};
    }
    return QDBusVariant(*value);
}

} // namespace vela::portal
