// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace vela::secrets {

// One operation per process. The UI supplies the unique D-Bus name in
// SECRET_SERVICE_BUS_NAME before libsecret initializes its session.
int runWorker();

} // namespace vela::secrets
