// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QtQml/qqmlregistration.h>

// TouchPress needs the timestamp of the release before the control runs
// its click handler. PointHandler's passive ungrab can come afterwards.
// Observe the window once, even when a view has many touchable delegates.
class TouchEvents : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    Q_INVOKABLE uint observe(QQuickItem* item, int id, int tolerance);
    Q_INVOKABLE uint elapsed(uint since) const { return m_time - since; }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    QPointer<QQuickWindow> m_lastWindow;
    int m_point = -1;
    int m_tolerance = 0;
    uint m_time = 0;
    uint m_sequence = 0;
};
