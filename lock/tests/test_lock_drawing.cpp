// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The lock screen's drawing (lock/drawing.h), painted offscreen on plain
// wallpapers and read back pixel by pixel: the clock and the login screen in
// the default look and in the expressive one (look.h), at 100% and 200%,
// and on an output too narrow for the time.

#include "../drawing.h"

#include <QGuiApplication>

#include <cmath>
#include <cstdlib>
#include <iostream>

namespace {

int failures = 0;

void check(bool condition, const std::string& description)
{
    if (!condition) {
        std::cerr << "FAIL: " << description << '\n';
        ++failures;
    }
}

using vela::accent::Source;
using vela::lock::Look;
using vela::lock::Mode;
using vela::lock::Scene;

const QColor wallpaper(20, 24, 40);
const QColor wallpaperBlurred(40, 40, 40);

bool near(QColor a, QColor b, int tolerance = 2)
{
    return std::abs(a.red() - b.red()) <= tolerance && std::abs(a.green() - b.green()) <= tolerance
        && std::abs(a.blue() - b.blue()) <= tolerance;
}

// `color` under black at `alpha`, as the lock dims the wallpaper.
QColor dimmed(QColor color, int alpha)
{
    const double keep = 1.0 - alpha / 255.0;
    return QColor(int(std::lround(color.red() * keep)), int(std::lround(color.green() * keep)),
        int(std::lround(color.blue() * keep)));
}

// `color` at `alpha` over `under`.
QColor over(QColor color, int alpha, QColor under)
{
    const double a = alpha / 255.0;
    return QColor(int(std::lround(color.red() * a + under.red() * (1 - a))),
        int(std::lround(color.green() * a + under.green() * (1 - a))),
        int(std::lround(color.blue() * a + under.blue() * (1 - a))));
}

QImage paint(const Look& look, const Scene& scene, QSize logical = { 800, 600 }, uint32_t scale120 = 120,
    QColor blurred = wallpaperBlurred, QColor sharp = wallpaper, QRect detail = {})
{
    const QSize physical(int(logical.width() * scale120 / 120), int(logical.height() * scale120 / 120));
    QImage image(physical, QImage::Format_RGB32);
    QImage background(physical, QImage::Format_RGB32);
    background.fill(sharp);
    // A white detail of the sharp wallpaper, gone in the blurred one.
    for (int y = detail.top(); y <= detail.bottom(); ++y) {
        for (int x = detail.left(); x <= detail.right(); ++x) {
            background.setPixelColor(x, y, Qt::white);
        }
    }
    QImage behind(physical, QImage::Format_RGB32);
    behind.fill(blurred);
    vela::lock::paint(image, background, behind, logical, scale120, look, scene);
    return image;
}

QColor at(const QImage& image, double x, double y, double scale = 1)
{
    return image.pixelColor(int(x * scale), int(y * scale));
}

bool anyPixel(const QImage& image, QRect box, QColor color, int tolerance = 0)
{
    box = box.intersected(image.rect());
    for (int y = box.top(); y <= box.bottom(); ++y) {
        for (int x = box.left(); x <= box.right(); ++x) {
            if (near(image.pixelColor(x, y), color, tolerance)) {
                return true;
            }
        }
    }
    return false;
}

Look defaultLook()
{
    return vela::lock::lookFrom({}, false, Source::Theme, QColor(0, 120, 60), QColor());
}

Look expressiveLook()
{
    return vela::lock::lookFrom({ { QStringLiteral("controls-variant"), QStringLiteral("expressive") } }, false,
        Source::Theme, QColor(0, 120, 60), QColor());
}

Scene loginScene(int characters = 0)
{
    Scene scene;
    scene.mode = Mode::Login;
    scene.now = QDateTime(QDate(2026, 11, 12), QTime(12, 45));
    scene.timeFormat = QStringLiteral("HH:mm");
    scene.dateFormat = QStringLiteral("dddd d MMMM");
    scene.displayName = QStringLiteral("Ada");
    scene.passwordEmpty = characters == 0;
    scene.passwordChars = characters;
    return scene;
}

Scene clockScene()
{
    Scene scene = loginScene();
    scene.mode = Mode::Clock;
    return scene;
}

// On an 800x600 output: the avatar's circle around (400, 255), 75 across;
// the name at 350; the field from y 410, 300 wide from x 250.
void testDefaultLogin()
{
    const Look look = defaultLook();
    const QImage image = paint(look, loginScene());
    const QColor behind = dimmed(wallpaperBlurred, 110);
    check(near(at(image, 5, 5), behind), "the login screen is on the blurred wallpaper, dimmed");
    check(near(at(image, 400, 195), look.accent), "the avatar in the accent");
    check(near(at(image, 400, 449), look.accent), "the field's accent line along its bottom");
    check(near(at(image, 490, 425), over(Qt::white, 36, behind), 3), "the field's translucent white");
}

void testExpressiveLogin()
{
    const Look look = expressiveLook();
    const QImage image = paint(look, loginScene());
    const QColor behind = dimmed(wallpaperBlurred, 110);
    check(near(at(image, 400, 195), look.primaryContainer), "the avatar in primary container");
    check(near(at(image, 490, 434), look.surfaceContainerHighest), "the field on surface container highest");
    check(near(at(image, 400, 456), look.surfaceContainerHighest), "48 tall, with no accent line");
    check(!anyPixel(image, QRect(250, 450, 300, 9), look.accent), "nowhere the default look's line");
    check(near(at(image, 251, 411), behind), "a full pill: its corners show the wallpaper");
    check(near(at(image, 254, 434), look.surfaceContainerHighest), "the pill reaches its ends at the middle");
}

// One dot per character, in the look's color, from the text's start.
void testPasswordDots()
{
    const Look plain = defaultLook();
    QImage image = paint(plain, loginScene(3));
    for (int i = 0; i < 3; ++i) {
        check(near(at(image, 264 + 3.5 + i * 12, 430), Qt::white), "a white dot per character");
    }
    check(!near(at(image, 264 + 3.5 + 3 * 12, 430), Qt::white), "three dots, not four");

    const Look look = expressiveLook();
    image = paint(look, loginScene(3));
    for (int i = 0; i < 3; ++i) {
        check(near(at(image, 274 + 3.5 + i * 12, 434), look.onSurface), "a dot in on surface per character");
    }
    check(near(at(image, 274 + 3.5 + 3 * 12, 434), look.surfaceContainerHighest), "three dots, not four");
    image = paint(look, loginScene(40));
    check(near(at(image, 274 + 3.5 + 18 * 12, 434), look.onSurface), "as many dots as fit in the field");
    check(near(at(image, 274 + 3.5 + 19 * 12, 434), look.surfaceContainerHighest), "and no more");
    check(vela::lock::passwordCharacters("p\xc3\xa0ss") == 4, "a multibyte character is one dot");
}

void testPasswordCaret()
{
    for (const Look& look : { defaultLook(), expressiveLook() }) {
        const QColor ink = look.expressive ? look.onSurface : QColor(Qt::white);
        const double left = look.expressive ? 274 : 264;
        const double y = look.expressive ? 434 : 430;
        for (const uint32_t scale120 : { 120u, 150u, 180u, 240u }) {
            const double scale = scale120 / 120.0;
            const auto caret = [&](const Scene& scene, int visible) {
                const QImage image = paint(look, scene, { 800, 600 }, scale120);
                const double x = left + visible * 12 - 2.5;
                // Sample above and below the dots so a dot can't pass for a caret.
                return near(at(image, x, y - 7, scale), ink) && near(at(image, x, y + 7, scale), ink);
            };
            check(caret(loginScene(), 0), "caret before the password prompt");
            Scene scene = loginScene(3);
            check(caret(scene, 3) && !caret(scene, 0), "caret follows the last dot");
            scene.passwordSelected = true;
            check(!caret(scene, 3), "selection replaces the caret");
            scene = loginScene();
            scene.mode = Mode::Checking;
            check(!caret(scene, 0), "no caret while signing in");
            check(caret(loginScene(200), look.expressive ? 19 : 20), "caret follows the last visible dot");
        }
    }
}

// Ctrl+A: the text fields' selection behind the dots, and nowhere else.
void testSelection()
{
    Scene scene = loginScene(3);
    const Look plain = defaultLook();
    const QColor field = at(paint(plain, scene), 264 + 9.5, 430);
    scene.passwordSelected = true;
    QImage image = paint(plain, scene);
    for (int i = 0; i < 3; ++i) {
        check(near(at(image, 264 + 3.5 + i * 12, 430), Qt::white), "the selected dots stay white");
        check(near(at(image, 264 + 8 + i * 12, 422), plain.accent), "on the accent");
    }
    check(near(at(image, 264 + 3 * 12 + 2, 430), field), "up to the last dot");
    check(near(at(image, 260, 430), field) && near(at(image, 266, 417), field), "inside the field");

    // An accent too light for white dots: black ones, only on the selection.
    const Look light = vela::lock::lookFrom({}, false, Source::Theme, QColor(Qt::white), QColor());
    image = paint(light, scene);
    for (int i = 0; i < 3; ++i) {
        check(near(at(image, 264 + 3.5 + i * 12, 430), Qt::black), "the selected dots turn black on white");
        check(near(at(image, 264 + 8 + i * 12, 422), Qt::white), "on the white accent");
    }
    check(near(at(paint(light, loginScene(3)), 264 + 3.5, 430), Qt::white), "white again without the selection");

    // A password longer than the field, at every scale and in both looks.
    Scene longer = loginScene(200);
    for (const uint32_t scale120 : { 120u, 150u, 180u, 240u }) {
        const double scale = scale120 / 120.0;
        for (const Look& any : { defaultLook(), expressiveLook() }) {
            longer.passwordSelected = false;
            const QImage before = paint(any, longer, { 800, 600 }, scale120);
            longer.passwordSelected = true;
            const QImage after = paint(any, longer, { 800, 600 }, scale120);
            const auto same = [&](QRectF part) {
                const QRect box(int(part.x() * scale), int(part.y() * scale), int(part.width() * scale),
                    int(part.height() * scale));
                return before.copy(box) == after.copy(box);
            };
            check(!same({ 256, 415, 288, 30 }), "a long password is selected");
            check(same({ 0, 0, 256, 600 }) && same({ 545, 0, 255, 600 }), "inside the field's ends");
        }
    }

    const Look look = expressiveLook();
    image = paint(look, scene, { 800, 600 }, 240);
    for (int i = 0; i < 3; ++i) {
        check(near(at(image, 274 + 3.5 + i * 12, 434, 2), look.onPrimary), "the selected dots in on primary");
        check(near(at(image, 274 + 8 + i * 12, 426, 2), look.primary), "on primary");
    }
    check(near(at(image, 274 + 3 * 12 + 2, 434, 2), look.surfaceContainerHighest), "up to the last dot");
}

void testMessage()
{
    Scene scene = loginScene();
    const QRect below(0, 466, 800, 30);
    const QColor behind = dimmed(wallpaperBlurred, 110);
    QImage image = paint(defaultLook(), scene);
    check(!anyPixel(image, below, Qt::white, 40), "no message, nothing below the field");
    scene.message = QStringLiteral("The password is incorrect. Try again.");
    image = paint(defaultLook(), scene);
    check(anyPixel(image, below, over(Qt::white, 220, behind), 30), "the message below the field");
}

void testCapsLock()
{
    const QColor caution(0xfc, 0xe1, 0x00);
    Scene scene = loginScene();
    const QRect below(0, 466, 800, 30);
    // The message's own line, and the ones under it: the warning starts a
    // line of the font plus 6 further down, wherever the font puts its
    // glyphs.
    const QRect messageLine(0, 466, 800, 16);
    const QRect further(0, 486, 800, 40);
    check(!anyPixel(paint(defaultLook(), scene), below, caution, 40), "Caps Lock off: no warning");
    scene.capsLock = true;
    check(anyPixel(paint(defaultLook(), scene), below, caution, 40), "Caps Lock on: the warning under the field");
    check(anyPixel(paint(expressiveLook(), scene), below, caution, 40), "in the expressive look too");
    // With a message, below it.
    scene.message = QStringLiteral("The password is incorrect. Try again.");
    QImage image = paint(defaultLook(), scene);
    check(!anyPixel(image, messageLine, caution, 40), "the message keeps its place");
    check(anyPixel(image, further, caution, 40), "the warning under the message");
    // Not while signing in, nor on the clock.
    scene.message.clear();
    scene.mode = Mode::Checking;
    check(!anyPixel(paint(defaultLook(), scene), below, caution, 40), "not while signing in");
    Scene clock = clockScene();
    clock.capsLock = true;
    check(!anyPixel(paint(defaultLook(), clock), QRect(0, 0, 800, 600), caution, 40), "not on the clock");
}

// After a resume the lock waits for the system: text, and no field that would
// ask for a password it can't take yet.
void testRecoveryHasNoField()
{
    for (const Look& look : { defaultLook(), expressiveLook() }) {
        Scene scene = loginScene(5);
        scene.mode = Mode::Recovery;
        scene.loginProgress = 0;
        scene.keyboardAvailable = true;
        scene.mediaControls = true;
        scene.capsLock = true;
        scene.layout = QStringLiteral("US");
        for (const QSize size : { QSize(800, 600), QSize(240, 160) }) {
            check(fieldRect(size, look, scene).isEmpty() && keyboardButtonRect(size, look, scene).isEmpty()
                    && submitRect(size, look, scene).isEmpty() && mediaRect(size, look, scene).isEmpty(),
                "recovery has no input targets");
            const auto g = loginGeometry(size, look, scene);
            const QRect title(0, int(g.field.top()), size.width(), int(g.field.height()));
            for (const QColor& background : { wallpaperBlurred, QColor(Qt::white) }) {
                const QImage image = paint(look, scene, size, 120, background);
                const QColor ink = background == Qt::white ? Qt::black : Qt::white;
                check(anyPixel(image, title, ink, 60), "recovery title visible");
                check(anyPixel(image, g.feedback.toAlignedRect(), ink, 60), "recovery explanation visible");
                // Both the default field's accent line and the expressive
                // pill would cover the wallpaper below the title.
                check(near(at(image, g.field.center().x(), g.field.bottom() - 1), dimmed(background, 110)),
                    "recovery replaces the password field");
            }
        }
    }
}

// The Caps Lock display (docs/keyboard.md §8.3): a pill at the bottom in
// the middle, in every mode, the arrow filled when Caps Lock is on.
void testCapsDisplay()
{
    const QRect pillBox(300, 500, 200, 52); // 48 from the bottom, 52 tall
    // A light wallpaper, for the dark pill to show.
    const QColor light(200, 160, 120);
    // With a password typed too: the dots leave a white brush behind.
    for (Scene scene : { loginScene(), loginScene(3), clockScene() }) {
        const QImage without = paint(defaultLook(), scene, { 800, 600 }, 120, light, light);
        scene.capsDisplay = 1;
        scene.capsDisplayOn = true;
        const QImage with = paint(defaultLook(), scene, { 800, 600 }, 120, light, light);
        check(without.copy(0, 0, 800, 498) == with.copy(0, 0, 800, 498), "nothing else changes");
        check(!anyPixel(without, pillBox, Qt::white, 40), "no display, nothing at the bottom");
        check(anyPixel(with, pillBox, Qt::white, 40), "the display at the bottom, in white");
        check(near(at(with, 400, 503), over(QColor(32, 32, 32), 230, at(without, 400, 503)), 3), "on a dark pill");
        check(near(at(with, 400, 549), over(QColor(32, 32, 32), 230, at(without, 400, 549)), 3), "52 tall");
        check(near(at(with, 400, 554), at(without, 400, 554)), "48 from the bottom");
        // At least 180 wide and in the middle; a wider font widens it.
        int left = -1;
        int right = -1;
        for (int x = 0; x < 800; ++x) {
            if (!near(at(with, x, 526), at(without, x, 526), 20)) {
                left = left < 0 ? x : left;
                right = x;
            }
        }
        check(left >= 0 && right - left + 1 >= 179 && std::abs((left + right + 1) - 800) <= 2,
            "at least 180 wide, in the middle");
    }
    // Expressive: the field's surface container highest, its ink.
    Scene scene = loginScene();
    scene.capsDisplay = 1;
    const Look look = expressiveLook();
    QImage image = paint(look, scene);
    check(near(at(image, 400, 503), look.surfaceContainerHighest, 3), "expressive: surface container highest");
    check(anyPixel(image, pillBox, look.onSurface, 30), "expressive: the text in on surface");
    // After a failed sign-in with Caps Lock on, the message and the warning
    // reach the bottom: the pill goes below the warning, never over it.
    for (const Look& each : { defaultLook(), expressiveLook() }) {
        Scene warned = loginScene();
        warned.message = QStringLiteral("The password is incorrect. Try again.");
        warned.capsLock = true;
        const QImage plain = paint(each, warned);
        int warningBottom = -1;
        for (int y = 0; y < 600; ++y) {
            if (anyPixel(plain, QRect(0, y, 800, 1), QColor(0xfc, 0xe1, 0x00), 40)) {
                warningBottom = y;
            }
        }
        check(warningBottom > 0, "the warning is drawn");
        warned.capsDisplay = 1;
        const QImage both = paint(each, warned);
        check(both.copy(0, 0, 800, warningBottom + 1) == plain.copy(0, 0, 800, warningBottom + 1),
            "the pill leaves the warning alone");
        check(!(both == plain), "and still shows");
    }
    // Half faded: halfway to what is behind.
    const QColor behind = at(paint(look, loginScene()), 400, 503);
    scene.capsDisplay = 0.5;
    image = paint(look, scene);
    check(near(at(image, 400, 503), over(look.surfaceContainerHighest, 128, behind), 4), "half faded");

    // The arrow: filled with a bar when on, an outline when off.
    QImage arrow(48, 48, QImage::Format_RGB32);
    for (const bool on : { true, false }) {
        arrow.fill(Qt::black);
        QPainter p(&arrow);
        p.setRenderHint(QPainter::Antialiasing);
        vela::lock::paintCapsArrow(p, QRectF(0, 0, 48, 48), Qt::white, on);
        p.end();
        check(near(at(arrow, 24, 28), Qt::white, 10) == on, on ? "on: a filled arrow" : "off: an outline");
        if (on) {
            check(near(at(arrow, 24, 35), Qt::black, 10) && near(at(arrow, 24, 40), Qt::white, 10),
                "on: a bar under it, apart");
        } else {
            check(near(at(arrow, 24, 41), Qt::white, 10) && near(at(arrow, 24, 46), Qt::black, 10),
                "off: the outline closed at the bottom, no bar");
        }
        check(near(at(arrow, 24, 0), Qt::black, 10) && anyPixel(arrow, QRect(20, 2, 9, 6), Qt::white, 60),
            "the arrow's tip at the top");
    }

    // Whole for the hold, then down to nothing; at once without a fade.
    check(vela::lock::capsDisplayOpacity(0, 1500, 200) == 1, "whole when shown");
    check(vela::lock::capsDisplayOpacity(1499, 1500, 200) == 1, "whole until the hold ends");
    check(qFuzzyCompare(vela::lock::capsDisplayOpacity(1600, 1500, 200), 0.5), "half way through the fade");
    check(vela::lock::capsDisplayOpacity(1700, 1500, 200) == 0, "gone after the fade");
    check(vela::lock::capsDisplayOpacity(1500, 1500, 0) == 0, "no fade: gone at once");
}

// The clock: the default look's white, the expressive primary on a dark
// wallpaper and dark ink where the wallpaper stays light.
void testClock()
{
    // With no installed fonts Qt uses square glyphs. The time then shrinks
    // to fit, bringing the white date into a fixed-height sample of the time.
    Scene timeOnly = clockScene();
    timeOnly.dateFormat.clear();
    const QRect timeBox(0, 0, 800, 600);
    const QColor behind = dimmed(wallpaper, 60);
    const Look plain = defaultLook();
    QImage image = paint(plain, timeOnly);
    check(near(at(image, 5, 5), behind), "the clock is on the wallpaper, dimmed less");
    check(anyPixel(image, timeBox, over(Qt::white, 240, behind), 1), "the default time in white");

    const Look look = expressiveLook();
    image = paint(look, timeOnly);
    const QColor expected = vela::lock::clockColor(look.primary, dimmed(wallpaperBlurred, 60));
    check(expected == look.primary, "on a dark wallpaper the clock is primary");
    check(anyPixel(image, timeBox, look.primary), "the expressive time in primary");
    check(!anyPixel(image, timeBox, over(Qt::white, 240, behind), 1), "not in the default white");

    image = paint(look, timeOnly, { 800, 600 }, 120, QColor(235, 235, 235), QColor(235, 235, 235));
    check(anyPixel(image, timeBox, Qt::black), "dark ink on a uniformly light wallpaper");
    check(!anyPixel(image, timeBox, look.primary), "no primary there");

    // The clock is over the sharp wallpaper: its color is read against that
    // one, a small bright detail included, not against the blurred one.
    image = paint(look, timeOnly, { 800, 600 }, 120, wallpaperBlurred, wallpaper, QRect(399, 100, 3, 3));
    check(!anyPixel(image, timeBox, look.primary), "a bright detail behind the time: no primary");
    image = paint(look, timeOnly, { 800, 600 }, 120, QColor(235, 235, 235));
    check(anyPixel(image, timeBox, look.primary),
        "a light blurred wallpaper, not shown behind the clock, changes nothing");
}

// A narrow output: the time and the date below it shrink to 90% of its
// width, in both looks.
void testNarrowOutput()
{
    for (const Look& look : { defaultLook(), expressiveLook() }) {
        Scene scene = clockScene();
        scene.timeFormat = QStringLiteral("hh:mm AP");
        QImage image = paint(look, scene, { 300, 600 });
        const QColor behind = dimmed(wallpaper, 60);
        // Check the edges through both lines, regardless of the font's height.
        const auto fits = [&behind](const QImage& picture) {
            for (int y = 72; y < picture.height(); ++y) {
                for (const int x : { 0, 1, 2 }) {
                    if (!near(picture.pixelColor(x, y), behind, 1)
                        || !near(picture.pixelColor(picture.width() - 1 - x, y), behind, 1)) {
                        return false;
                    }
                }
            }
            return true;
        };
        const bool inside = fits(image);
        // 250 wide: the date does not fit unshrunk in an ordinary font, and
        // still fits at its smallest size (12) in the boxes Qt draws when
        // no font is installed, one per letter and as wide as the size.
        check(fits(paint(look, scene, { 250, 600 })),
            look.expressive ? "the expressive date fits a narrower output" : "the date fits a narrower output");
        check(inside, look.expressive ? "the expressive time fits a narrow output" : "the time fits a narrow output");
        check(anyPixel(image, QRect(15, 72, 270, 200), behind, 0) && image.pixelColor(150, 5) == image.pixelColor(5, 5),
            "the rest of the narrow output is the wallpaper");
    }
}

// At 200% everything is twice as large, at the same logical places.
void testScale()
{
    const Look look = expressiveLook();
    const QImage image = paint(look, loginScene(), { 800, 600 }, 240);
    check(image.size() == QSize(1600, 1200), "the buffer in physical pixels");
    check(near(at(image, 400, 195, 2), look.primaryContainer), "the avatar at its logical place");
    check(near(at(image, 490, 434, 2), look.surfaceContainerHighest), "the field at its logical place");
    check(near(at(image, 251, 411, 2), dimmed(wallpaperBlurred, 110)), "the pill's corner at its logical place");
}

void testLoginGeometry()
{
    for (const Look& look : { defaultLook(), expressiveLook() }) {
        Scene scene = loginScene(100);
        scene.keyboardAvailable = true;
        scene.layout = QStringLiteral("US");
        scene.capsLock = true;
        scene.capsDisplay = 1;
        scene.message = QStringLiteral("The password is incorrect. Try again.");
        scene.displayName = QString(200, QLatin1Char('A'));
        for (const QSize size : { QSize(1920, 1080), QSize(260, 440), QSize(640, 320), QSize(300, 240) }) {
            scene.keyboardHeight = size.height() == 240 ? 90 : 0;
            const auto g = loginGeometry(size, look, scene);
            const QRectF room(0, 0, size.width(), size.height() - scene.keyboardHeight);
            if (size.width() == 1920) {
                check(
                    g.avatar == QRectF(885, 324, 150, 150) && g.field.top() == 554, "desktop login keeps its position");
            }
            const QRectF submit = submitRect(size, look, scene);
            const QRectF toggle = keyboardButtonRect(size, look, scene);
            const QRectF text = fieldRect(size, look, scene);
            check(room.contains(submit) && room.contains(toggle) && room.contains(text), "controls fit above keyboard");
            check(
                !submit.intersects(toggle) && !submit.intersects(text) && !toggle.intersects(text), "distinct targets");
            check(room.contains(g.feedback) && g.feedback.top() > g.field.bottom(), "feedback fits below field");
            check(!g.avatar.intersects(loginDamage(size, look, scene)), "typing leaves the portrait alone");
            const QImage image = paint(look, scene, size);
            const QColor ink = look.expressive ? look.onSurface : QColor(Qt::white);
            check(anyPixel(image, submit.toAlignedRect(), ink, 30) && anyPixel(image, toggle.toAlignedRect(), ink, 30),
                "submit arrow and keyboard icon inside their targets");
            check(anyPixel(image, g.feedback.toAlignedRect(), QColor(0xfc, 0xe1, 0x00), 50), "Caps warning fits");
            check(anyPixel(image, g.feedback.toAlignedRect(), Qt::white, 60), "error visible with Caps warning");
            const QRectF below(0, g.feedback.bottom(), size.width(), room.bottom() - g.feedback.bottom());
            check(anyPixel(image, below.toAlignedRect(), ink, 40), "Caps pill clear of the warning");
            if (scene.keyboardHeight > 0) {
                const QRect reserved(0, int(room.bottom()), size.width(), int(scene.keyboardHeight));
                check(!anyPixel(image, reserved, ink, 60), "no login text or buttons inside the keyboard");
            }
        }
        scene.mode = Mode::Checking;
        check(submitRect({ 800, 600 }, look, scene).isEmpty() && keyboardButtonRect({ 800, 600 }, look, scene).isEmpty()
                && fieldRect({ 800, 600 }, look, scene).isEmpty(),
            "checking cannot be clicked");
    }
}

void testDamage()
{
    const QSize size(727, 523);
    for (const Look& look : { defaultLook(), expressiveLook() }) {
        for (const uint32_t scale : { 120u, 150u, 180u }) {
            Scene scene = loginScene();
            // Avoid differences between cold and cached font rasterization
            // of the initial in the unchanged part of a fractional frame.
            scene.avatar = QImage(12, 12, QImage::Format_RGB32);
            scene.avatar.fill(Qt::cyan);
            scene.layout = QStringLiteral("English (US)");
            scene.message = QStringLiteral("The password is incorrect. Try again.");
            scene.capsLock = true;
            scene.capsDisplay = 1;
            scene.keyboardAvailable = true;
            QImage frame = paint(look, scene, size, scale);
            QImage background(frame.size(), QImage::Format_RGB32);
            background.fill(wallpaperBlurred);
            scene.passwordEmpty = false;
            scene.passwordChars = 80;
            scene.passwordSelected = true;
            scene.message.clear();
            scene.layout = QStringLiteral("IT");
            vela::lock::paint(frame, {}, background, size, scale, look, scene, loginDamage(size, look, scene));
            check(frame == paint(look, scene, size, scale),
                "clipped password edit equals a fresh frame at " + std::to_string(scale));
        }
    }
}

void testControlsAndAvatar()
{
    const Look look = defaultLook();
    Scene scene = loginScene();
    scene.avatar = QImage(200, 80, QImage::Format_RGB32);
    scene.avatar.fill(Qt::red);
    QPainter painter(&scene.avatar);
    painter.fillRect(QRect(60, 0, 80, 80), Qt::cyan);
    painter.end();
    QImage image = paint(look, scene);
    check(near(at(image, 400, 255), Qt::cyan) && near(at(image, 337, 255), Qt::cyan), "portrait center crop");
    check(near(at(image, 330, 185), dimmed(wallpaperBlurred, 110)), "round portrait");
    scene.layout = QStringLiteral("IT");
    const QRect field = fieldRect({ 800, 600 }, look, scene).toAlignedRect();
    check(image.copy(field) != paint(look, scene).copy(field), "keyboard layout in the field");
    scene = clockScene();
    const QSize size(800, 600);
    check(mediaRect(size, look, scene).isEmpty(), "no media targets by default");
    scene.mediaControls = true;
    const QRectF media = mediaRect(size, look, scene);
    image = paint(look, scene);
    for (int i = 0; i < 3; ++i) {
        const double segment = media.width() / 3;
        const QRectF box(media.left() + i * segment, media.top(), segment, media.height());
        check(anyPixel(image, box.toAlignedRect(), Qt::white, 40), "one icon per media button");
    }
    scene.battery = QStringLiteral("42%  1:55");
    const QRect battery(600, 0, 200, 60);
    check(image.copy(battery) != paint(look, scene).copy(battery), "battery in the top right");
    image = paint(look, scene);
    scene.charging = true;
    check(image.copy(battery) != paint(look, scene).copy(battery), "charging changes the icon");
    scene.mode = Mode::Login;
    check(mediaRect(size, look, scene).isEmpty(), "media targets only on the clock");
}

void testTransition()
{
    const Look look = defaultLook();
    Scene scene = loginScene();
    scene.loginProgress = 0;
    check(paint(look, scene) == paint(look, clockScene()), "transition starts at the clock");
    scene.loginProgress = 0.5;
    const QColor mixed = dimmed(over(wallpaperBlurred, 128, wallpaper), 85);
    check(near(at(paint(look, scene), 5, 5), mixed), "transition blends the two cached wallpapers");
    scene.mode = Mode::Checking;
    QImage frame(800, 600, QImage::Format_RGB32);
    frame.fill(Qt::red);
    vela::lock::paint(frame, {}, {}, frame.size(), 120, look, scene);
    check(near(at(frame, 5, 5), dimmed(QColor(6, 24, 45), 110)), "opaque fallback while artwork loads");
    QImage sharp(frame.size(), QImage::Format_RGB32);
    sharp.fill(wallpaper);
    vela::lock::paint(frame, sharp, {}, frame.size(), 120, look, scene);
    check(near(at(frame, 5, 5), dimmed(wallpaper, 110)), "sharp fallback before the blur is ready");
}

void testBrightClock()
{
    for (const Look& look : { defaultLook(), expressiveLook() }) {
        for (const uint32_t scale : { 120u, 150u, 180u }) {
            const QImage image = paint(look, clockScene(), { 800, 600 }, scale, wallpaperBlurred, Qt::white);
            check(near(at(image, 5, 5), dimmed(Qt::white, 60)), "no extra dimming away from clock");
            // Locate the date by comparing with a clock containing only the
            // time. Both line heights depend on the platform font metrics.
            Scene timeOnly = clockScene();
            timeOnly.dateFormat.clear();
            const QImage digits = paint(look, timeOnly, { 800, 600 }, scale, wallpaperBlurred, Qt::white);
            const int background = qRed(image.pixel(5, 5));
            int timeInk = background;
            int dateInk = background;
            int lastTimeRow = -1;
            int firstDateRow = image.height();
            for (int y = 0; y < image.height(); ++y) {
                for (int x = 0; x < image.width(); ++x) {
                    const int time = qRed(digits.pixel(x, y));
                    const int full = qRed(image.pixel(x, y));
                    if (time != background) {
                        timeInk = std::min(timeInk, time);
                        lastTimeRow = y;
                    }
                    if (time != full) {
                        dateInk = std::min(dateInk, full);
                        firstDateRow = std::min(firstDateRow, y);
                    }
                }
            }
            for (int ink : { timeInk, dateInk }) {
                check(ink < 15 && background == 195
                        && vela::lock::contrast(QColor(background, background, background), QColor(ink, ink, ink))
                            >= 4.5,
                    "time and date readable on white");
            }
            check(lastTimeRow >= 0 && firstDateRow > lastTimeRow && firstDateRow < image.height(),
                "date is visible below the time");
            if (firstDateRow < 2 || firstDateRow >= image.height()) {
                continue;
            }
            const int width = int(30 * scale / 120);
            const QRect stripe((image.width() - width) / 2, firstDateRow - 2, width,
                std::min(width, image.height() - firstDateRow + 2));
            const QImage mixed = paint(look, clockScene(), { 800, 600 }, scale, wallpaperBlurred, wallpaper, stripe);
            const QColor shade = mixed.pixelColor(stripe.center().x(), firstDateRow - 1);
            check(vela::lock::contrast(Qt::white, shade) >= 4.5, "bright stripe under the date is locally darkened");
        }
    }
}

void testBrightLogin()
{
    Scene scene = loginScene();
    scene.message = QStringLiteral("The password is incorrect. Try again.");
    scene.capsLock = true;
    const Look look = defaultLook();
    const QImage image = paint(look, scene, { 800, 600 }, 120, Qt::white);
    const auto g = loginGeometry({ 800, 600 }, look, scene);
    for (const QRectF& box : { g.name, fieldRect({ 800, 600 }, look, scene), g.feedback }) {
        check(anyPixel(image, box.toAlignedRect(), Qt::black, 16), "dark login ink on a bright wallpaper");
    }
    check(
        vela::lock::contrast(at(image, 5, 5), Qt::black) >= 4.5, "login ink contrasts against white dimmed for login");
    check(near(at(paint(look, loginScene(1), { 800, 600 }, 120, Qt::white), 267, 430), Qt::black), "dark dot on white");
    check(near(at(image, 261, 430), Qt::black), "dark caret on white");
}

} // namespace

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    testDefaultLogin();
    testExpressiveLogin();
    testPasswordDots();
    testPasswordCaret();
    testSelection();
    testMessage();
    testCapsLock();
    testRecoveryHasNoField();
    testCapsDisplay();
    testClock();
    testNarrowOutput();
    testScale();
    testLoginGeometry();
    testDamage();
    testControlsAndAvatar();
    testTransition();
    testBrightClock();
    testBrightLogin();
    if (failures == 0) {
        std::cout << "lock drawing: all tests passed\n";
    }
    return failures == 0 ? 0 : 1;
}
