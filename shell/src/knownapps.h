// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>

// The apps the shell has already seen, so that Start can label the others
// "New" (docs/start-menu.md §5.6): an app that appears is new until it is
// launched or Start has been opened three times since. The very first time
// there is no file, every installed app is known, so that a first start (or
// an update that brings this file) doesn't mark the whole catalogue.
//
// The file, $XDG_STATE_HOME/vela/known-apps, has one desktop id per line,
// followed by a tab and how many times Start has been opened while it is new.
// It is written like app-usage (appusage.h): at most once every 10 seconds
// after a change, and when the shell exits; turning off the usage history
// doesn't touch it.
class KnownApps : public QObject {
    Q_OBJECT

public:
    static constexpr int opensWhileNew = 3;
    static constexpr int maxApps = 8192;

    explicit KnownApps(const QString& path = {}, QObject* parent = nullptr);
    ~KnownApps() override;

    static QString defaultPath();

    // The catalogue as loaded: the apps not seen before are new; those no
    // longer installed are forgotten. An empty catalogue is ignored (more
    // likely unreadable directories than no apps).
    void update(const QSet<QString>& installed);
    // Start was opened: each new app has been seen once more.
    void startOpened();
    void launched(const QString& desktopId);

    bool isNew(const QString& desktopId) const { return m_known.value(desktopId, -1) >= 0; }

    void flush();
    bool writePending() const { return m_writeTimer.isActive(); }
    QString path() const { return m_path; }

signals:
    void changed();

private:
    void load();
    void changedInMemory();

    QString m_path;
    QHash<QString, int> m_known; // id -> Start openings seen while new; -1 when not new
    QTimer m_writeTimer;
    bool m_firstRun = true; // no file yet: what is installed is known
    bool m_dirty = false;
};
