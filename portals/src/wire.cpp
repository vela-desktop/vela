// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "wire.h"

#include <QFile>
#include <QJsonDocument>
#include <QtEndian>

namespace vela::chooser {

QByteArray encode(const QJsonObject& object)
{
    const auto data = QJsonDocument(object).toJson(QJsonDocument::Compact);
    if (data.size() > maxPayload || object.isEmpty()) {
        return {};
    }
    QByteArray bytes("VFC1");
    bytes.resize(headerSize);
    qToBigEndian(quint32(data.size()), bytes.data() + 4);
    return bytes + data;
}

Frame take(QByteArray& buffer, QJsonObject& message)
{
    if (buffer.size() < headerSize) {
        return Frame::More;
    }
    const quint32 size = qFromBigEndian<quint32>(buffer.constData() + 4);
    if (!buffer.startsWith("VFC1") || size == 0 || size > maxPayload) {
        return Frame::Invalid;
    }
    if (buffer.size() < size + headerSize) {
        return Frame::More;
    }
    message = QJsonDocument::fromJson(buffer.mid(headerSize, size)).object();
    buffer.remove(0, headerSize + size);
    return message.isEmpty() ? Frame::Invalid : Frame::Ready;
}

QString localText(const QByteArray& path)
{
    const auto text = QFile::decodeName(path);
    return QFile::encodeName(text) == path ? text : QString();
}

bool isName(const QByteArray& bytes)
{
    return !bytes.isEmpty() && bytes != "." && bytes != ".." && !bytes.contains('/') && !bytes.contains('\0');
}

bool isAbsolute(const QByteArray& bytes)
{
    return bytes.startsWith('/') && !bytes.startsWith("//") && !bytes.contains('\0');
}

QByteArray unbase64(const QString& encoded)
{
    return QByteArray::fromBase64(encoded.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
}

} // namespace vela::chooser
