// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "about.h"
#include "asyncprocess.h"
#include "dates.h"
#include "systeminfo.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QLocale>
#include <QSysInfo>
#include <QVariantMap>

#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace {

const QString hostnamed = QStringLiteral("org.freedesktop.hostname1");
const QString hostnamedPath = QStringLiteral("/org/freedesktop/hostname1");
constexpr QLatin1StringView propertiesInterface("org.freedesktop.DBus.Properties");

QVariantMap row(const QString& label, const QString& value)
{
    return { { QStringLiteral("label"), label }, { QStringLiteral("value"), value } };
}

QString readFile(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

// Discover PCI display-controller slots (class 0x03xxxx) via sysfs without
// reading PCI config space, so suspended PCIe bridges/USB controllers stay in
// D3cold.
QStringList displayPciSlots(bool& sysfsAvailable)
{
    const QDir pciDir(QStringLiteral("/sys/bus/pci/devices"));
    sysfsAvailable = pciDir.exists();
    if (!sysfsAvailable) {
        return {};
    }
    QStringList pciSlots;
    const QStringList entries = pciDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString& slot : entries) {
        bool ok = false;
        const quint32 pciClass = readFile(pciDir.filePath(slot + QStringLiteral("/class"))).trimmed().toUInt(&ok, 0);
        if (ok && (pciClass >> 16) == 0x03U) {
            pciSlots.append(slot);
        }
    }
    return pciSlots;
}

/** Query PCI graphics devices asynchronously, targeting only display-class slots. */
void queryGraphicsAsync(QObject* owner, std::function<void(QStringList)> done)
{
    bool sysfsAvailable = false;
    const QStringList pciSlots = displayPciSlots(sysfsAvailable);
    QList<vela::ProcessQuery> queries;
    if (sysfsAvailable) {
        if (pciSlots.isEmpty()) {
            done({});
            return;
        }
        queries.reserve(pciSlots.size());
        for (const QString& slot : pciSlots) {
            queries.append({ slot, QStringLiteral("lspci"), { QStringLiteral("-s"), slot }, 2000, false });
        }
    } else {
        // Non-sysfs fallback: still filter by PCI display classes rather than
        // enumerating every device on the bus.
        queries = {
            { QStringLiteral("0"), QStringLiteral("lspci"), { QStringLiteral("-d"), QStringLiteral("::0300") }, 2000,
                false },
            { QStringLiteral("1"), QStringLiteral("lspci"), { QStringLiteral("-d"), QStringLiteral("::0302") }, 2000,
                false },
            { QStringLiteral("2"), QStringLiteral("lspci"), { QStringLiteral("-d"), QStringLiteral("::0380") }, 2000,
                false },
        };
    }
    QStringList order;
    order.reserve(queries.size());
    for (const vela::ProcessQuery& query : std::as_const(queries)) {
        order.append(query.key);
    }
    vela::queryProcesses(
        owner, queries, [order = std::move(order), done = std::move(done)](bool, const QMap<QString, QByteArray>& out) {
            QString combined;
            for (const QString& key : order) {
                const QByteArray chunk = out.value(key);
                if (!chunk.isEmpty()) {
                    combined += QString::fromUtf8(chunk);
                    if (!combined.endsWith(u'\n')) {
                        combined += u'\n';
                    }
                }
            }
            done(systeminfo::graphicsCards(combined));
        });
}

} // namespace

About::About(QObject* parent)
    : About(QDBusConnection::systemBus(), queryGraphicsAsync, parent)
{
}

About::About(const QDBusConnection& bus, GraphicsQuery graphicsQuery, QObject* parent)
    : QObject(parent)
    , m_bus(bus)
    , m_graphicsQuery(std::move(graphicsQuery))
    , m_hostname(QSysInfo::machineHostName())
{
    fetchHost();
}

void About::fetchHost()
{
    if (!m_bus.isConnected()) {
        return;
    }
    QDBusMessage call =
        QDBusMessage::createMethodCall(hostnamed, hostnamedPath, propertiesInterface, QStringLiteral("GetAll"));
    call << hostnamed;
    auto* watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(call), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher* w) {
        w->deleteLater();
        const QDBusPendingReply<QVariantMap> reply = *w;
        if (reply.isError()) {
            return;
        }
        const QVariantMap props = reply.value();
        const QString staticName = props.value(QStringLiteral("StaticHostname")).toString();
        // A successful rename may have confirmed the static name before this snapshot arrived.
        bool hostnameUpdated = false;
        if (!m_staticHostnameKnown && !staticName.isEmpty()) {
            hostnameUpdated = staticName != m_hostname;
            m_hostname = staticName;
            m_staticHostnameKnown = true;
        }
        const QString vendor = props.value(QStringLiteral("HardwareVendor")).toString();
        const QString hardware = props.value(QStringLiteral("HardwareModel")).toString();
        const QString model = (vendor + u' ' + hardware).trimmed();
        const QString chassis = props.value(QStringLiteral("Chassis")).toString();
        const QString chassisIcon = chassis == QLatin1String("laptop") || chassis == QLatin1String("convertible")
            ? QStringLiteral("computer-laptop")
            : QStringLiteral("computer");
        const bool hostUpdated = model != m_model || chassisIcon != m_chassisIcon;
        m_model = model;
        m_chassisIcon = chassisIcon;
        if (hostnameUpdated) {
            emit hostnameChanged();
        }
        if (hostUpdated) {
            emit hostChanged();
        }
        if (m_detailsLoaded && (hostnameUpdated || hostUpdated)) {
            rebuildDevice();
            emit detailsChanged();
        }
    });
}

void About::loadDetails()
{
    ensureDetails(true);
}

