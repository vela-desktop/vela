// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QObject>
#include <QtQml/qqmlregistration.h>

// Keep the editing context of a concealed answer inside its field.
// This only filters the input context's queries, never typing or IME
// composition. The keyboard still needs the actual caret rectangle.
class InputPrivacy : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_ATTACHED(InputPrivacy)
    QML_UNCREATABLE("Use InputPrivacy.concealed on a text field")
    Q_PROPERTY(bool concealed READ concealed WRITE setConcealed NOTIFY concealedChanged FINAL)

public:
    static InputPrivacy* qmlAttachedProperties(QObject* parent) { return new InputPrivacy(parent); }
    bool concealed() const { return m_concealed; }
    void setConcealed(bool concealed);

signals:
    void concealedChanged();

protected:
    bool eventFilter(QObject* editor, QEvent* event) override;

private:
    explicit InputPrivacy(QObject* parent)
        : QObject(parent)
    {
    }

    bool m_concealed = false;
};
