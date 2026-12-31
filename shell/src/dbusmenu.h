// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Menus apps export on D-Bus (com.canonical.dbusmenu): the notification area's
// (tray.h) and the menu bars (appmenus.h).

#include <QDBusArgument>
#include <QString>
#include <QVariantMap>

namespace dbusmenu {

extern const QString interface;

// An icon by name, looked up first in the directory the app gives, if any, then
// in the theme: a source for Image.
QString iconSource(const QString& name, const QString& themePath);

// A label has its access key after an underscore ("_File"; "__" is a real one):
// as Vela's menus write it ("&File"), and the key itself in lowercase, 0
// without one.
QString accessLabel(const QString& label);
uint accessKey(const QString& label);

// An entry and what is under it, (ia{sv}av): { id, label (plain), text (with
// "&"), accessKey, enabled, separator, checkable, radio, checked, icon, shortcut, submenu,
// children }. Empty for one that isn't visible.
QVariantMap parseEntry(const QDBusArgument& argument);

} // namespace dbusmenu
