// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusServiceWatcher>
#include <QJsonObject>
#include <QProcess>
#include <QTimer>
#include <QVariantList>

#include <memory>

class QTemporaryDir;

class Vault final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString state READ state NOTIFY contentsChanged FINAL)
    Q_PROPERTY(QVariantList entries READ entries NOTIFY contentsChanged FINAL)
    Q_PROPERTY(QVariantList sources READ sources NOTIFY contentsChanged FINAL)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged FINAL)
    Q_PROPERTY(bool pending READ pending NOTIFY pendingChanged FINAL)
    Q_PROPERTY(bool error READ error NOTIFY messageChanged FINAL)
    Q_PROPERTY(QString message READ message NOTIFY messageChanged FINAL)

public:
    explicit Vault(QObject* parent = nullptr);
    ~Vault() override;

    QString state() const { return m_state; }
    QVariantList entries() const { return m_entries; }
    QVariantList sources() const { return m_sources; }
    bool busy() const { return m_busy; }
    bool pending() const { return m_dirty; }
    bool error() const { return m_error; }
    QString message() const { return m_message; }

    Q_INVOKABLE void refresh();
    Q_INVOKABLE void lock();
    Q_INVOKABLE void unlock();
    Q_INVOKABLE void add(const QString& label, const QString& account, const QString& password);
    Q_INVOKABLE void update(const QString& id, const QString& password);
    Q_INVOKABLE void remove(const QString& id);
    Q_INVOKABLE void importFrom(const QString& id, const QString& password);
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void clearMessage();

signals:
    void contentsChanged();
    void busyChanged();
    void pendingChanged();
    void itemInvalidated(const QString& path);
    void messageChanged();

private slots:
    void itemChanged(const QDBusObjectPath& path);
    void propertiesChanged(const QString& interface, const QVariantMap& changed, const QStringList& invalidated,
        const QDBusMessage& message);

private:
    void start(QJsonObject request, const QString& password = {});
    void finish(const QJsonObject& response);
    void report(const QJsonObject& response, const QString& state);
    void showMessage(const QString& text, bool error);
    void clearContents();
    void ownerChanged();
    void scheduleRefresh();
    void beginRequest(const QString& action);

    QDBusServiceWatcher m_watcher;
    std::unique_ptr<QTemporaryDir> m_importDir;
    QProcess m_worker;
    QTimer m_deadline;
    QTimer m_refresh;
    QString m_owner;
    QString m_state = QStringLiteral("unavailable");
    QVariantList m_entries;
    QVariantList m_sources;
    QString m_message;
    bool m_error = false;
    bool m_busy = false;
    bool m_cancelled = false;
    bool m_changed = false;
    bool m_expired = false;
    bool m_dirty = false;
    bool m_lockedDuringRequest = false;
    int m_readRetries = 0;
    QString m_action;
};
