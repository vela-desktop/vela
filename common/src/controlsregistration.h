// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "appearance.h"
#include "backgroundeffects.h"
#include "dates.h"
#include "navigationbuttons.h"

#include <QQmlEngine>

struct StyleForeign {
    Q_GADGET
    QML_FOREIGN(Appearance)
    QML_NAMED_ELEMENT(Style)
    QML_SINGLETON
public:
    inline static Appearance* instance = nullptr;
    static Appearance* create(QQmlEngine*, QJSEngine* engine);
};

struct EffectsForeign {
    Q_GADGET
    QML_FOREIGN(BackgroundEffects)
    QML_NAMED_ELEMENT(Effects)
    QML_SINGLETON
public:
    inline static BackgroundEffects* instance = nullptr;
    static BackgroundEffects* create(QQmlEngine*, QJSEngine* engine);
};

struct RouteForeign {
    Q_GADGET
    QML_FOREIGN(vela::navigation::Route)
    QML_ANONYMOUS
};

struct NavigationForeign {
    Q_GADGET
    QML_FOREIGN(vela::navigation::Buttons)
    QML_NAMED_ELEMENT(Navigation)
    QML_SINGLETON
public:
    static vela::navigation::Buttons* create(QQmlEngine*, QJSEngine* engine);
};

struct DatesForeign {
    Q_GADGET
    QML_FOREIGN(vela::dates::Dates)
    QML_NAMED_ELEMENT(Dates)
    QML_SINGLETON
public:
    static vela::dates::Dates* create(QQmlEngine*, QJSEngine* engine);
};
