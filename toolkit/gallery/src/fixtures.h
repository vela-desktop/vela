// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "fakeservice.h"
#include "sheet.h"

#include <QObject>
#include <QStringList>
#include <QtQml/qqmlregistration.h>

struct SheetType {
    Q_GADGET
    QML_FOREIGN(vela::test::Sheet)
    QML_NAMED_ELEMENT(TestSheet)
};

struct FakeServiceType {
    Q_GADGET
    QML_FOREIGN(FakeService)
    QML_NAMED_ELEMENT(FakeService)
};

class Fixtures : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QStringList cases READ cases CONSTANT)
    Q_PROPERTY(bool shell READ shell CONSTANT)

public:
    static void setShellMode(bool shell);
    static QStringList cases();
    bool shell() const;

    Q_INVOKABLE QString component(const QString& name) const;
    Q_INVOKABLE QString source(const QString& name) const;
    Q_INVOKABLE bool appearance(
        bool light, bool expressive, bool motion, bool effects, bool large, bool warm, bool italian) const;
};
