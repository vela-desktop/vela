// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_KDE_CONFIG_H
#define VELA_KDE_CONFIG_H

// KDE's configuration files (kdeglobals, kcminputrc) read as KConfig reads
// them, for the compositor (docs/system-appearance.md §2; Settings and the
// shell have common/src/kdeconfig.h, with the same rules).
//
// A name is a cascade of files, most important first: the user's
// ($XDG_CONFIG_HOME, else ~/.config), Plasma's Global Theme defaults
// (kdedefaults/ in it), then the same name in each XDG_CONFIG_DIRS
// directory (/etc/xdg when unset). A more important file overrides the
// others key by key, unless a less important one marks the file ("[$i]" at
// its top), the group ("[group][$i]") or the key ("key[$i]=") immutable.
//
// In each file: lines are trimmed, '#' starts a comment, keys with a locale
// ("key[it]") and subgroups ("[a][b]") are left out, the last line of a key
// wins, "key[$d]" deletes the key over the files below, and KConfig's
// escapes (\s \t \n \r \\ \xNN) are resolved.

#include <stdbool.h>

// The files of `name`, most important first, each allocated: free them with
// vela_kde_files_free(). Bases that aren't absolute don't count. Returns how
// many (0 with *files NULL when no base is usable).
int vela_kde_config_files(
    char ***files, const char *name, const char *config_home, const char *home, const char *config_dirs);
void vela_kde_files_free(char **files, int count);

// The keys of `group` across `files` (most important first): values[i] stays
// empty when no file sets keys[i]. A file that is missing or can't be opened
// is skipped. false when one can't be read to the end, with every value empty
// rather than a mix.
bool vela_kde_read_files(const char *const *files, int count, const char *group, const char *const *keys,
    char (*values)[256], int key_count);

// The same for `name` in this process's environment.
bool vela_kde_read(const char *name, const char *group, const char *const *keys, char (*values)[256], int key_count);

// XDG_CONFIG_DIRS for Vela's session, with Plasma's Global Theme defaults
// (<config home>/kdedefaults) first, as Plasma's session sets it for KDE
// apps: moved there if listed lower, /etc/xdg kept as the fallback when
// `current` (the variable's value) names no other absolute directory. NULL
// when it is already first or no config home is usable; else allocated.
char *vela_kde_session_config_dirs(const char *config_home, const char *home, const char *current);

// Whether KDE's platform plugin for Qt 6 (plasma-integration's
// KDEPlasmaPlatformTheme6.so) is installed: in QT_PLUGIN_PATH
// (`plugin_path`, NULL: unset) or where Arch, Fedora, Debian and Ubuntu put
// Qt's plugins.
bool vela_kde_platform_theme_installed(const char *plugin_path);
// The same in the directories given (NULL-terminated), for the tests.
bool vela_kde_platform_theme_in(const char *plugin_path, const char *const *dirs);

// KConfig's escapes resolved, in place.
void vela_kde_unescape(char *value);

#endif