void About::ensureDetails(bool notify)
{
    if (m_detailsLoaded) {
        return;
    }
    m_detailsLoaded = true;
    m_cpu = systeminfo::cpuName(readFile(QStringLiteral("/proc/cpuinfo")), QSysInfo::currentCpuArchitecture());
    const std::optional<double> memory = systeminfo::memoryGiB(readFile(QStringLiteral("/proc/meminfo")));
    m_memory =
        memory ? QLocale().toString(*memory, 'f', 1) + QCoreApplication::translate("About", " GB (usable)") : QString();
    m_machineId = readFile(QStringLiteral("/etc/machine-id")).trimmed();
    rebuildDevice();

    QString os = systeminfo::osReleaseValue(readFile(QStringLiteral("/etc/os-release")), QStringLiteral("PRETTY_NAME"));
    if (os.isEmpty()) {
        os = QSysInfo::prettyProductName();
    }
    m_system.clear();
    m_system << row(QCoreApplication::translate("About", "Operating system"), os);
    m_system << row(QStringLiteral("Desktop"), QStringLiteral("Vela ") + QStringLiteral(VELA_VERSION));
    m_system << row(QStringLiteral("Kernel"), QStringLiteral("Linux ") + QSysInfo::kernelVersion());
    // "Installed on": when the filesystem root was created.
    struct statx info {};
    if (statx(AT_FDCWD, "/", 0, STATX_BTIME, &info) == 0 && (info.stx_mask & STATX_BTIME)) {
        const QDateTime born = QDateTime::fromSecsSinceEpoch(info.stx_btime.tv_sec);
        const auto installed = [day = born.date()] {
            return row(QCoreApplication::translate("About", "Installed on"),
                QLocale().toString(day, vela::dates::Dates::instance()->written()));
        };
        const qsizetype at = m_system.size();
        m_system << installed();
        // These rows are read once: this one follows the date format.
        connect(vela::dates::Dates::instance(), &vela::dates::Dates::changed, this, [this, installed, at] {
            m_system[at] = installed();
            emit detailsChanged();
        });
    }
    m_system << row(QStringLiteral("Qt"), QString::fromLatin1(qVersion()));

    if (notify) {
        emit detailsChanged();
    }

    if (m_graphicsQuery) {
        m_graphicsQuery(this, [this](QStringList gpus) {
            if (gpus == m_gpus) {
                return;
            }
            m_gpus = std::move(gpus);
            rebuildDevice();
            emit detailsChanged();
        });
    }
}

void About::rebuildDevice()
{
    m_device.clear();
    m_device << row(QCoreApplication::translate("About", "Device name"), m_hostname);
    m_device << row(QCoreApplication::translate("About", "Processor"), m_cpu);
    m_device << row(QCoreApplication::translate("About", "Installed RAM"), m_memory);
    for (const QString& gpu : std::as_const(m_gpus)) {
        m_device << row(QCoreApplication::translate("About", "Graphics card"), gpu);
    }
    if (!m_model.isEmpty()) {
        m_device << row(QCoreApplication::translate("About", "Model"), m_model);
    }
    if (!m_machineId.isEmpty()) {
        m_device << row(QCoreApplication::translate("About", "Device ID"), m_machineId);
    }
    m_device << row(QCoreApplication::translate("About", "System type"),
        QCoreApplication::translate("About", "%1-bit operating system, %2 processor")
            .arg(QSysInfo::WordSize)
            .arg(QSysInfo::currentCpuArchitecture()));
}

QVariantList About::device()
{
    ensureDetails(false);
    return m_device;
}

QVariantList About::system()
{
    ensureDetails(false);
    return m_system;
}

QString About::userName() const
{
    if (const passwd* pw = getpwuid(getuid())) {
        const QString gecos = QString::fromLocal8Bit(pw->pw_gecos).section(u',', 0, 0).trimmed();
        return gecos.isEmpty() ? QString::fromLocal8Bit(pw->pw_name) : gecos;
    }
    return qEnvironmentVariable("USER");
}

void About::rename(const QString& name)
{
    const QString clean = name.trimmed();
    if (clean.isEmpty() || (m_staticHostnameKnown && clean == m_hostname)) {
        return;
    }
    QDBusMessage call = QDBusMessage::createMethodCall(hostnamed, hostnamedPath, hostnamed, QStringLiteral("SetStaticHostname"));
    call << clean << true; // interactive: polkit asks for the password
    call.setInteractiveAuthorizationAllowed(true);
    auto* watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(call, 120000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, clean](QDBusPendingCallWatcher* w) {
        const QDBusPendingReply<> reply = *w;
        w->deleteLater();
        if (reply.isError()) {
            emit renameFailed(reply.error().name().contains(QLatin1String("InvalidArgs"))
                    ? QCoreApplication::translate("About", "The name can only contain letters, numbers and hyphens.")
                    : QCoreApplication::translate("About", "Couldn't rename the PC: ") + reply.error().message());
            return;
        }
        m_staticHostnameKnown = true;
        m_hostname = clean;
        if (m_detailsLoaded) {
            rebuildDevice();
            emit detailsChanged();
        }
        emit hostnameChanged();
    });
}

QString About::asText()
{
    ensureDetails(false);
    QString text = QCoreApplication::translate("About", "Device specifications\n");
    for (const QVariant& r : std::as_const(m_device)) {
        text += r.toMap()[QStringLiteral("label")].toString() + u'\t' + r.toMap()[QStringLiteral("value")].toString() + u'\n';
    }
    text += QCoreApplication::translate("About", "\nSystem specifications\n");
    for (const QVariant& r : std::as_const(m_system)) {
        text += r.toMap()[QStringLiteral("label")].toString() + u'\t' + r.toMap()[QStringLiteral("value")].toString() + u'\n';
    }
    return text;
}

#include "moc_about.cpp"
