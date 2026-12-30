// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>

#include <functional>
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
bool matchesLookup(const Attributes& attributes, const Attributes& lookup);

enum class ImportAction { Copy, Skip, Fail };
struct ImportEntry {
    ImportMetadata metadata;
    ImportAction action = ImportAction::Copy;
};

// Pass a sidecar (possibly empty) only for KWallet. Normalize the entire
// source before copying anything. On cancellation discard the partial plan.
bool prepareImport(QList<ImportEntry>& entries, const QJsonObject* sidecar, const std::function<bool()>& cancelled);

} // namespace vela::secrets
