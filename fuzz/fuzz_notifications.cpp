// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Desktop notification markup sanitizer and raw D-Bus image-data decoder
// (shell/src/notification_parse.cpp): bytes sent by any app on the session bus.

#include "fuzz.h"
#include "notification_parse.h"

#include <QByteArray>
#include <QImage>
#include <QString>
#include <QStringView>

#include <algorithm>
#include <cstring>

namespace {

int readInt32(const uint8_t *p)
{
    uint32_t value = 0;
    std::memcpy(&value, p, sizeof(value));
    return static_cast<int>(value);
}

bool isAllowedSimpleTag(QStringView tag)
{
    return tag == u"b" || tag == u"/b" || tag == u"i" || tag == u"/i" || tag == u"u" || tag == u"/u" || tag == u"br"
        || tag == u"br/" || tag == u"br /";
}

// Verify that every angle bracket in the sanitized output belongs to an
// allowlisted tag, every link uses http/https/mailto with properly escaped
// quotes, and all opened <a> tags are closed.
void checkSanitizedMarkup(const QString &out)
{
    if (out.size() > maxNotificationBodyChars) {
        __builtin_trap();
    }
    const QStringView view(out);
    int openLinks = 0;
    for (qsizetype i = 0; i < view.size();) {
        const QChar c = view.at(i);
        if (c == u'>') {
            __builtin_trap();
        }
        if (c != u'<') {
            ++i;
            continue;
        }
        const qsizetype end = view.indexOf(u'>', i + 1);
        if (end < 0) {
            __builtin_trap();
        }
        const QStringView tag = view.sliced(i + 1, end - i - 1);
        if (isAllowedSimpleTag(tag)) {
            i = end + 1;
            continue;
        }
        if (tag == u"/a") {
            if (openLinks == 0) {
                __builtin_trap();
            }
            --openLinks;
            i = end + 1;
            continue;
        }
        if (tag.startsWith(u"a href=\"") && tag.endsWith(u'"') && tag.size() >= 9) {
            const QStringView href = tag.sliced(8, tag.size() - 9);
            const bool allowedScheme = href.startsWith(u"http:", Qt::CaseInsensitive)
                || href.startsWith(u"https:", Qt::CaseInsensitive) || href.startsWith(u"mailto:", Qt::CaseInsensitive);
            if (!allowedScheme || href.contains(u'"') || href.contains(u'\'') || href.contains(u'<')
                || href.contains(u'>')) {
                __builtin_trap();
            }
            ++openLinks;
            i = end + 1;
            continue;
        }
        __builtin_trap();
    }
    if (openLinks != 0) {
        __builtin_trap();
    }
}

void checkDecodedImage(const QImage &image)
{
    constexpr int maxScaledSide = 28 * 16;
    if (!image.isNull()) {
        if (image.width() <= 0 || image.height() <= 0 || image.width() > maxScaledSide
            || image.height() > maxScaledSide) {
            __builtin_trap();
        }
    }
}

} // namespace

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    // 1. Body markup sanitizer and re-sanitization invariants.
    const QString body = QString::fromUtf8(reinterpret_cast<const char *>(data), qsizetype(size));
    const QString sanitized = sanitizeNotificationBody(body);
    checkSanitizedMarkup(sanitized);
    const QString again = sanitizeNotificationBody(sanitized);
    checkSanitizedMarkup(again);

    // 2. Raw D-Bus image-data decoder: untrusted raw header fields, bounded
    // dimensions that reach the row copy, and a valid oversized image that
    // reaches the scaling path.
    if (size >= 20) {
        const int width = readInt32(data);
        const int height = readInt32(data + 4);
        const int rowStride = readInt32(data + 8);
        const int bitsPerSample = readInt32(data + 12);
        const int channels = readInt32(data + 16);
        const QByteArray pixels(reinterpret_cast<const char *>(data + 20), qsizetype(size - 20));
        checkDecodedImage(decodeNotificationImage(width, height, rowStride, bitsPerSample, channels, pixels));

        const int boundedWidth = 1 + (data[0] % 64);
        const int boundedHeight = 1 + (data[1] % 64);
        const int boundedChannels = (data[2] & 1) ? 4 : 3;
        const int boundedStride = boundedWidth * boundedChannels + (data[3] % 16);
        checkDecodedImage(
            decodeNotificationImage(boundedWidth, boundedHeight, boundedStride, 8, boundedChannels, pixels));

        // A valid image past the 448-pixel limit, so the scaling path runs on
        // every input instead of waiting for a header and payload that agree.
        // The long side stays at most 512 and the short one at most 32, which
        // keeps the smooth scaling cheap per run.
        const int longSide = 449 + (data[4] % 64);
        const int shortSide = 1 + (data[5] % 32);
        const bool wide = (data[6] & 1) != 0;
        const int scaledWidth = wide ? longSide : shortSide;
        const int scaledHeight = wide ? shortSide : longSide;
        const int scaledChannels = (data[7] & 1) ? 4 : 3;
        const int scaledStride = scaledWidth * scaledChannels + (data[8] % 16);
        QByteArray scaledPixels(qsizetype(scaledStride) * scaledHeight, Qt::Uninitialized);
        for (qsizetype i = 0; i < scaledPixels.size(); ++i) {
            scaledPixels[i] = pixels.isEmpty() ? char(i) : pixels.at(i % pixels.size());
        }
        const QImage scaled =
            decodeNotificationImage(scaledWidth, scaledHeight, scaledStride, 8, scaledChannels, scaledPixels);
        checkDecodedImage(scaled);
        // A valid image is never refused, and its long side becomes exactly
        // the limit: anything else means the scaling branch was skipped.
        if (scaled.isNull() || std::max(scaled.width(), scaled.height()) != 28 * 16) {
            __builtin_trap();
        }
    }
    return 0;
}
