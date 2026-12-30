// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QString>

// Neither a client's app_id nor its icon name can supply a file path,
// resource URL or list of alternatives to the shell's icon provider.
inline QString windowThemeName(const QString& name)
{
    if (name.contains(u'/') || name.contains(u'\\') || name.contains(u'|') || name.contains(u':')
        || name == QLatin1String(".") || name == QLatin1String("..") || name.contains(QChar::Null)) {
        return {};
    }
    return name;
}
