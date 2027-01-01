// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QObject>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>

#include <functional>

// One explicit copy between two drags. All taskbars share it. No access to
// the clipboard, file contents or destination applications is required.
class OrbitRelay : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY changed)
    Q_PROPERTY(bool holding READ holding NOTIFY changed)
    Q_PROPERTY(int fileCount READ fileCount NOTIFY changed)
    Q_PROPERTY(QString fileName READ fileName NOTIFY changed)
    Q_PROPERTY(QString origin READ origin NOTIFY changed)
    Q_PROPERTY(QVariantMap mimeData READ mimeData NOTIFY changed)
    Q_PROPERTY(uint generation READ generation NOTIFY changed)

public:
    explicit OrbitRelay(QObject* parent = nullptr);

    bool available() const { return m_enabled && !holding(); }
    bool holding() const { return !m_data.isEmpty(); }
    int fileCount() const { return m_fileCount; }
    QString fileName() const { return m_fileName; }
    QString origin() const { return m_origin; }
    void setOriginProvider(std::function<QString()> provider) { m_originProvider = std::move(provider); }
    QVariantMap mimeData() const { return m_data; }

    void setEnabled(bool enabled);
    Q_INVOKABLE bool holdFiles(const QList<QUrl>& urls);
    Q_INVOKABLE bool holdText(const QString& text);
    Q_INVOKABLE void clear();
    // A drag can outlive a lock, a timeout or a change of theme.
    uint generation() const { return m_generation; }
    Q_INVOKABLE void remove(uint generation);

signals:
    void changed();

private:
    void hold(const QString& format, const QString& value);

    bool m_enabled = false;
    int m_fileCount = 0;
    uint m_generation = 0;
    QString m_fileName;
    QString m_origin;
    std::function<QString()> m_originProvider;
    QVariantMap m_data;
    QTimer m_expiry;
};
