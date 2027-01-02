// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

class QString;
class QWindow;

namespace vela::files {

// The portal puts each picker in a separate process with one top level.
// Import a Wayland parent before the first buffer when possible. A missing
// or stale handle still leaves the user a working picker.
void showPicker(QWindow* window, const QString& parent, bool modal);

} // namespace vela::files
