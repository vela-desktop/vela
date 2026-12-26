// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Plain text by default, including user and service supplied names.
// Let descriptions grow. Single-line controls set an elision mode.
Text {
    id: label
    enum Role { Body, Caption, Detail, LargeBody, Label, Subtitle, Title, Initial, Indicator }
    property int role: RoleText.Body
    property bool secondary: role === RoleText.Caption || role === RoleText.Detail || role === RoleText.Indicator

    textFormat: Text.PlainText
    color: secondary ? Theme.textSecondary : Theme.text
    font.pixelSize: {
        switch (role) {
        case RoleText.Caption: return Theme.fontCaption
        case RoleText.Detail: return Theme.fontCaption + 1
        case RoleText.LargeBody: return Theme.fontBodyLarge
        case RoleText.Subtitle: return Theme.fontSubtitle
        case RoleText.Title: return Theme.fontTitle
        case RoleText.Initial: return Math.max(14, Theme.fontTitle - 2)
        case RoleText.Indicator: return Math.max(9, Theme.fontCaption - 1)
        default: return Theme.fontBody
        }
    }
    font.weight: role === RoleText.Label || role === RoleText.Subtitle
        || role === RoleText.Title || role === RoleText.Initial ? Theme.weightEmphasis : Font.Normal
    wrapMode: elide === Text.ElideNone ? Text.Wrap : Text.NoWrap
    Accessible.role: role === RoleText.Title || role === RoleText.Subtitle ? Accessible.Heading : Accessible.StaticText
}
