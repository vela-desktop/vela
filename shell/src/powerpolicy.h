// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QByteArray>
#include <QMap>
#include <QString>

// Only the on-disk version opts into automation. The legacy screen value
// may be fractional. Round up only when exporting to a millisecond timer.
struct PowerPolicy {
    enum Source { Unknown, Battery, External, Desktop };
    struct Times {
        double screen = 10;
        double suspend = 0;
        bool operator==(const Times&) const = default;
    };
    Times battery, external, desktop;
    Times batteryDefaults, externalDefaults;
    bool lock = true;
    bool adopted = false;
    bool offered = true; // the laptop defaults, in Settings
    bool valid = true;
    bool marked = false;

    Times forSource(Source source) const;
    static int milliseconds(double minutes);
    static PowerPolicy parse(const QByteArray& bytes);
    static QString path();
    static PowerPolicy load(bool* shellError = nullptr);
    // An edit runs under the file lock against a fresh copy. A stale
    // Settings view cannot replace a newer preference.
    bool edit(const QString& key, int value, PowerPolicy* written = nullptr) const;
    bool operator==(const PowerPolicy&) const = default;
};
