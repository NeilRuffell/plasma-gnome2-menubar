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
    // Resting labels use the surrounding panel's palette instead.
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
    Kirigami.Theme.backgroundColor: applicationPalette.window
    Kirigami.Theme.highlightColor: applicationPalette.highlight
    Kirigami.Theme.highlightedTextColor: applicationPalette.highlightedText
    Kirigami.Theme.disabledTextColor: disabledPalette.windowText

    // The delegate's palette is intentionally isolated for native interaction
    // painting. Read the panel colours from its containing GridLayout.
    readonly property color panelTextColor: enabled
        ? parent.Kirigami.Theme.textColor : parent.Kirigami.Theme.disabledTextColor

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
        // Some application styles fill CE_MenuBarItem even at rest. Never
        // composite that opaque fill over the Plasma panel in the idle state.
        visible: controlRoot.menuState !== MenuDelegate.State.Rest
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

    // Resting text is drawn without a background, using the same native font
    // and reserved icon slot. Hover and pressed headings remain native.
    contentItem: Item {
        Text {
            anchors.fill: parent
            visible: controlRoot.menuState === MenuDelegate.State.Rest
            text: controlRoot.iconTextPrefix + controlRoot.Kirigami.MnemonicData.richTextLabel
            textFormat: Text.StyledText
            font: nativeItem.font
            color: controlRoot.panelTextColor
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            renderType: Text.NativeRendering
        }

        Kirigami.Icon {
            id: menuIcon
            visible: controlRoot.leadingIcon.length > 0
            source: controlRoot.leadingIcon
            color: controlRoot.menuState === MenuDelegate.State.Rest
                ? controlRoot.panelTextColor : controlRoot.Kirigami.Theme.textColor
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
