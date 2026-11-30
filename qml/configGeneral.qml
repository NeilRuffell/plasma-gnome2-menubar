import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.iconthemes as KIconThemes
import org.kde.kirigami as Kirigami

Kirigami.FormLayout {
    id: root

    property alias cfg_showIcons: showIcons.checked
    property alias cfg_showSessionActions: showSessionActions.checked
    property alias cfg_showDistributionIcon: showDistributionIcon.checked
    property alias cfg_distributionIcon: iconName.text
    property int cfg_distributionIconSize: 0
    property int cfg_menuIconSize: 0
    property int cfg_menuFontPercent: 100

    readonly property var iconSizes: [
        { label: i18n("Default"), value: 0 },
        { label: i18n("%1 px", 16), value: 16 },
        { label: i18n("%1 px", 22), value: 22 },
        { label: i18n("%1 px", 24), value: 24 },
        { label: i18n("%1 px", 32), value: 32 }
    ]

    function indexForValue(entries, value) {
        return Math.max(0, entries.findIndex(entry => entry.value === value))
    }

    QQC2.CheckBox {
        id: showDistributionIcon
        text: i18n("Show icon before Applications")
    }

    RowLayout {
        Kirigami.FormData.label: i18n("Applications icon:")
        enabled: showDistributionIcon.checked

        Kirigami.Icon {
            source: iconName.text || "start-here"
            implicitWidth: Kirigami.Units.iconSizes.medium
            implicitHeight: implicitWidth
            Layout.preferredWidth: implicitWidth
            Layout.preferredHeight: implicitHeight
        }

        QQC2.TextField {
            id: iconName
            Layout.fillWidth: true
            placeholderText: "start-here"
        }

        QQC2.Button {
            text: i18n("Choose…")
            onClicked: iconDialog.open()
        }

        QQC2.Button {
            icon.name: "edit-undo"
            Accessible.name: i18n("Reset to default icon")
            onClicked: iconName.text = "start-here"
        }
    }

    KIconThemes.IconDialog {
        id: iconDialog
        onAccepted: {
            if (iconDialog.iconName !== "") {
                root.cfg_distributionIcon = iconDialog.iconName
            }
        }
    }

    QQC2.ComboBox {
        Kirigami.FormData.label: i18n("Applications icon size:")
        enabled: showDistributionIcon.checked
        model: root.iconSizes
        textRole: "label"
        valueRole: "value"
        currentIndex: root.indexForValue(root.iconSizes, root.cfg_distributionIconSize)
        onActivated: root.cfg_distributionIconSize = currentValue
    }

    QQC2.CheckBox {
        id: showSessionActions
        text: i18n("Show session and power actions in System menu")
    }

    QQC2.CheckBox {
        id: showIcons
        text: i18n("Show icons beside menu items")
    }

    QQC2.ComboBox {
        Kirigami.FormData.label: i18n("Dropdown icon size:")
        enabled: showIcons.checked
        model: root.iconSizes
        textRole: "label"
        valueRole: "value"
        currentIndex: root.indexForValue(root.iconSizes, root.cfg_menuIconSize)
        onActivated: root.cfg_menuIconSize = currentValue
    }

    QQC2.ComboBox {
        id: fontSize
        Kirigami.FormData.label: i18n("Dropdown font size:")
        readonly property var fontSizes: [
            { label: i18n("System default (100%)"), value: 100 },
            { label: "110%", value: 110 },
            { label: "125%", value: 125 },
            { label: "150%", value: 150 }
        ]
        model: fontSizes
        textRole: "label"
        valueRole: "value"
        currentIndex: root.indexForValue(fontSizes, root.cfg_menuFontPercent)
        onActivated: root.cfg_menuFontPercent = currentValue
    }
}
