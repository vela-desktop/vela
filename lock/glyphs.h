// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Small, self-contained SVGs. No icon theme lookup, including while locked.
#include <QPainter>
#include <QSvgRenderer>

namespace vela::lock {

namespace glyph {
inline constexpr char submit[] = "M4 12h16 M13 5l7 7-7 7";
inline constexpr char keyboard[] = "M4 5h16q2 0 2 2v10q0 2-2 2H4q-2 0-2-2V7q0-2 2-2Z "
                                   "M6 9h.1 M10 9h.1 M14 9h.1 M18 9h.1 M8 12h.1 M12 12h.1 M16 12h.1 M8 15h8";
inline constexpr char previous[] = "M6 5v14 M18 5 9 12l9 7Z";
inline constexpr char playPause[] = "M4 5v14l9-7Z M16 5v14 M20 5v14";
inline constexpr char next[] = "M18 5v14 M6 5l9 7-9 7Z";
inline constexpr char battery[] = "M4 6h13q2 0 2 2v8q0 2-2 2H4q-2 0-2-2V8q0-2 2-2Z M22 10v4";
inline constexpr char charging[] = "M14 2 5 14h6l-1 8 9-12h-6Z";
} // namespace glyph

inline void paintGlyph(QPainter& painter, QPointF center, const char* path, const QColor& color, double size = 20)
{
    const QByteArray svg = QByteArrayLiteral("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24'>"
                                             "<path fill='none' stroke-linecap='round' stroke-linejoin='round' "
                                             "stroke-width='2' stroke='")
        + color.name().toLatin1() + "' d='" + path + "'/></svg>";
    QSvgRenderer renderer(svg);
    renderer.render(&painter, QRectF(center.x() - size / 2, center.y() - size / 2, size, size));
}

} // namespace vela::lock
