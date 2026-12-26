// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "powerpolicy.h"
#include "../../common/configlock.h"
#include "../../common/privatefile.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSettings>
#include <QStandardPaths>

#include <cmath>
#include <climits>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

using Entries = QMap<QByteArray, QByteArray>;
constexpr int fileLimit = 1024 * 1024;

// The compositor skips lines without a value (a section, an indented
// comment), and so does this. Only a power key cut short, as a partial
// write leaves it, means that a setting may be missing.
bool truncated(const QByteArray& line)
{
    const auto text = line.trimmed();
    if (text.size() < 2) return false;
    for (const QByteArrayView key : { "power-defaults", "power-offer", "screen-off-battery", "screen-off-ac",
             "suspend-battery", "suspend-ac", "lock-on-idle", "spegni-schermo", "blocca" }) {
        if (key.startsWith(text)) return true;
    }
    return false;
}

Entries entries(const QByteArray& bytes, bool* valid = nullptr)
{
    Entries result;
    const auto lines = bytes.split('\n');
    for (const auto& line : lines) {
        const auto eq = line.indexOf('=');
        if (line.startsWith('#') || line.trimmed().isEmpty()) continue;
        if (eq <= 0) {
            if (valid && truncated(line)) *valid = false;
            continue;
        }
        auto key = line.left(eq);
        if (key == "spegni-schermo") key = "screen-off";
        if (key == "blocca") key = "lock-on-idle";
        result.insert(key, line.mid(eq + 1).trimmed());
    }
    return result;
}

bool readFile(QByteArray& data)
{
    const auto path = QFile::encodeName(PowerPolicy::path());
    const int fd = ::open(path.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT;
    struct stat status { };
    QFile file;
    if (::fstat(fd, &status) != 0 || !S_ISREG(status.st_mode)
        || !file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        ::close(fd);
        return false;
    }
    data = file.read(fileLimit + 1);
    return file.error() == QFile::NoError && data.size() <= fileLimit && data.size() == status.st_size
        && !data.contains('\0');
}

bool shellSettingsValid()
{
    QSettings settings(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
    const auto path = QFile::encodeName(settings.fileName());
    struct stat status { };
    if (::stat(path.constData(), &status) == 0 ? !S_ISREG(status.st_mode) : errno != ENOENT) return false;
    settings.sync();
    return settings.status() == QSettings::NoError;
}

void set(QList<QByteArray>& lines, const QByteArray& name, const QByteArray& value)
{
    const QByteArray prefix = name + '=';
    for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
        if (it->startsWith(prefix) || (name == "screen-off" && it->startsWith("spegni-schermo="))
            || (name == "lock-on-idle" && it->startsWith("blocca="))) {
            *it = prefix + value;
            return;
        }
    }
    lines.append(prefix + value);
}

} // namespace

PowerPolicy::Times PowerPolicy::forSource(Source source) const
{
    if (source == Battery) return battery;
    if (source == External) return external;
    if (source == Desktop) return desktop;
    return { desktop.screen, 0 };
}

int PowerPolicy::milliseconds(double minutes)
{
    return minutes > 0 && minutes <= INT_MAX / 60000.0 ? int(std::ceil(minutes * 60000)) : 0;
}

PowerPolicy PowerPolicy::parse(const QByteArray& bytes)
{
    PowerPolicy result;
    const Entries values = entries(bytes, &result.valid);
    const QByteArray version = values.value("power-defaults");
    result.marked = values.contains("power-defaults");
    result.adopted = version == "0.3";
    // Offered until accepted, declined or answered by choosing a suspend time.
    result.offered = !result.adopted && values.value("power-offer") != "no"
        && !(result.marked && (values.contains("suspend-battery") || values.contains("suspend-ac")));
    if (result.marked && !result.adopted && version != "legacy") result.valid = false;
    const auto duration = [&](const QByteArray& key, double fallback) {
        if (!values.contains(key)) return fallback;
        bool ok = false;
        const double minutes = values.value(key).toDouble(&ok);
        if (!ok || !std::isfinite(minutes) || minutes < 0 || minutes > INT_MAX / 60000.0) {
            result.valid = false;
            return fallback;
        }
        return minutes;
    };
    const auto legacy = duration("screen-off", 10);
    result.desktop.screen = legacy;
    result.battery.screen = duration("screen-off-battery", legacy);
    result.external.screen = duration("screen-off-ac", legacy);
    const auto lock = values.value("lock-on-idle", "yes");
    if (lock != "yes" && lock != "1" && lock != "true" && lock != "si" && lock != "sì" && lock != "no" && lock != "0")
        result.valid = false;
    result.lock = lock != "no" && lock != "0";
    if (result.marked && result.valid) {
        result.desktop.suspend = duration("suspend", 0);
        result.battery.suspend = duration("suspend-battery", 0);
        result.external.suspend = duration("suspend-ac", 0);
    }
    if (!result.valid) result.desktop.suspend = result.battery.suspend = result.external.suspend = 0;
    result.batteryDefaults = result.battery;
    result.externalDefaults = result.external;
    if (!values.contains("screen-off") && !values.contains("screen-off-battery")) result.batteryDefaults.screen = 5;
    if (!result.marked || !values.contains("suspend-battery")) result.batteryDefaults.suspend = 15;
    if (!result.marked || !values.contains("suspend-ac")) result.externalDefaults.suspend = 30;
    return result;
}

