// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dbusmenu.h"

#include <QDBusVariant>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QKeySequence>
#include <QUrl>

namespace dbusmenu {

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
QString plainLabel(QString label)
{
    label.replace(QLatin1String("__"), QStringLiteral("\x01"));
    label.remove(QLatin1Char('_'));
    label.replace(QStringLiteral("\x01"), QStringLiteral("_"));
    return label;
}

QString accessLabel(const QString& label)
{
    QString text;
    for (qsizetype i = 0; i < label.size(); ++i) {
        const QChar c = label.at(i);
        if (c == u'&') {
            text += QStringLiteral("&&");
        } else if (c != u'_') {
            text += c;
        } else if (i + 1 < label.size() && label.at(i + 1) == u'_') {
            text += u'_';
            ++i;
        } else if (i + 1 < label.size()) {
            text += u'&';
        }
    }
    return text;
}

uint accessKey(const QString& label)
{
    for (qsizetype i = 0; i + 1 < label.size(); ++i) {
        if (label.at(i) != u'_') {
            continue;
        }
        if (label.at(i + 1) == u'_') {
            ++i;
            continue;
        }
        const QList<uint> key = label.sliced(i + 1, 1).toLower().toUcs4();
        return key.size() == 1 && !label.at(i + 1).isSurrogate() ? key.first() : 0;
    }
    return 0;
}

// The "shortcut" property, aas: [["Control", "S"]].
static QString shortcut(const QVariant& value)
{
    if (!value.canConvert<QDBusArgument>()) {
        return {};
    }
    const QDBusArgument argument = value.value<QDBusArgument>();
    if (argument.currentSignature() != QLatin1String("aas")) {
        return {};
    }
    QStringList presses;
    argument.beginArray();
    while (!argument.atEnd()) {
        QStringList keys;
        argument >> keys;
        for (QString& key : keys) {
            key = key == QLatin1String("Control") ? QStringLiteral("Ctrl")
                : key == QLatin1String("Super")   ? QStringLiteral("Meta")
                : key == QLatin1String("plus")    ? QStringLiteral("+")
                : key == QLatin1String("minus")   ? QStringLiteral("-")
                                                  : key;
        }
        presses.append(keys.join(u'+'));
    }
    argument.endArray();
    QString text = QKeySequence::fromString(presses.join(QStringLiteral(", ")), QKeySequence::PortableText)
                       .toString(QKeySequence::NativeText);
    return text.replace(QLatin1String("Meta"), QLatin1String("Super"));
}

static QVariantMap parse(const QDBusArgument& argument, int levels, int& left)
{
    if (argument.currentSignature() != QLatin1String("(ia{sv}av)")) {
        return {};
    }
    int id = 0;
    QVariantMap properties;
    QVariantList children;
    bool cut = false;
    argument.beginStructure();
    argument >> id >> properties;
    argument.beginArray();
    while (!argument.atEnd()) {
        QDBusVariant child;
        argument >> child;
        if (levels == 0 || left == 0) {
            cut = true;
            continue;
        }
        if (!child.variant().canConvert<QDBusArgument>()) {
            continue;
        }
        --left;
        const QVariantMap entry = parse(child.variant().value<QDBusArgument>(), levels - 1, left);
        if (!entry.isEmpty()) {
            children.append(entry);
        }
    }
    argument.endArray();
    argument.endStructure();

    if (!properties.value(QStringLiteral("visible"), true).toBool()) {
        return {};
    }
    const QString label = properties.value(QStringLiteral("label")).toString().left(512);
    // A submenu whose entries were too many is no command.
    cut = cut && children.isEmpty();
    const QString toggle = properties.value(QStringLiteral("toggle-type")).toString();
    return {
        { QStringLiteral("id"), id },
        { QStringLiteral("label"), plainLabel(label) },
        { QStringLiteral("text"), accessLabel(label) },
        { QStringLiteral("accessKey"), accessKey(label) },
        { QStringLiteral("enabled"), !cut && properties.value(QStringLiteral("enabled"), true).toBool() },
        { QStringLiteral("separator"),
            properties.value(QStringLiteral("type")).toString() == QLatin1String("separator") },
        { QStringLiteral("checkable"), !toggle.isEmpty() },
        { QStringLiteral("radio"), toggle == QLatin1String("radio") },
        { QStringLiteral("checked"), properties.value(QStringLiteral("toggle-state")).toInt() == 1 },
        { QStringLiteral("icon"), iconSource(properties.value(QStringLiteral("icon-name")).toString(), {}) },
        { QStringLiteral("shortcut"), shortcut(properties.value(QStringLiteral("shortcut"))) },
        { QStringLiteral("submenu"),
            cut || !children.isEmpty()
                || properties.value(QStringLiteral("children-display")).toString() == QLatin1String("submenu") },
        { QStringLiteral("children"), children },
    };
}

QVariantMap parseEntry(const QDBusArgument& argument)
{
    int left = 4096;
    return parse(argument, 16, left);
}

} // namespace dbusmenu
