// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "decorationpalette.h"
#include "themefile.h"

#include <QColor>

#include <algorithm>
#include <cmath>

namespace vela::material {

inline bool expressive(const QVariantMap& theme, bool light)
{
    return themes::themed(theme, QStringLiteral("controls-variant"), light).toString() == QLatin1String("expressive");
}

inline bool customized(const QVariantMap& theme, bool light)
{
    return themes::themed(theme, QStringLiteral("background"), light).isValid() || expressive(theme, light);
}

// Invalid means Mica, computed separately for active and inactive windows.
// A transparent override is valid and must survive on the content side.
inline QColor windowFill(const QVariantMap& theme, bool light, const QColor& tonal)
{
    const auto specified = themes::themed(theme, QStringLiteral("background"), light);
    if (specified.isValid()) {
        return specified.value<QColor>();
    }
    if (!expressive(theme, light)) {
        return {};
    }
    const auto surface = themes::themed(theme, QStringLiteral("surfaceBase"), light);
    return surface.isValid() ? surface.value<QColor>() : tonal;
}

inline double luminance(const QColor& color)
{
    const auto linear = [](int channel) {
        const double value = channel / 255.0;
        return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.red()) + 0.7152 * linear(color.green()) + 0.0722 * linear(color.blue());
}

inline QColor foreground(bool light, bool active)
{
    return QColor::fromRgb(light ? (active ? VELA_TITLE_LIGHT_ACTIVE : VELA_TITLE_LIGHT_INACTIVE)
                                 : (active ? VELA_TITLE_DARK_ACTIVE : VELA_TITLE_DARK_INACTIVE));
}

inline QColor hovered(const QColor& fill, bool light)
{
    const auto mix = [light](int channel) {
        return qRound(light ? channel * (1 - HOVER_LIGHT_ALPHA) : channel + (255 - channel) * HOVER_DARK_ALPHA);
    };
    return QColor(mix(fill.red()), mix(fill.green()), mix(fill.blue()));
}

inline double contrast(const QColor& a, const QColor& b)
{
    const double x = luminance(a) + 0.05;
    const double y = luminance(b) + 0.05;
    return std::max(x, y) / std::min(x, y);
}

// Compare the exact RGB8 fills we send, in the wallpaper and accent
// currently in use. Keep the lower of the two built-in contrast ratios
// independently at rest and over the hover fill. Close switches to an
// opaque, fixed red and white pair, independent of the window material.
inline QColor titleBar(const QColor& fill, const QColor& mica, const QColor& tonal, bool light, bool active)
{
    if (!fill.isValid() || fill.alpha() != 255) {
        return mica;
    }
    // A black fill in light mode can pass for inactive gray ink, yet
    // black over black would erase the button's only hover feedback.
    if (hovered(fill, light).rgb() == fill.rgb()) {
        return mica;
    }
    const QColor ink = foreground(light, active);
    const auto acceptable = [&](const QColor& candidate, const QColor& standard, const QColor& expressive) {
        return contrast(ink, candidate) >= std::min(contrast(ink, standard), contrast(ink, expressive));
    };
    return acceptable(fill, mica, tonal)
            && acceptable(hovered(fill, light), hovered(mica, light), hovered(tonal, light))
        ? fill
        : mica;
}

} // namespace vela::material