QString PowerPolicy::path()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/vela/vela.conf");
}

PowerPolicy PowerPolicy::load(bool* shellError)
{
    if (shellError) *shellError = false;
    QByteArray data;
    PowerPolicy p = parse(data);
    if (!readFile(data)) {
        p.valid = false;
        return p;
    }
    p = parse(data);
    if (!shellSettingsValid()) {
        if (shellError) *shellError = true;
        p.valid = false;
    }
    return p;
}

bool PowerPolicy::edit(const QString& key, int value, PowerPolicy* written) const
{
    if (!valid || !QDir().mkpath(QFileInfo(path()).absolutePath())) return false;
    QLockFile guard(path() + QStringLiteral(".lock"));
    if (!guard.tryLock(0)) return false;
    const int fd = vela_config_lock_directory(QFile::encodeName(QFileInfo(path()).absolutePath()).constData());
    if (fd < 0) return false;
    const auto release = qScopeGuard([fd] { ::close(fd); });
    QByteArray data;
    if (!readFile(data) || parse(data) != *this) return false;
    const auto values = entries(data);
    auto lines = data.split('\n');
    if (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();
    if (!marked) {
        set(lines, "power-defaults", "legacy");
        // A missing marker may be a damaged configuration. Never revive
        // old unversioned automation as a side effect of another edit.
        // Missing means off, and a zero here would read as the user's answer
        // to the offer.
        lines.removeIf([](const QByteArray& line) {
            return line.startsWith("suspend=") || line.startsWith("suspend-battery=") || line.startsWith("suspend-ac=");
        });
        if (values.contains("automatic-saver")) set(lines, "automatic-saver", "no");
    }
    const QByteArray name = key.toLatin1();
    if (name == "adopt") {
        set(lines, "power-defaults", "0.3");
        const auto initial = [&](const QByteArray& k, const QByteArray& fallback) {
            if (!values.contains(k) || !marked) set(lines, k, fallback);
        };
        if (!values.contains("screen-off")) {
            if (!values.contains("screen-off-battery")) set(lines, "screen-off-battery", "5");
            if (!values.contains("screen-off-ac")) set(lines, "screen-off-ac", "10");
        }
        initial("suspend-battery", "15");
        initial("suspend-ac", "30");
    } else if (name == "decline") {
        set(lines, "power-offer", "no");
    } else if (name == "lock-on-idle" && (value == 1 || value == 0)) {
        set(lines, name, value ? "yes" : "no");
    } else if (name == "mark") {
        if (marked) {
            if (written) *written = *this;
            return shellSettingsValid();
        }
    } else if ((name == "screen-off" || name == "screen-off-battery" || name == "screen-off-ac" || name == "suspend"
                   || name == "suspend-battery" || name == "suspend-ac")
        && value >= 0 && value <= 300) {
        set(lines, name, QByteArray::number(value));
    } else {
        return false;
    }
    QSaveFile file(path());
    const QByteArray bytes = lines.join('\n') + '\n';
    if (bytes.size() > fileLimit) return false;
    const auto next = parse(bytes);
    // Both files contribute to the policy. A change to the shell file
    // can still be waiting in the watcher's debounce queue.
    if (!next.valid || !vela::openPrivateFile(file) || file.write(bytes) != bytes.size() || !shellSettingsValid()
        || !file.commit())
        return false;
    if (written) *written = next;
    return true;
}
