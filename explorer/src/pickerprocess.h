// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace vela::controls {
class Application;
}

namespace vela::files {

// Run a single independent picker on the broker's private pipes.
int runPicker(controls::Application& ui);

} // namespace vela::files
