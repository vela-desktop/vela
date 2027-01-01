// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QDBusArgument>
#include <QJsonObject>
#include <QStringList>
#include <QVariantMap>

#include <optional>

namespace vela::portal {

// org.freedesktop.impl.portal.FileChooser wire types.
struct Rule {
    uint kind = 0;
    QString value;
    bool operator==(const Rule&) const = default;
};
struct Filter {
    QString name;
    QList<Rule> rules;
    bool operator==(const Filter&) const = default;
};
struct Pair {
    QString id;
    QString value;
    bool operator==(const Pair&) const = default;
};
struct Choice {
    QString id;
    QString label;
    QList<Pair> items;
    QString initial;
    bool operator==(const Choice&) const = default;
};

QDBusArgument& operator<<(QDBusArgument& out, const Rule& rule);
const QDBusArgument& operator>>(const QDBusArgument& in, Rule& rule);
QDBusArgument& operator<<(QDBusArgument& out, const Filter& filter);
const QDBusArgument& operator>>(const QDBusArgument& in, Filter& filter);
QDBusArgument& operator<<(QDBusArgument& out, const Pair& pair);
const QDBusArgument& operator>>(const QDBusArgument& in, Pair& pair);
QDBusArgument& operator<<(QDBusArgument& out, const Choice& choice);
const QDBusArgument& operator>>(const QDBusArgument& in, Choice& choice);

void registerTypes();

// Keep the exact filters and identifiers at the D-Bus boundary. The UI
// selects entries by index, including when display names coincide.
class Options {
public:
    static std::optional<Options> parse(const QString& method, const QString& app, const QString& parent,
        const QString& title, const QVariantMap& options);
    const QJsonObject& request() const { return m_request; }
    std::optional<QVariantMap> result(const QJsonObject& response) const;

private:
    QJsonObject m_request;
    QList<Filter> m_filters;
    QList<Choice> m_choices;
};

} // namespace vela::portal
