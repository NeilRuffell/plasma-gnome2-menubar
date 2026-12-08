/*
 * SPDX-FileCopyrightText: 2020 Carson Black <uhhadd@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

import QtQuick
import QtQuick.Controls

import org.kde.kirigami as Kirigami
import org.kde.qqc2desktopstyle.private as StylePrivate

AbstractButton {
    id: controlRoot

    property bool menuIsOpen: false
    property string leadingIcon: ""
    property int requestedIconSize: 0

    signal activated()

    // Preserve the native QMenu press and mouse-grab switching lifecycle.
    hoverEnabled: true
    onHoveredChanged: if (hovered && menuIsOpen) { activated(); }
    onPressed: activated()

    enum State {
        Rest,
        Hover,
        Down
    }

    readonly property int menuState: {
        if (down) {
            return MenuDelegate.State.Down;
        } else if (hovered && !menuIsOpen) {
            return MenuDelegate.State.Hover;
        }
        return MenuDelegate.State.Rest;
    }

    Kirigami.MnemonicData.controlType: Kirigami.MnemonicData.SecondaryControl
    Kirigami.MnemonicData.label: text

    // The Plasma shell's Kirigami theme can have a different palette from
    // Qt Widgets. Supply the application palette's menu-relevant roles to
    // the desktop-style bridge without changing the panel's own theme.
    SystemPalette {
        id: applicationPalette
        colorGroup: SystemPalette.Active
    }

    SystemPalette {
        id: disabledPalette
        colorGroup: SystemPalette.Disabled
    }

    Kirigami.Theme.inherit: false
    Kirigami.Theme.colorSet: Kirigami.Theme.Window
    Kirigami.Theme.textColor: enabled ? applicationPalette.windowText : disabledPalette.windowText
    // Keep the native CE_MenuBarItem painter, but make its idle palette
    // background transparent so the Plasma panel shows through. Preserve
    // the original RGB values and the full palette for interactive states.
    Kirigami.Theme.backgroundColor: controlRoot.menuState === MenuDelegate.State.Rest
        ? Qt.rgba(applicationPalette.window.r, applicationPalette.window.g, applicationPalette.window.b, 0)
        : applicationPalette.window
    Kirigami.Theme.highlightColor: applicationPalette.highlight
    Kirigami.Theme.highlightedTextColor: applicationPalette.highlightedText
    Kirigami.Theme.disabledTextColor: disabledPalette.windowText

    // Use the font and CT_MenuBarItem size hint supplied by the active
    // application style, not Plasma's menubar SVG margins.
    font: nativeItem.font
    implicitWidth: nativeItem.implicitWidth
    implicitHeight: nativeItem.implicitHeight
    padding: 0
    spacing: 0

    TextMetrics {
        id: labelMetrics
        font: nativeItem.font
        text: controlRoot.iconTextPrefix + controlRoot.Kirigami.MnemonicData.plainTextLabel
    }

    TextMetrics {
        id: iconSpaceMetrics
        font: nativeItem.font
        text: "\u00a0"
    }

    FontMetrics {
        id: menuFontMetrics
        font: nativeItem.font
    }

    readonly property real distributionIconSize: requestedIconSize > 0
        ? requestedIconSize : Kirigami.Units.iconSizes.sizeForLabels
    readonly property real distributionIconSpace: leadingIcon.length > 0
        ? distributionIconSize + Kirigami.Units.smallSpacing
        : 0

    // Qt draws a centered text-only menubar item. Font-measured nonbreaking
    // spaces reserve the leading icon slot within that text layout, rather
    // than adding an equally large empty slot on the trailing side.
    readonly property string iconTextPrefix: distributionIconSpace > 0
        ? (mirrored ? "\u200f" : "\u200e")
            + "\u00a0".repeat(Math.ceil(distributionIconSpace / Math.max(1, iconSpaceMetrics.advanceWidth)))
        : ""

    Accessible.description: i18nc("@info:usagetip", "Open a menu")

    background: StylePrivate.StyleItem {
        id: nativeItem
        control: controlRoot
        elementType: "menubaritem"
        text: controlRoot.iconTextPrefix + controlRoot.Kirigami.MnemonicData.mnemonicLabel
        hints: ({ "showUnderlined": controlRoot.Kirigami.MnemonicData.active })
        active: true
        enabled: controlRoot.enabled
        hover: controlRoot.menuState === MenuDelegate.State.Hover
        selected: controlRoot.menuState !== MenuDelegate.State.Rest
        sunken: controlRoot.menuState === MenuDelegate.State.Down

        // Include the leading icon reservation only once in the native size hint.
        contentWidth: Math.ceil(labelMetrics.advanceWidth)
        contentHeight: Math.ceil(Math.max(menuFontMetrics.height,
            controlRoot.distributionIconSpace > 0 ? controlRoot.distributionIconSize : 0))
    }

    // The native StyleItem paints the entire heading and its text. This
    // overlay adds only the optional distribution icon, never a second label.
    contentItem: Item {
        Kirigami.Icon {
            id: menuIcon
            visible: controlRoot.leadingIcon.length > 0
            source: controlRoot.leadingIcon
            width: controlRoot.distributionIconSize
            height: width
            anchors.verticalCenter: parent.verticalCenter

            readonly property real nativeMargin: Math.max(0,
                (nativeItem.implicitWidth - nativeItem.contentWidth) / 2)
            x: controlRoot.mirrored
                ? parent.width - width - nativeMargin
                : nativeMargin
        }
    }
}
