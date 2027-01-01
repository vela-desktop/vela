// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "controlsregistration.h"

#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QSaveFile>

namespace vela::test {

// Each switch writes into quickTestMain's temporary home. The rest of
// the suite must see the exact theme and motion settings it started with.
class Look : public QObject {
    Q_OBJECT

public:
    Look()
    {
        QFile conf(m_home + QStringLiteral("/vela/vela.conf"));
        if (conf.open(QIODevice::ReadOnly)) {
            m_config = conf.readAll();
        }
    }

    Q_INVOKABLE bool setTouchTolerance(int pixels)
    {
        if (m_config.isEmpty()
            || !write(QStringLiteral("/vela/vela.conf"),
                m_config + "\ntouch-tolerance=" + QByteArray::number(pixels) + "\n")) {
            return false;
        }
        StyleForeign::instance->watchAndReload();
        return true;
    }

    Q_INVOKABLE bool apply(const QString& tokens)
    {
        if (m_config.isEmpty() || !QDir().mkpath(m_home + QStringLiteral("/vela/themes"))) {
            return false;
        }
        const QString kde = QStringLiteral("/kdeglobals");
        if (tokens.isEmpty()) {
            if (m_family && !QFile::remove(m_home + kde)) {
                return false;
            }
            m_family = false;
        } else {
            if (!write(QStringLiteral("/vela/themes/live.conf"), tokens.toUtf8())) {
                return false;
            }
            if (!m_family) {
                const auto families = QFontDatabase::families();
                for (const auto& family : families) {
                    if (family != QGuiApplication::font().family()) {
                        m_family = write(kde, "[General]\nfont=" + QFont(family, 11).toString().toUtf8() + "\n");
                        break;
                    }
                }
            }
        }
        if (!write(QStringLiteral("/vela/vela.conf"), tokens.isEmpty() ? m_config : m_config + "theme=live\n")) {
            return false;
        }
        StyleForeign::instance->watchAndReload();
        return true;
    }

private:
    bool write(const QString& path, const QByteArray& data)
    {
        QSaveFile file(m_home + path);
        return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
    }
    const QString m_home = qEnvironmentVariable("XDG_CONFIG_HOME");
    QByteArray m_config;
    bool m_family = false;
};

} // namespace vela::test
