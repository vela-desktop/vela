// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <atomic>
#include <functional>
#include <memory>

// Explorer's places: Quick access (the user's folders and pinned ones,
// remembered), Favorites (files), the drives of "This PC" with their free
// space, also those not mounted yet (from UDisks2: mounted when opened),
// recent files (recently-used.xbel, shared with KDE and GNOME) and the
// Recycle Bin.
class Places : public QObject {
    Q_OBJECT
    // [{name, path, icon, pinned}]
    Q_PROPERTY(QVariantList quickAccess READ quickAccess NOTIFY quickAccessChanged)
    // [{name, path, icon, total, free, device, removable, mounted, volume}]:
    // unmounted ones have an empty path and `volume` (the udisks object).
    Q_PROPERTY(QVariantList drives READ drives NOTIFY drivesChanged)
    // [{name, path, icon, modified, location}]
    Q_PROPERTY(QVariantList favorites READ favorites NOTIFY favoritesChanged)
    // [{name, path, icon, modified, location}], loaded asynchronously.
    Q_PROPERTY(QVariantList recent READ recent NOTIFY recentChanged)
    Q_PROPERTY(QString home READ home CONSTANT)
    Q_PROPERTY(QString trash READ trash CONSTANT) // the folder of the files in the Recycle Bin
    Q_PROPERTY(QString userName READ userName CONSTANT)

public:
    enum class Use { Files, Picker };
    explicit Places(QObject* parent = nullptr, Use use = Use::Files);
    ~Places() override;
    void setTransferGuard(std::function<bool(const QString&)> guard);
    QStringList ejectingDevices() const { return m_ejecting.values(); }

    QVariantList quickAccess() const { return m_quickAccess; }
    QVariantList drives() const { return m_drives; }
    QVariantList recent() const { return m_recent; }
    QString home() const;
    QString trash() const;
    QString userName() const;

    Q_INVOKABLE void refreshDrives();
    Q_INVOKABLE void refreshRecent(int limit = 40);
    // Mounts a drive (udisks, with the password if needed): then `mounted`.
    Q_INVOKABLE void mount(const QString& volume);
    // Eject: unmounts all mounted partitions on the drive and powers it off /
    // ejects it when supported.
    Q_INVOKABLE void eject(const QString& device);

    QVariantList favorites() const;
    Q_INVOKABLE bool isFavorite(const QString& path) const;
    Q_INVOKABLE bool allFavorites(const QStringList& paths) const;
    Q_INVOKABLE void setFavorite(const QString& path, bool on);
    Q_INVOKABLE bool isPinned(const QString& path) const;
    Q_INVOKABLE void pin(const QString& path);
    Q_INVOKABLE void unpin(const QString& path);
    // The recently used files: [{name, path, icon, modified, location}], most
    // recent first.
    Q_INVOKABLE QVariantList recentFiles(int limit) const;
    // The name to show for a folder ("Documents", "Local Disk"...).
    Q_INVOKABLE QString displayName(const QString& path) const;
    Q_INVOKABLE QString iconFor(const QString& path) const;
    // True for XDG Pictures and Videos folders (default large-icon view).
    Q_INVOKABLE bool isMediaFolder(const QString& path) const;

private Q_SLOTS:
    void onVolumesChanged(); // udisks: a disk plugged in, unplugged, mounted

signals:
    void quickAccessChanged();
    void drivesChanged();
    void favoritesChanged();
    void recentChanged();
    // Mounted (where), or it couldn't be (error not empty).
    void mounted(const QString& volume, const QString& path, const QString& error);
    void ejected(const QString& error);

private:
    void loadQuickAccess();
    void saveQuickAccess();
    void readVolumes(); // udisks, in the background
    void publishDrives();
    void applyRemovableFlags();

    const Use m_use;
    QStringList m_pinned;
    QVariantList m_quickAccess;
    QVariantList m_drives;
    QVariantList m_mountedDrives; // from /proc/mounts
    QVariantList m_volumes; // from udisks, not mounted
    QVariantList m_recent;
    // device (/dev/...) -> {block, drive, removable, mounted, canPowerOff, ejectable}
    QHash<QString, QVariantMap> m_devices;
    std::function<bool(const QString&)> m_transferGuard;
    QSet<QString> m_ejecting; // includes sibling partitions until UDisks completes
    QTimer m_volumesDebounce;
    std::shared_ptr<std::atomic<quint64>> m_drivesGeneration;
    std::shared_ptr<std::atomic<quint64>> m_recentGeneration;
    bool m_watchingVolumes = false;
    bool m_readingVolumes = false;
};
