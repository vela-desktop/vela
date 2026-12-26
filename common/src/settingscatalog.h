// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QString>
#include <QAnyStringView>

#include <span>

// The pages of Vela's Settings and what its search finds in them, shared by
// Settings (its navigation and its search box) and the shell (Start's search,
// docs/start-menu.md §4.4), so that the two never call a page differently.
// The texts are in English, marked for translation in their own context
// (SettingsCatalog::context): translate() gives them in the user's language.
namespace SettingsCatalog {

inline constexpr char context[] = "SettingsCatalog";

struct Page {
    const char* id = ""; // what `vela-settings --page` takes
    const char* title = "";
    const char* parent = ""; // "" for a section of the navigation
    const char* file = ""; // Settings' QML file for it
    const char* icon = "";
    // Found by Start's search: false for pages that need something chosen
    // first (a sound device, an app in Default apps).
    bool searchable = false;
    bool needsTouchscreen = false;
};

// Something to find: a page, or a setting on it.
struct Entry {
    const char* page;
    const char* reveal; // what the page should show once open ("" for nothing)
    const char* text;
    const char* keywords; // separated by spaces
};

std::span<const Page> pages();
std::span<const Entry> entries();
const Page* page(QAnyStringView id);

// A text of the catalogue in the user's language.
QString translate(const char* text);

// Where a page is, translated: its parents' titles from the section down,
// separated by " › " ("System › Display" for Night light); empty for a
// section.
QString location(QAnyStringView pageId);

} // namespace SettingsCatalog
