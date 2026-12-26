// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <istream>
#include <string>
#include <string_view>
#include <utility>

namespace vela::polkit {

// Only an exact catalog suffix can select a locale. Never pass text from
// vela.conf directly to LANG or to polkitd.
inline std::string readLocale(std::istream& file)
{
    static constexpr std::pair<std::string_view, std::string_view> locales[] {
#ifdef VELA_POLKIT_LOCALES
#include "vela_polkit_locales.inc"
#else
        // A standalone agent has no Qt catalogs. Keep its historical choices.
        { "en", "en_US.UTF-8" },
        { "it", "it_IT.UTF-8" },
        { "pt", "pt_BR.UTF-8" },
        { "de", "de_DE.UTF-8" },
#endif
    };
    std::string line;
    std::string value;
    while (std::getline(file, line)) {
        line.erase(0, line.find_first_not_of(" \t"));
        // "lingua=" is the old name (common/src/language.h).
        if (line.starts_with("language=") || line.starts_with("lingua=")) {
            value = line.substr(line.find('=') + 1);
            value.erase(0, value.find_first_not_of(" \t"));
            value.erase(value.find_last_not_of(" \t\r") + 1);
        }
    }
    for (const auto& [code, locale] : locales) {
        if (value == code) {
            return std::string(locale);
        }
    }
    return {};
}

} // namespace vela::polkit
