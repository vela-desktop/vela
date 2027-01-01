// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QByteArray>
#include <QJsonObject>

namespace vela::chooser {

// The broker and chooser share private pipes. Only the broker speaks
// D-Bus. A frame carries compact JSON after its protocol tag and size.
inline constexpr qsizetype maxPayload = 4 * 1024 * 1024;
inline constexpr qsizetype headerSize = 8;
enum class Frame { More, Ready, Invalid };

QByteArray encode(const QJsonObject& object);
Frame take(QByteArray& buffer, QJsonObject& message);

// Linux file names are bytes. Never turn an undecodable path into the
// name of an unrelated file containing replacement characters.
QString localText(const QByteArray& path);
bool isName(const QByteArray& bytes);
bool isAbsolute(const QByteArray& bytes);
QByteArray unbase64(const QString& encoded);

} // namespace vela::chooser
