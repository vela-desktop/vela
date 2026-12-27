// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QJsonObject>
#include <QMap>
#include <QString>

#include <optional>

namespace vela::secrets {

using Attributes = QMap<QString, QString>;

struct ImportMetadata {
    QString label;
    Attributes attributes;
    QString contentType;
    bool decodeBase64 = false;
};

// Only for entries from oo7's KWallet migration. The sidecar belongs to that
// same wallet. Skip an entry if its metadata cannot be restored unambiguously.
std::optional<ImportMetadata> kwalletMetadata(
    const QString& label, const Attributes& attributes, const QJsonObject& sidecar);

// The subset an application will look up, for detecting collisions. Never
// replace the stored attributes with the result of this function.
Attributes lookupAttributes(const Attributes& attributes);

} // namespace vela::secrets
