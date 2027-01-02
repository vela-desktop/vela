// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "options.h"

#include "wire.h"

#include <QDBusMetaType>
#include <QFile>
#include <QJsonArray>
#include <QSet>

#include <utility>

namespace vela::portal {

QDBusArgument& operator<<(QDBusArgument& out, const Rule& rule)
{
    out.beginStructure();
    out << rule.kind << rule.value;
    out.endStructure();
    return out;
}

const QDBusArgument& operator>>(const QDBusArgument& in, Rule& rule)
{
    in.beginStructure();
    in >> rule.kind >> rule.value;
    in.endStructure();
    return in;
}

QDBusArgument& operator<<(QDBusArgument& out, const Filter& filter)
{
    out.beginStructure();
    out << filter.name << filter.rules;
    out.endStructure();
    return out;
}

const QDBusArgument& operator>>(const QDBusArgument& in, Filter& filter)
{
    in.beginStructure();
    in >> filter.name >> filter.rules;
    in.endStructure();
    return in;
}

QDBusArgument& operator<<(QDBusArgument& out, const Pair& pair)
{
    out.beginStructure();
    out << pair.id << pair.value;
    out.endStructure();
    return out;
}

const QDBusArgument& operator>>(const QDBusArgument& in, Pair& pair)
{
    in.beginStructure();
    in >> pair.id >> pair.value;
    in.endStructure();
    return in;
}

QDBusArgument& operator<<(QDBusArgument& out, const Choice& choice)
{
    out.beginStructure();
    out << choice.id << choice.label << choice.items << choice.initial;
    out.endStructure();
    return out;
}

const QDBusArgument& operator>>(const QDBusArgument& in, Choice& choice)
{
    in.beginStructure();
    in >> choice.id >> choice.label >> choice.items >> choice.initial;
    in.endStructure();
    return in;
}

void registerTypes()
{
    qDBusRegisterMetaType<Rule>();
    qDBusRegisterMetaType<QList<Rule>>();
    qDBusRegisterMetaType<Filter>();
    qDBusRegisterMetaType<QList<Filter>>();
    qDBusRegisterMetaType<Pair>();
    qDBusRegisterMetaType<QList<Pair>>();
    qDBusRegisterMetaType<Choice>();
    qDBusRegisterMetaType<QList<Choice>>();
    qDBusRegisterMetaType<QByteArrayList>();
}

namespace {

template <typename T> bool read(const QVariantMap& options, const QString& key, T& out)
{
    const auto value = options.constFind(key);
    if (value == options.cend()) {
        return true;
    }
    const QMetaType type = QMetaType::fromType<T>();
    if (value->metaType() == type) {
        out = value->value<T>();
        return true;
    }
    if (value->metaType() != QMetaType::fromType<QDBusArgument>()) {
        return false;
    }
    const auto argument = value->value<QDBusArgument>();
    if (argument.currentSignature() != QLatin1String(QDBusMetaType::typeToSignature(type))) {
        return false;
    }
    out = qdbus_cast<T>(argument);
    return true;
}

QByteArray pathBytes(QByteArray path)
{
    if (path.endsWith('\0')) {
        path.chop(1);
    }
    return path;
}

QString suggested(const QVariant& value)
{
    const auto path = pathBytes(value.toByteArray());
    return chooser::isAbsolute(path) ? chooser::localText(path) : QString();
}

std::optional<QJsonArray> choiceRows(QList<Choice>& choices)
{
    QSet<QString> ids;
    QJsonArray rows;
    for (auto& choice : choices) {
        if (choice.id.isEmpty() || choice.label.isEmpty() || ids.contains(choice.id)) {
            return {};
        }
        ids.insert(choice.id);
        const bool toggle = choice.items.isEmpty();
        if (toggle) {
            choice.items = { { QStringLiteral("false"), {} }, { QStringLiteral("true"), {} } };
        }
        QSet<QString> keys;
        QJsonArray labels;
        int initial = 0;
        for (const auto& pair : std::as_const(choice.items)) {
            if (pair.id.isEmpty() || keys.contains(pair.id) || (!toggle && pair.value.isEmpty())) {
                return {};
            }
            if (choice.initial == pair.id) {
                initial = int(labels.size());
            }
            keys.insert(pair.id);
            labels.append(pair.value);
        }
        rows.append(QJsonObject {
            { "label", choice.label }, { "toggle", toggle }, { "items", labels }, { "initial", initial } });
    }
    return rows;
}

} // namespace

std::optional<Options> Options::parse(
    const QString& method, const QString& app, const QString& parent, const QString& title, const QVariantMap& options)
{
    const bool open = method == QLatin1String("OpenFile");
    const bool save = method == QLatin1String("SaveFile");
    const bool batch = method == QLatin1String("SaveFiles");
    Options result;
    if ((!open && !save && !batch) || !read(options, "choices", result.m_choices) || result.m_choices.size() > 128) {
        return {};
    }
    const auto choices = choiceRows(result.m_choices);
    if (!choices) {
        return {};
    }

    int selected = -1;
    QJsonArray filters;
    if (!batch) {
        auto& all = result.m_filters;
        if (!read(options, "filters", all) || all.size() > 512) {
            return {};
        }
        if (options.contains("current_filter")) {
            Filter current;
            if (!read(options, "current_filter", current)) {
                return {};
            }
            if (all.isEmpty()) {
                all.append(current);
            }
            selected = int(all.indexOf(current));
        }
        if (selected < 0 && !all.isEmpty()) {
            selected = 0;
        }
        for (const auto& filter : std::as_const(all)) {
            QJsonArray globs, types;
            for (const auto& rule : filter.rules) {
                if (rule.kind > 1 || rule.value.isEmpty()) {
                    return {};
                }
                (rule.kind == 0 ? globs : types).append(rule.value);
            }
            filters.append(QJsonObject { { "name", filter.name }, { "globs", globs }, { "types", types } });
        }
    }

    QJsonArray names;
    if (batch) {
        QByteArrayList files;
        if (!read(options, "files", files) || files.isEmpty()) {
            return {};
        }
        for (const auto& file : std::as_const(files)) {
            const auto bytes = pathBytes(file);
            if (!chooser::isName(bytes)) {
                return {};
            }
            names.append(QString::fromLatin1(bytes.toBase64()));
        }
    }

    const QString name = save ? options.value("current_name").toString() : QString();
    result.m_request = {
        { "method", method },
        { "app", app },
        { "parent", parent },
        { "title", title },
        { "accept", options.value("accept_label").toString() },
        { "modal", options.value("modal", true).toBool() },
        { "multiple", open && options.value("multiple").toBool() },
        { "directory", batch || (open && options.value("directory").toBool()) },
        { "folder", suggested(options.value("current_folder")) },
        { "file", save ? suggested(options.value("current_file")) : QString() },
        { "name", chooser::isName(QFile::encodeName(name)) ? name : QString() },
        { "files", names },
        { "choices", *choices },
        { "filters", filters },
        { "filter", selected },
    };
    return result;
}

std::optional<QVariantMap> Options::result(const QJsonObject& response) const
{
    const QJsonArray paths = response["paths"].toArray();
    const auto batch = m_request["files"].toArray();
    if (paths.isEmpty()
        || (batch.isEmpty() ? !m_request["multiple"].toBool() && paths.size() != 1 : paths.size() != batch.size())) {
        return {};
    }
    QSet<QByteArray> unique;
    QStringList uris;
    for (const auto& path : paths) {
        const auto bytes = chooser::unbase64(path.toString());
        if (!chooser::isAbsolute(bytes) || unique.contains(bytes)) {
            return {};
        }
        unique.insert(bytes);
        uris.append(QStringLiteral("file://") + QString::fromLatin1(bytes.toPercentEncoding("/")));
    }
    QVariantMap results { { QStringLiteral("uris"), uris } };
    if (!m_filters.isEmpty()) {
        const auto index = response["filter"].toInt(-1);
        if (index < 0 || index >= m_filters.size()) {
            return {};
        }
        results.insert(QStringLiteral("current_filter"), QVariant::fromValue(m_filters[index]));
    }

    const auto answers = response["choices"].toArray();
    if (answers.size() != m_choices.size()) {
        return {};
    }
    if (!answers.isEmpty()) {
        QList<Pair> choices;
        for (int i = 0; i < answers.size(); ++i) {
            const auto& choice = m_choices[i];
            const int index = answers[i].toInt(-1);
            if (index < 0 || index >= choice.items.size()) {
                return {};
            }
            choices.append({ choice.id, choice.items[index].id });
        }
        results.insert(QStringLiteral("choices"), QVariant::fromValue(choices));
    }
    if (m_request["method"] == QLatin1String("OpenFile")) {
        results.insert(QStringLiteral("writable"), response["writable"].toBool());
    }
    return results;
}

} // namespace vela::portal
