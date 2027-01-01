// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "importmetadata.h"

#include <QJsonArray>

#include <functional>

struct _GCancellable;

namespace vela::secrets {

QJsonArray listArchives();

// The source and its private bus live only for this call. Process at most one
// secret at a time. Returning false stops the import, preserving prior copies.
using CopyItem = std::function<bool(const ImportMetadata&, QByteArrayView)>;
enum class ArchiveResult { Unavailable, Interrupted, Complete };
ArchiveResult readArchive(
    const QString& id, QByteArrayView password, _GCancellable* cancel, const CopyItem& copy, int& skipped, int& failed);

} // namespace vela::secrets
