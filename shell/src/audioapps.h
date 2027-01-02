// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// How the shell and Settings name the apps that play or record
// (docs/audio.md §5.2): a stream's ids matched to a .desktop file with the
// same rules in both processes (AppModel::resolveApplication).

#include "appmodel.h"
#include "audio.h"

inline vela::audio::Audio::AppResolver audioAppResolver(const AppModel& apps)
{
    return [&apps](const vela::audio::AppIdentity& id) {
        for (const QString& candidate : { id.portalAppId, id.id, id.binary, id.name }) {
            if (const auto* app = apps.resolveApplication(candidate)) {
                return vela::audio::AppInfo { app->id, app->name, app->icon };
            }
        }
        return vela::audio::AppInfo {};
    };
}
