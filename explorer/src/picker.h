// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "foldermodel.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QVariantMap>

namespace vela::files {

// The picker only navigates and returns choices. It has no FileOps,
// clipboard owner, transfer queue or application launcher.
class Picker final : public QObject {
    Q_OBJECT
    Q_PROPERTY(FolderModel* folder READ folder CONSTANT)
    Q_PROPERTY(QVariantMap options READ options CONSTANT)
    Q_PROPERTY(QString name READ name WRITE setName NOTIFY nameChanged)
    Q_PROPERTY(int filter READ filter WRITE setFilter NOTIFY filterChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(bool visiting READ visiting NOTIFY busyChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)

public:
    explicit Picker(const QJsonObject& request, QObject* parent = nullptr);

    FolderModel* folder() { return &m_folder; }
    QVariantMap options() const { return m_options; }
    QString name() const { return m_name; }
    void setName(const QString& name);
    int filter() const { return m_filter; }
    void setFilter(int index);
    bool busy() const { return m_busy; }
    bool visiting() const { return m_visiting; }
    QString error() const { return m_error; }

    void begin();
    Q_INVOKABLE void answer(int row, int option);
    Q_INVOKABLE void writable(bool requested);
    Q_INVOKABLE void go(const QString& address);
    Q_INVOKABLE void cancelVisit();
    Q_INVOKABLE void openVolume(const QString& volume);
    void mounted(const QString& volume, const QString& path, const QString& error);
    Q_INVOKABLE void branches(const QString& path);
    Q_INVOKABLE void makeFolder(const QString& name);
    Q_INVOKABLE void accept();
    Q_INVOKABLE void replace();
    Q_INVOKABLE void cancel();

signals:
    void errorChanged();
    void busyChanged();
    void filterChanged();
    void nameChanged();
    void mountRequested(const QString& volume);
    void entered(const QString& path);
    void subfolders(const QString& base, const QStringList& names);
    void confirmReplace(const QString& path);
    void finished(const QJsonObject& result);

private:
    void setError(const QString& message);
    void setBusy(bool busy);
    bool startVisit();
    void visit(const QString& address, bool initial);
    void check(bool replacing);
    void updateFilter();
    void changed();
    void selectAddress();

    const QJsonObject m_request;
    FolderModel m_folder;
    QJsonArray m_answers;
    QVariantMap m_options;
    QString m_name;
    QString m_error;
    QString m_selectedSave;
    QString m_addressFile;
    quint64 m_visit = 0;
    quint64 m_nameRevision = 0;
    bool m_visiting = false;
    QString m_volume;
    QSet<QString> m_mounts;
    QString m_overwrite;
    QString m_replaceKey;
    quint64 m_revision = 0;
    quint64 m_branch = 0;
    int m_filter = -1;
    int m_chosenCount = 0;
    bool m_writable = false;
    bool m_busy = false;
    bool m_done = false;
};

} // namespace vela::files
