// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// The lock screen's drawing (lock/main.cpp paints every output's buffer
// with it): the time and date over the wallpaper, or the user and the
// password field over the blurred wallpaper, in the theme's look (look.h).
// A pure function of its inputs, for lock/tests/test_lock_drawing.cpp.

#include "glyphs.h"
#include "look.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFont>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QImage>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QSizeF>

#include <algorithm>
#include <string_view>

namespace vela::lock {

enum class Mode { Clock, Login, Checking, Recovery };

// What the lock shows besides the look.
struct Scene {
    Mode mode = Mode::Clock;
    QDateTime now;
    QString timeFormat;
    QString dateFormat; // common/src/dates.h
    QString displayName;
    // The password typed so far: empty, or its characters (one dot each).
    bool passwordEmpty = true;
    qsizetype passwordChars = 0;
    bool passwordSelected = false; // all of it (Ctrl+A)
    QString message;
    // Caps Lock is on (the keyboard's locked modifiers): said under the
    // field while the password is asked (docs/keyboard.md §8.2).
    bool capsLock = false;
    // The Caps Lock display (§8.3): a pill at the bottom for a moment after
    // Caps Lock changes, in every mode. 0 is hidden; it fades to 0.
    double capsDisplay = 0;
    bool capsDisplayOn = false;
    QImage avatar;
    QString layout;
    QString battery;
    bool charging = false;
    bool mediaControls = false;
    double loginProgress = 1;
    double keyboardHeight = 0;
    bool keyboardAvailable = false;
    ContrastCache* contrastCache = nullptr;
};

struct LoginGeometry {
    QRectF avatar;
    QRectF name;
    QRectF field;
    QRectF keyboard;
    QRectF submit;
    QRectF feedback;
};

inline double loginHeight(QSizeF logical, const Scene& scene)
{
    return std::clamp(logical.height() - scene.keyboardHeight, 0.0, logical.height());
}

// Keep the field stationary through edits, selection, errors and changes
// to the keyboard modifiers. Reserve space for both messages and the OSD
// first. Collapse the portrait, then the name, on very shallow outputs.
inline LoginGeometry loginGeometry(QSizeF logical, const Look& look, const Scene& scene)
{
    LoginGeometry g;
    const double w = logical.width();
    const double h = loginHeight(logical, scene);
    const double cx = w / 2;
    const double button = look.expressive ? 48 : 40;
    const double keyboardSpace = scene.keyboardAvailable ? button + 8 : 0;
    const double fw = std::clamp(w - 24 - keyboardSpace, 0.0, 300.0);
    const double x = std::max((w - fw) / 2, 12 + keyboardSpace);
    const double gap = h < 360 ? 4 : 16;
    const double feedback = w < 420 && h >= 170 ? 66 : 48;
    const double osd = h < 360 ? 46 : 68;
    const double limit = h - osd - feedback - gap - button;
    const double name = limit >= 230 ? 60 : (limit >= 44 ? 36 : 0);
    const double avatarGap = limit >= 230 ? 20 : 6;
    const double size = std::min({ 150.0, w - 24, limit - name - avatarGap - 8 });
    const double portrait = size >= 44 ? size + avatarGap : 0;
    const double top = std::clamp(limit - name - portrait, 0.0, h * 0.30);
    if (portrait > 0) {
        g.avatar = QRectF(cx - size / 2, top, size, size);
    }
    if (name > 0) {
        g.name = QRectF(cx - std::min(240.0, cx - 12), top + portrait, std::min(480.0, w - 24), std::min(name, 40.0));
    }
    g.field = QRectF(x, top + portrait + name, fw, button);
    if (scene.keyboardAvailable) {
        g.keyboard = QRectF(x - keyboardSpace, g.field.top(), button, button);
    }
    g.submit = QRectF(g.field.right() - button, g.field.top(), button, button).intersected(g.field);
    const double width = std::clamp(w - 16, 0.0, 480.0);
    g.feedback = QRectF(cx - width / 2, g.field.bottom() + gap, width, feedback);
    return g;
}

inline QRectF submitRect(QSizeF logical, const Look& look, const Scene& scene)
{
    return scene.mode == Mode::Login ? loginGeometry(logical, look, scene).submit : QRectF();
}

inline QRectF fieldRect(QSizeF logical, const Look& look, const Scene& scene)
{
    if (scene.mode != Mode::Login) {
        return {};
    }
    const LoginGeometry g = loginGeometry(logical, look, scene);
    return g.field.adjusted(0, 0, -g.submit.width(), 0);
}

inline QRectF keyboardButtonRect(QSizeF logical, const Look& look, const Scene& scene)
{
    return scene.mode == Mode::Login ? loginGeometry(logical, look, scene).keyboard : QRectF();
}

inline QRectF loginDamage(QSizeF logical, const Look& look, const Scene& scene)
{
    const LoginGeometry g = loginGeometry(logical, look, scene);
    // Include the old and new positions of the Caps Lock pill if clearing
    // the error moves it, and the antialiasing fringe of the field.
    QRectF area = g.field.united(g.feedback).adjusted(-2, -2, 2, 2);
    if (scene.capsDisplay > 0) {
        area = area.united(QRectF(0, area.top(), logical.width(), loginHeight(logical, scene) - area.top()));
    }
    return area.intersected(QRectF(QPointF(), logical));
}

inline QRectF mediaRect(QSizeF logical, const Look&, const Scene& scene)
{
    if (scene.mode != Mode::Clock || !scene.mediaControls || logical.height() < 260 || logical.width() < 160) {
        return {};
    }
    const double w = std::min(168.0, logical.width() - 16);
    return { (logical.width() - w) / 2, logical.height() - 164, w, 48 };
}

// The Caps Lock display's opacity `elapsed` ms after Caps Lock changed: whole
// for `hold` ms, then down to nothing in `fade` ms (at once if 0).
inline double capsDisplayOpacity(qint64 elapsed, qint64 hold, qint64 fade)
{
    if (elapsed < hold) {
        return 1;
    }
    if (fade <= 0 || elapsed >= hold + fade) {
        return 0;
    }
    return 1.0 - double(elapsed - hold) / double(fade);
}

// The Caps Lock key's arrow, in `box`: filled with a bar under it when
// Caps Lock is on, an outline when it is off (Breeze's
// keyboard-caps-locked and keyboard-caps-disabled, which the shell's
// display shows).
inline void paintCapsArrow(QPainter& p, const QRectF& box, const QColor& color, bool on)
{
    const double w = box.width();
    const double h = box.height();
    const double cx = box.center().x();
    const double arrowBottom = box.top() + h * (on ? 0.68 : 0.86);
    QPainterPath arrow;
    arrow.moveTo(cx, box.top() + h * 0.08);
    arrow.lineTo(box.left() + w * 0.92, box.top() + h * 0.48);
    arrow.lineTo(cx + w * 0.2, box.top() + h * 0.48);
    arrow.lineTo(cx + w * 0.2, arrowBottom);
    arrow.lineTo(cx - w * 0.2, arrowBottom);
    arrow.lineTo(cx - w * 0.2, box.top() + h * 0.48);
    arrow.lineTo(box.left() + w * 0.08, box.top() + h * 0.48);
    arrow.closeSubpath();
    p.save();
    if (on) {
        p.setPen(Qt::NoPen);
        p.fillPath(arrow, color);
        p.fillRect(QRectF(cx - w * 0.2, box.top() + h * 0.78, w * 0.4, h * 0.1), color);
    } else {
        p.setPen(QPen(color, std::max(1.0, w / 12), Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPath(arrow);
    }
    p.restore();
}

// The Caps Lock display at the bottom in the middle, where the shell shows
// it (CapsLockOsd.qml) with no taskbar under it: 52 tall, 48 from the
// bottom, lower when the login's lines reach there (`clearOf`, their
// bottom), as far as 8 from the edge. Expressive: a full pill on surface
// container highest, as the field; otherwise the field's translucent white
// over a dark pill.
inline void paintCapsDisplay(
    QPainter& p, QFont font, double lw, double lh, const Look& look, const Scene& scene, double clearOf = 0)
{
    if (scene.capsDisplay <= 0) {
        return;
    }
    font.setPixelSize(15);
    font.setWeight(QFont::Normal);
    const QString text = scene.capsDisplayOn ? QCoreApplication::translate("Lock", "Caps Lock on")
                                             : QCoreApplication::translate("Lock", "Caps Lock off");
    const double icon = 18;
    const double gap = 10;
    const double height = lh < 360 ? 34 : 52;
    const QFontMetricsF metrics(font);
    const QString label = metrics.elidedText(text, Qt::ElideRight, std::max(0.0, lw - icon - gap - 40));
    const double textWidth = metrics.horizontalAdvance(label);
    const double width = std::min(lw - 8, std::max(180.0, icon + gap + textWidth + 40));
    const double top = std::min(std::max(lh - 48 - height, clearOf + 4), lh - 8 - height);
    if (top < clearOf || width < icon + gap) {
        return;
    }
    const QRectF pill(lw / 2 - width / 2, top, width, height);
    p.save();
    p.setOpacity(std::min(1.0, scene.capsDisplay));
    QPainterPath path;
    if (look.expressive) {
        path.addRoundedRect(pill, pill.height() / 2, pill.height() / 2);
        p.fillPath(path, look.surfaceContainerHighest);
    } else {
        path.addRoundedRect(pill, 8, 8);
        p.fillPath(path, QColor(32, 32, 32, 230));
        p.setPen(QPen(QColor(255, 255, 255, 50), 1));
        p.setBrush(Qt::NoBrush); // the password's dots leave theirs
        p.drawPath(path);
    }
    const QColor ink = look.expressive ? look.onSurface : QColor(Qt::white);
    const double left = pill.center().x() - (icon + gap + textWidth) / 2;
    paintCapsArrow(p, QRectF(left, pill.center().y() - icon / 2, icon, icon), ink, scene.capsDisplayOn);
    p.setFont(font);
    p.setPen(ink);
    p.drawText(
        QRectF(left + icon + gap, pill.top(), textWidth + 1, pill.height()), Qt::AlignVCenter | Qt::AlignLeft, label);
    p.restore();
}

// The characters of a UTF-8 password (multibyte ones count as one).
inline qsizetype passwordCharacters(std::string_view password)
{
    return std::count_if(
        password.begin(), password.end(), [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; });
}

inline void fitFont(QFont& font, const QString& text, double width, int preferred)
{
    font.setPixelSize(preferred);
    const double extent = QFontMetricsF(font).horizontalAdvance(text);
    if (extent > width) {
        font.setPixelSize(std::max(1, int(preferred * width / extent)));
    }
}

// Dark ink needs at least 4.5:1 on the darkest pixel. On a mixed
// wallpaper keep light ink, with a local shade only where necessary.
// Its flat core contains all four corners (sqrt(.5) < .72).
inline bool prepareInk(QPainter& p, const QRectF& bounds, const BackgroundRange& range, bool login)
{
    if ((range.minimum + 0.05) / 0.05 >= 4.5) {
        return true;
    }
    // A login also needs clearance for yellow Caps Lock text and the
    // translucent field. After dimming even white is at most 145 there.
    if (!bounds.isEmpty() && (login ? luminance(range.brightest) > 0.07 : contrast(Qt::white, range.brightest) < 4.5)) {
        p.save();
        p.translate(bounds.center());
        p.scale(bounds.width(), bounds.height());
        QRadialGradient shadow(0, 0, 1);
        shadow.setColorAt(0.72, QColor(0, 0, 0, 116));
        shadow.setColorAt(1, Qt::transparent);
        p.fillRect(QRectF(-1, -1, 2, 2), shadow);
        p.restore();
    }
    return false;
}

inline void paintClock(QPainter& p, const QImage& background, QSizeF logical, const Look& look, const Scene& scene)
{
    const double w = logical.width();
    const double h = logical.height();
    // During the fade the old clock still has its original controls and
    // geometry, even though only login actions are interactive.
    Scene clock = scene;
    clock.mode = Mode::Clock;
    const QRectF media = mediaRect(logical, look, clock);
    const double bottom = media.isEmpty() ? h - (h < 360 ? 46 : 68) : media.top() - 8;
    const double top = std::max(h * 0.12, scene.battery.isEmpty() || h < 300 ? 0.0 : 50.0);
    const double available = std::max(1.0, bottom - top);
    const QString time = QLocale().toString(scene.now.time(), scene.timeFormat);
    const QString date = QLocale().toString(scene.now.date(), scene.dateFormat);
    QFont timeFont = QGuiApplication::font();
    timeFont.setWeight(look.expressive ? QFont::Bold : QFont::DemiBold);
    fitFont(timeFont, time, w * 0.9, std::max(1, std::min(look.expressive ? 160 : 120, int(available * 0.55))));
    QFont dateFont = QGuiApplication::font();
    dateFont.setWeight(QFont::Medium);
    fitFont(dateFont, date, w * 0.9, std::max(1, std::min(26, int(available * 0.23))));
    const QFontMetricsF timeMetrics(timeFont);
    const QFontMetricsF dateMetrics(dateFont);
    const double line = std::max(1.25 * timeFont.pixelSize(), timeMetrics.height());
    const QRectF timeBox(0, top, w, line);
    const QRectF dateBox(0, timeBox.bottom() + 4, w, dateMetrics.height() + 2);

    // Check both lines, including a bright detail at an edge after
    // fractional scaling.
    constexpr int align = Qt::AlignHCenter | Qt::AlignTop;
    const QRectF bounds = timeMetrics.boundingRect(timeBox, align, time)
                              .united(dateMetrics.boundingRect(dateBox, align, date))
                              .adjusted(-3, -3, 3, 3);
    const BackgroundRange range = backgroundRange(background, p.transform().mapRect(bounds).toAlignedRect(), 60,
        scene.contrastCache ? &scene.contrastCache->clock : nullptr);
    const bool dark = prepareInk(p, bounds, range, false);
    const QColor behind = range.brightest;
    const QColor ink =
        dark ? QColor(Qt::black) : QColor(255, 255, 255, contrast(QColor(240, 240, 240), behind) < 4.5 ? 255 : 240);
    p.setFont(timeFont);
    p.setPen(look.expressive && !dark ? clockColor(look.primary, behind) : ink);
    p.drawText(timeBox, align, time);
    p.setFont(dateFont);
    p.setPen(ink);
    p.drawText(dateBox, align, date);
    if (!media.isEmpty()) {
        p.setPen(Qt::NoPen);
        p.setBrush(look.expressive ? look.surfaceContainerHighest : QColor(32, 32, 32, 210));
        p.drawRoundedRect(media, 24, 24);
        const double segment = media.width() / 3;
        const QColor ink = look.expressive ? look.onSurface : QColor(Qt::white);
        paintGlyph(p, media.center() - QPointF(segment, 0), glyph::previous, ink);
        paintGlyph(p, media.center(), glyph::playPause, ink);
        paintGlyph(p, media.center() + QPointF(segment, 0), glyph::next, ink);
    }
}

inline void paintIdentity(QPainter& p, const LoginGeometry& g, const Look& look, const Scene& scene, bool dark)
{
    QFont font = QGuiApplication::font();
    font.setWeight(QFont::DemiBold);
    if (!g.avatar.isEmpty()) {
        QPainterPath circle;
        circle.addEllipse(g.avatar);
        p.fillPath(circle, look.expressive ? look.primaryContainer : look.accent);
        if (!scene.avatar.isNull()) {
            const int size = std::min(scene.avatar.width(), scene.avatar.height());
            const QRectF source((scene.avatar.width() - size) / 2.0, (scene.avatar.height() - size) / 2.0, size, size);
            p.save();
            p.setClipPath(circle, Qt::IntersectClip);
            p.drawImage(g.avatar, scene.avatar, source);
            p.restore();
        } else {
            font.setPixelSize(int(g.avatar.height() * 64 / 150));
            p.setFont(font);
            p.setPen(look.expressive ? look.onPrimaryContainer : readableOn(look.accent));
            p.drawText(g.avatar, Qt::AlignCenter, scene.displayName.left(1).toUpper());
        }
    }
    if (!g.name.isEmpty()) {
        font.setPixelSize(g.name.height() < 40 ? 20 : 28);
        p.setFont(font);
        p.setPen(dark ? Qt::black : Qt::white);
        p.drawText(g.name, Qt::AlignHCenter | Qt::AlignTop,
            QFontMetricsF(font).elidedText(scene.displayName, Qt::ElideRight, g.name.width()));
    }
}

inline void paintField(QPainter& p, const LoginGeometry& g, const Look& look, const Scene& scene, bool dark)
{
    const QRectF& field = g.field;
    if (look.expressive) {
        p.setPen(Qt::NoPen);
        p.setBrush(look.surfaceContainerHighest);
        p.drawRoundedRect(field, field.height() / 2, field.height() / 2);
    } else {
        p.setBrush(QColor(255, 255, 255, 36));
        p.setPen(QPen(QColor(255, 255, 255, 50), 1));
        p.drawRoundedRect(field, 6, 6);
        p.fillRect(QRectF(field.left() + 2, field.bottom() - 2, field.width() - 4, 2), look.accent);
    }
    const QColor ink = look.expressive ? look.onSurface : QColor(dark ? Qt::black : Qt::white);
    if (scene.mode == Mode::Login) {
        if (!g.keyboard.isEmpty()) {
            p.setBrush(look.expressive ? look.surfaceContainerHighest : QColor(32, 32, 32, 210));
            const double radius = look.expressive ? field.height() / 2 : 6;
            p.drawRoundedRect(g.keyboard, radius, radius);
            paintGlyph(
                p, g.keyboard.center(), glyph::keyboard, look.expressive ? look.onSurface : QColor(Qt::white), 24);
        }
        p.save();
        if (scene.passwordEmpty) {
            p.setOpacity(p.opacity() * 0.6);
        }
        paintGlyph(p, g.submit.center(), glyph::submit, ink);
        p.restore();
    }

    QFont font = QGuiApplication::font();
    font.setWeight(QFont::Normal);
    QRectF textBox = field.adjusted(look.expressive ? 24 : 14, 0, -g.submit.width() - 4, 0);
    if (!scene.layout.isEmpty() && textBox.width() >= 72) {
        font.setPixelSize(13);
        p.setFont(font);
        const QFontMetricsF metrics(font);
        // Preserve the variant suffix when the layout name is long.
        const QString label = metrics.elidedText(scene.layout, Qt::ElideMiddle, textBox.width() * 0.47);
        const double width = metrics.horizontalAdvance(label) + 2;
        p.setPen(look.expressive ? look.onSurfaceVariant : ink);
        p.drawText(QRectF(textBox.right() - width, field.top(), width, field.height()), Qt::AlignCenter, label);
        textBox.adjust(0, 0, -width - 10, 0);
    }
    if (textBox.isEmpty()) {
        return;
    }
    const double dot = 7;
    const double gap = 5;
    const qsizetype count = std::min(scene.passwordChars, qsizetype((textBox.width() + gap) / (dot + gap)));
    // The selection spans half a gap on each side. Its right edge is the
    // insertion point, even when only part of a long password fits.
    const QRectF selection(textBox.left() - gap / 2, textBox.center().y() - 10, count * (dot + gap), 20);
    if (scene.mode == Mode::Login && !scene.passwordSelected) {
        p.save();
        p.setRenderHint(QPainter::Antialiasing, false);
        p.fillRect(QRectF(selection.right() - 1, selection.top(), 2, selection.height()), ink);
        p.restore();
    }
    if (scene.mode == Mode::Checking || scene.passwordEmpty) {
        font.setPixelSize(15);
        p.setFont(font);
        p.setPen(look.expressive ? look.onSurfaceVariant : ink);
        const QString prompt = scene.mode == Mode::Checking ? QCoreApplication::translate("Lock", "Signing in…")
                                                            : QCoreApplication::translate("Lock", "Password");
        p.drawText(textBox, Qt::AlignVCenter | Qt::AlignLeft,
            QFontMetricsF(font).elidedText(prompt, Qt::ElideRight, textBox.width()));
        return;
    }
    QColor dots = ink;
    if (scene.passwordSelected) {
        // The selection's colors in Vela's text fields (TextBox.qml),
        // half a gap around the dots; black dots on an accent too
        // light for white ones.
        p.fillRect(selection, look.expressive ? look.primary : look.accent);
        dots = look.expressive ? look.onPrimary : readableOn(look.accent);
    }
    p.setPen(dots);
    p.setBrush(dots);
    for (qsizetype i = 0; i < count; ++i) {
        p.drawEllipse(QPointF(textBox.left() + dot / 2 + i * (dot + gap), textBox.center().y()), dot / 2, dot / 2);
    }
}

inline double paintFeedback(QPainter& p, const LoginGeometry& g, const Scene& scene, bool dark)
{
    const bool warn = scene.capsLock && scene.mode == Mode::Login;
    QFont font = QGuiApplication::font();
    font.setWeight(QFont::Normal);
    const QRectF& area = g.feedback;
    const bool recovery = scene.mode == Mode::Recovery;
    QString message = scene.message;
    if (recovery) {
        // Use the full message width, even on a narrow output. There is
        // no field or keyboard button while the system cannot take input.
        const QString title = QCoreApplication::translate("Lock", "Waiting for the system…");
        fitFont(font, title, area.width(), 15);
        p.setFont(font);
        p.setPen(dark ? Qt::black : Qt::white);
        p.drawText(QRectF(area.left(), g.field.top(), area.width(), g.field.height()), Qt::AlignCenter, title);
        message = QCoreApplication::translate("Lock", "You can enter your password in a moment.");
    }
    font.setPixelSize(15);
    const bool wrap = area.height() > 48;
    const double line = area.height() / (wrap ? 3 : 2);
    double y = area.top();
    if (!message.isEmpty()) {
        const double height = recovery ? area.height() : line * (wrap ? 2 : 1);
        const QRectF box(area.left(), y, area.width(), height);
        const int flags = Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap;
        while (font.pixelSize() > 11 && QFontMetricsF(font).boundingRect(box, flags, message).height() > height) {
            font.setPixelSize(font.pixelSize() - 1);
        }
        p.setFont(font);
        p.setPen(dark ? QColor(Qt::black) : QColor(255, 255, 255, 220));
        p.drawText(box, flags, message);
        y += height;
    }
    if (warn) {
        const QString caps = QCoreApplication::translate("Lock", "Caps Lock is on.");
        fitFont(font, caps, area.width(), 15);
        p.setFont(font);
        p.setPen(dark ? QColor(Qt::black) : QColor(0xfc, 0xe1, 0x00));
        p.drawText(QRectF(area.left(), y, area.width(), line), Qt::AlignHCenter | Qt::AlignTop, caps);
        y += line;
    }
    return y;
}

inline void paintBattery(QPainter& p, QSizeF logical, const Look& look, const Scene& scene)
{
    if (scene.battery.isEmpty() || logical.width() < 130 || logical.height() < 300) {
        return;
    }
    QFont font = QGuiApplication::font();
    font.setPixelSize(14);
    p.setFont(font);
    const QFontMetricsF metrics(font);
    const QString label = metrics.elidedText(scene.battery, Qt::ElideRight, std::min(148.0, logical.width() - 84));
    const double width = metrics.horizontalAdvance(label) + 52;
    const QRectF box(logical.width() - width - 16, 12, width, 32);
    p.setPen(Qt::NoPen);
    p.setBrush(look.expressive ? look.surfaceContainerHighest : QColor(32, 32, 32, 210));
    p.drawRoundedRect(box, 16, 16);
    const QColor ink = look.expressive ? look.onSurface : QColor(Qt::white);
    paintGlyph(p, QPointF(box.left() + 21, box.center().y()), scene.charging ? glyph::charging : glyph::battery, ink);
    p.setPen(ink);
    p.drawText(box.adjusted(36, 0, -12, 0), Qt::AlignCenter, label);
}

// Paint in physical pixels first. When reusing a complete frame the caller
// can restrict a login edit to loginDamage(), in logical coordinates.
inline void paint(QImage& image, const QImage& background, const QImage& blurred, QSizeF logical, uint32_t scale120,
    const Look& look, const Scene& scene, QRectF damage = {})
{
    QPainter p(&image);
    p.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing | QPainter::SmoothPixmapTransform);
    const double scale = double(scale120) / 120.0;
    if (!damage.isEmpty()) {
        p.setClipRect(QTransform::fromScale(scale, scale).mapRect(damage).toAlignedRect());
    }
    double progress = std::clamp(scene.loginProgress, 0.0, 1.0);
    if (scene.mode != Mode::Login) {
        progress = scene.mode == Mode::Clock ? 0 : 1;
    }
    if (progress < 1 || blurred.isNull()) {
        if (background.isNull()) {
            p.fillRect(image.rect(), QColor(6, 24, 45));
        } else {
            p.drawImage(0, 0, background);
        }
    }
    if (progress > 0 && !blurred.isNull()) {
        p.setOpacity(progress);
        p.drawImage(0, 0, blurred);
        p.setOpacity(1);
    }
    p.fillRect(image.rect(), QColor(0, 0, 0, qRound(60 + 50 * progress)));

    p.scale(scale, scale);
    bool showBattery = true;
    double clearOf = 0;
    double height = logical.height();
    if (progress < 1) {
        p.setOpacity(1 - progress);
        paintClock(p, background, logical, look, scene);
    }
    if (progress > 0) {
        height = loginHeight(logical, scene);
        const LoginGeometry g = loginGeometry(logical, look, scene);
        p.setOpacity(progress);
        const QRectF bounds = g.field.united(g.name).united(g.feedback).adjusted(-3, -3, 3, 3);
        const BackgroundRange range =
            backgroundRange(blurred.isNull() ? background : blurred, p.transform().mapRect(bounds).toAlignedRect(), 110,
                scene.contrastCache ? &scene.contrastCache->login : nullptr);
        const bool dark = prepareInk(p, bounds, range, true);
        if (damage.isEmpty() || damage.intersects(g.avatar.united(g.name))) {
            paintIdentity(p, g, look, scene, dark);
        }
        if (scene.mode != Mode::Recovery) {
            paintField(p, g, look, scene, dark);
        }
        clearOf = paintFeedback(p, g, scene, dark);
        showBattery = g.field.top() >= 50 && (g.name.isEmpty() || g.name.top() >= 50)
            && (g.avatar.isEmpty() || g.avatar.top() >= 50 || g.avatar.right() <= logical.width() - 224);
    }
    p.setOpacity(1);
    if (showBattery) {
        paintBattery(p, QSizeF(logical.width(), height), look, scene);
    }
    paintCapsDisplay(p, QGuiApplication::font(), logical.width(), height, look, scene, clearOf);
}

} // namespace vela::lock
