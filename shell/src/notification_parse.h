// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Untrusted notification markup sanitization and raw image-data decoding
// (org.freedesktop.Notifications). Kept independent of QtDBus and QtQuick so
// both vela-shell and libFuzzer run the exact same parsers.

#include <QByteArray>
#include <QImage>
#include <QString>

// The body markup the shell shows (spec 1.2, "body-markup"): <b>, <i>, <u>
// and <a href> with an http, https or mailto link stay; any other tag,
// <img> included, is shown as text. The bounded result goes to Text.StyledText,
// which would otherwise load an <img src> from anywhere.
QString sanitizeNotificationBody(const QString& body);

// Bounds on what a client on the bus can make the shell keep.
constexpr int maxNotificationSummaryChars = 512;
constexpr int maxNotificationBodyChars = 4096;
constexpr int maxNotificationHistory = 100; // the oldest leave the center

// The display-sized icon of an "image-data" hint, (iiibiiay) in the spec;
// null if the fields don't describe a buffer that holds them. The data comes
// from any client on the session bus: every size is checked before a byte is
// read, and images larger than maxNotificationImageSide on a side are refused.
constexpr int maxNotificationImageSide = 4096;
QImage decodeNotificationImage(
    int width, int height, int rowStride, int bitsPerSample, int channels, const QByteArray& pixels);
