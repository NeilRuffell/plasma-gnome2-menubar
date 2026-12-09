/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import QtQml

import org.kde.kcmutils as KCMUtils
import org.kde.kirigami as Kirigami
import org.kde.plasma.components as PlasmaComponents3
import org.kde.plasma.core as PlasmaCore
import org.kde.plasma.plasmoid
import org.kde.plasma.private.keyboardindicator as KeyboardIndicator
import org.kde.plasma.private.kicker as Kicker
import plasma.applet.org.local.plasma.gnome2menubar

PlasmoidItem {
    id: root

    readonly property bool vertical: Plasmoid.formFactor === PlasmaCore.Types.Vertical

    // Kicker::GroupRole from plasma-workspace/applets/kicker/actionlist.h.
    // ComputerModel explicitly assigns its non-place rows to the translated
    // "Applications" group; KFilePlaces rows forward their real Places group.
    readonly property int kickerGroupRole: Qt.UserRole + 2

    preferredRepresentation: fullRepresentation

    // Normal panel-widget sizing: never expand along the panel's length.
    // The representation below supplies the natural content size.
    Layout.fillWidth: false
    Layout.fillHeight: false
    Layout.minimumWidth: buttonGrid.implicitWidth
    Layout.preferredWidth: buttonGrid.implicitWidth
    Layout.maximumWidth: buttonGrid.implicitWidth
    Layout.minimumHeight: buttonGrid.implicitHeight
    Layout.preferredHeight: buttonGrid.implicitHeight
    Layout.maximumHeight: buttonGrid.implicitHeight
    implicitWidth: buttonGrid.implicitWidth
    implicitHeight: buttonGrid.implicitHeight

    property var kcmEntries: []
    property bool applicationsDirty: true
    property bool placesDirty: true
    property bool systemDirty: true

    // QMenu interprets '&' as a mnemonic marker. All strings supplied by the
    // KDE models here are display labels, so literal ampersands must be escaped
    // before they are handed to QAction/QMenu. This preserves labels such as
    // "Input & Output" and "Mouse & Touchpad" exactly.
    function qMenuText(text) {
        return String(text || "").replace(/&/g, "&&")
    }

    function modelText(sourceModel, row) {
        try {
            return String(sourceModel.data(sourceModel.index(row, 0), Qt.DisplayRole) || "")
        } catch (e) {
            return ""
        }
    }

    function modelIcon(sourceModel, row) {
        try {
            return sourceModel.data(sourceModel.index(row, 0), Qt.DecorationRole)
        } catch (e) {
            return ""
        }
    }

    // Partition one snapshot of Kicker's live hierarchy. Administrative
    // entries are moved, not copied; original model/row pairs still launch
    // through Kicker. Deduplicate Administration by desktop storage ID.
    function collectApplications(sourceModel, administration, seen, shortcuts, depth) {
        const nodes = []
        if (!sourceModel || depth > 8) {
            return nodes
        }

        let pendingSeparator = false
        for (let row = 0; row < sourceModel.count; ++row) {
            const text = sourceModel.labelForRow(row)
            const childModel = sourceModel.modelForRow(row)
            const iconValue = modelIcon(sourceModel, row)
            let node = null

            if (childModel) {
                const children = collectApplications(childModel, administration, seen, shortcuts, depth + 1)
                if (children.length > 0) {
                    node = { kind: "group", text: text, icon: iconValue, children: children }
                }
            } else if (!text || String(text).trim().length === 0) {
                pendingSeparator = nodes.length > 0
            } else {
                const metadata = Plasmoid.applicationMetadata(sourceModel, row)
                const item = { kind: "application", text: text, icon: iconValue,
                               model: sourceModel, row: row }
                // Identify our optional application by desktop ID, not its translated name.
                if (metadata.id === "org.local.kdecontrolcenter.desktop" && !shortcuts.controlCenter) {
                    shortcuts.controlCenter = item
                }
                if (metadata.id === "org.kde.khelpcenter.desktop" && !shortcuts.helpCenter) {
                    shortcuts.helpCenter = item
                }
                if (metadata.administration === true && metadata.id) {
                    const key = String(metadata.id)
                    if (!seen[key]) {
                        seen[key] = true
                        administration.push(item)
                    }
                } else {
                    node = item
                }
            }

            if (node) {
                if (pendingSeparator) {
                    nodes.push({ kind: "separator" })
                    pendingSeparator = false
                }
                nodes.push(node)
            }
        }
        return nodes
    }

    function applicationTrees() {
        const administration = []
        const shortcuts = { controlCenter: null, helpCenter: null }
        const applications = collectApplications(applicationsModel, administration, Object.create(null), shortcuts, 0)
        administration.sort((a, b) => String(a.text).localeCompare(String(b.text)))
        return { applications: applications, administration: administration, controlCenter: shortcuts.controlCenter, helpCenter: shortcuts.helpCenter }
    }

    function appendApplicationNodes(topIndex, parentHandle, nodes) {
        for (const node of nodes) {
            if (node.kind === "group") {
                const handle = Plasmoid.addSubmenu(topIndex, parentHandle, qMenuText(node.text), node.icon)
                if (handle >= 0) {
                    appendApplicationNodes(topIndex, handle, node.children)
                }
            } else if (node.kind === "separator") {
                Plasmoid.addSeparator(topIndex, parentHandle)
            } else {
                Plasmoid.addModelAction(topIndex, parentHandle, qMenuText(node.text), node.icon, node.model, node.row, true, true)
            }
        }
    }

    function appendPreferenceNodes(topIndex, parentHandle, nodes, depth) {
        if (!nodes || depth > 8) {
            return
        }

        for (let i = 0; i < nodes.length; ++i) {
            const node = nodes[i]
            if (node.type === "category") {
                const submenuHandle = Plasmoid.addSubmenu(
                    topIndex,
                    parentHandle,
                    qMenuText(node.name || node.id || i18n("Other")),
                    node.icon || "preferences-system"
                )
                if (submenuHandle >= 0) {
                    appendPreferenceNodes(topIndex, submenuHandle, node.children || [], depth + 1)
                }
            } else {
                const moduleId = String(node.id || "")
                if (moduleId.length > 0) {
                    Plasmoid.addAction(
                        topIndex,
                        parentHandle,
                        qMenuText(node.name),
                        node.icon || "preferences-system",
                        "kcm:" + moduleId,
                        true
                    )
                }
            }
        }
    }

    function rebuildApplications(nodes) {
        const topIndex = 0
        Plasmoid.clearMenu(topIndex)
        appendApplicationNodes(topIndex, 0, nodes)
        applicationsDirty = false
    }

    function rebuildPlaces() {
        const topIndex = 1
        Plasmoid.clearMenu(topIndex)

        let addedPlaces = 0
        for (let row = 0; row < computerModel.count; ++row) {
            const index = computerModel.index(row, 0)
            const groupName = String(computerModel.data(index, root.kickerGroupRole) || "")
            if (groupName === i18n("Applications")) {
                continue
            }

            const text = String(computerModel.data(index, Qt.DisplayRole) || "")
            if (!text) {
                continue
            }

            Plasmoid.addModelAction(
                topIndex,
                0,
                qMenuText(text),
                computerModel.data(index, Qt.DecorationRole),
                computerModel,
                row,
                true,
                false
            )
            addedPlaces += 1
        }

        if (addedPlaces > 0) {
            Plasmoid.addSeparator(topIndex, 0)
        }

        const recentHandle = Plasmoid.addSubmenu(
            topIndex,
            0,
            qMenuText(i18n("Recent Documents")),
            "document-open-recent"
        )

        if (recentDocumentsModel.count === 0) {
            Plasmoid.addAction(topIndex, recentHandle, qMenuText(i18n("No Recent Documents")), "", "", false)
        } else {
            for (let row = 0; row < recentDocumentsModel.count; ++row) {
                // RecentUsageModel is a ForwardingModel whose source is not an
                // AbstractModel, so labelForRow() is empty. KDE exposes the
                // document filename through Qt.DisplayRole instead.
                const text = modelText(recentDocumentsModel, row)
                Plasmoid.addModelAction(
                    topIndex,
                    recentHandle,
                    qMenuText(text),
                    modelIcon(recentDocumentsModel, row),
                    recentDocumentsModel,
                    row,
                    true,
                    false
                )
            }
        }

        placesDirty = false
    }

    function rebuildSystem(administrationNodes, controlCenter, helpCenter) {
        const topIndex = 2
        Plasmoid.clearMenu(topIndex)

        const preferencesHandle = Plasmoid.addSubmenu(
            topIndex,
            0,
            qMenuText(i18n("Preferences")),
            "preferences-desktop"
        )
        appendPreferenceNodes(topIndex, preferencesHandle, kcmEntries, 0)

        const administrationHandle = Plasmoid.addSubmenu(
            topIndex,
            0,
            qMenuText(i18n("Administration")),
            "applications-system"
        )
        if (administrationNodes.length > 0) {
            appendApplicationNodes(topIndex, administrationHandle, administrationNodes)
        } else {
            Plasmoid.addAction(topIndex, administrationHandle, qMenuText(i18n("No Administrative Tools")), "", "", false)
        }

        if (controlCenter) {
            Plasmoid.addModelAction(topIndex, 0, qMenuText(controlCenter.text), controlCenter.icon,
                                    controlCenter.model, controlCenter.row, true, true)
        }

        Plasmoid.addSeparator(topIndex, 0)
        if (helpCenter) {
            Plasmoid.addModelAction(topIndex, 0, qMenuText(i18n("Help and Support")), "help-browser",
                                    helpCenter.model, helpCenter.row, true, true)
        } else {
            Plasmoid.addAction(topIndex, 0, qMenuText(i18n("Help and Support")), "help-browser", "help:online", true)
        }
        if (Plasmoid.canShowAboutKde()) {
            Plasmoid.addAction(topIndex, 0, qMenuText(i18n("About KDE")), "kde", "about:kde", true)
        }
        if (Plasmoid.hasAboutSystem()) {
            Plasmoid.addAction(topIndex, 0, qMenuText(i18n("About this System")), "computer", "kcm:kcm_about-distro", true)
        }

        if (Plasmoid.configuration.showSessionActions && systemActionsModel.count > 0) {
            Plasmoid.addSeparator(topIndex, 0)
            for (let row = 0; row < systemActionsModel.count; ++row) {
                const text = systemActionsModel.labelForRow(row)
                Plasmoid.addModelAction(topIndex, 0, qMenuText(text), modelIcon(systemActionsModel, row), systemActionsModel, row, true, false)
            }
        }

        systemDirty = false
    }

    // Keep all inactive source QMenus populated. Plasma Global Menu switches
    // between already-existing source menus; it does not construct menu trees
    // inside the hover activation path. If an active menu changes underneath
    // us, leave it dirty and rebuild it immediately after it becomes inactive.
    function refreshDirtyMenus() {
        const updateApplications = applicationsDirty && Plasmoid.currentIndex !== 0
        const updateSystem = systemDirty && Plasmoid.currentIndex !== 2
        const trees = updateApplications || updateSystem ? applicationTrees() : null
        if (updateApplications) {
            rebuildApplications(trees.applications)
        }
        if (placesDirty && Plasmoid.currentIndex !== 1) {
            rebuildPlaces()
        }
        if (updateSystem) {
            rebuildSystem(trees.administration, trees.controlCenter, trees.helpCenter)
        }
    }

    function markApplicationsDirty() {
        applicationsDirty = true
        systemDirty = true
        Qt.callLater(root.refreshDirtyMenus)
    }

    function markPlacesDirty() {
        placesDirty = true
        Qt.callLater(root.refreshDirtyMenus)
    }

    function markSystemDirty() {
        systemDirty = true
        Qt.callLater(root.refreshDirtyMenus)
    }

    // Match Plasma's native Kickoff/Kicker context action and launcher.
    Kicker.ProcessRunner {
        id: processRunner
    }

    Plasmoid.contextualActions: [
        PlasmaCore.Action {
            text: i18nc("@action:inmenu launches kmenuedit", "Edit Applications Menu…")
            icon.name: "kmenuedit"
            visible: Plasmoid.immutability !== PlasmaCore.Types.SystemImmutable
            onTriggered: processRunner.runMenuEditor()
        }
    ]

    Kicker.RootModel {
        id: applicationsModel

        autoPopulate: true
        appletInterface: root
        flat: false
        sorted: true
        showSeparators: true
        showTopLevelItems: true
        showAllApps: false
        showAllAppsCategorized: true
        showRecentApps: false
        showRecentDocs: false
        showPowerSession: false

        onRefreshed: root.markApplicationsDirty()
    }

    Kicker.ComputerModel {
        id: computerModel
        appletInterface: root
        systemApplications: []
        onCountChanged: root.markPlacesDirty()
    }

    Kicker.RecentUsageModel {
        id: recentDocumentsModel
        shownItems: Kicker.RecentUsageModel.OnlyDocs
        ordering: Kicker.RecentUsageModel.Recent
        onCountChanged: root.markPlacesDirty()
    }

    Kicker.SystemModel {
        id: systemActionsModel
        onCountChanged: root.markSystemDirty()
    }

    function updateMenuAppearance() {
        Plasmoid.setMenuAppearance(Plasmoid.configuration.menuIconSize,
                                   Plasmoid.configuration.menuFontPercent)
    }

    Component.onCompleted: {
        updateMenuAppearance()
        Plasmoid.showIcons = Plasmoid.configuration.showIcons
        kcmEntries = Plasmoid.preferenceTree()
        applicationsDirty = true
        placesDirty = true
        systemDirty = true
        refreshDirtyMenus()
    }

    Connections {
        target: Plasmoid

        function onCurrentIndexChanged() {
            // Do not put rebuild work on the native menu-switching event itself.
            // Reconcile any source menu that became inactive on the next turn.
            Qt.callLater(root.refreshDirtyMenus)
        }

        function onActionTriggered(actionId) {
            if (actionId.indexOf("kcm:") === 0) {
                KCMUtils.KCMLauncher.open([actionId.substring(4)])
            } else if (actionId === "help:online") {
                Qt.openUrlExternally("https://userbase.kde.org/")
            } else if (actionId === "about:kde") {
                // Let the native menu finish dismissing before opening the dialog.
                Qt.callLater(() => Plasmoid.showAboutKde())
            }
        }
    }

    Connections {
        target: Plasmoid.configuration

        function onShowSessionActionsChanged() {
            root.markSystemDirty()
        }

        function onMenuIconSizeChanged() {
            root.updateMenuAppearance()
        }

        function onMenuFontPercentChanged() {
            root.updateMenuAppearance()
        }

        function onShowIconsChanged() {
            Plasmoid.showIcons = Plasmoid.configuration.showIcons
            root.applicationsDirty = true
            root.placesDirty = true
            root.systemDirty = true
            Qt.callLater(root.refreshDirtyMenus)
        }
    }

    fullRepresentation: GridLayout {
        id: buttonGrid

        // Keep the same status transitions as Global Menu FullView.
        Plasmoid.status: {
            if (Plasmoid.currentIndex > -1 && buttonRepeater.count > 0) {
                return PlasmaCore.Types.NeedsAttentionStatus
            }
            return buttonRepeater.count > 0 ? PlasmaCore.Types.ActiveStatus : PlasmaCore.Types.HiddenStatus
        }

        LayoutMirroring.enabled: Application.layoutDirection === Qt.RightToLeft

        // Do not let PlasmoidItem stretch this representation across the panel.
        Layout.fillWidth: false
        Layout.fillHeight: false
        Layout.minimumWidth: implicitWidth
        Layout.preferredWidth: implicitWidth
        Layout.maximumWidth: implicitWidth
        Layout.minimumHeight: implicitHeight
        Layout.preferredHeight: implicitHeight
        Layout.maximumHeight: implicitHeight

        flow: root.vertical ? GridLayout.TopToBottom : GridLayout.LeftToRight
        rowSpacing: 0
        columnSpacing: 0

        Binding {
            target: Plasmoid
            property: "buttonGrid"
            value: buttonGrid
            restoreMode: Binding.RestoreNone
        }

        Connections {
            target: Plasmoid

            // Deliberately mirrors Plasma Global Menu: while QMenu owns the
            // mouse grab, the C++ event filter resolves the hovered panel item
            // and asks QML to activate that already-populated menu.
            function onRequestActivateIndex(index: int) {
                const button = buttonRepeater.itemAt(index)
                if (button) {
                    button.activated()
                }
            }
        }

        // Global Menu also forwards generic applet activation to its first
        // menubar item. Keep the same host-level activation behavior.
        Connections {
            target: Plasmoid
            function onActivated() {
                const button = buttonRepeater.itemAt(0)
                if (button) {
                    button.activated()
                }
            }
        }

        Repeater {
            id: buttonRepeater
            model: [i18n("Applications"), i18n("Places"), i18n("System")]

            MenuDelegate {
                required property int index
                required property string modelData

                readonly property int buttonIndex: index

                Layout.fillWidth: root.vertical
                Layout.fillHeight: !root.vertical
                text: modelData
                leadingIcon: index === 0 && Plasmoid.configuration.showDistributionIcon
                    ? (Plasmoid.configuration.distributionIcon || "start-here") : ""
                requestedIconSize: Plasmoid.configuration.distributionIconSize
                Kirigami.MnemonicData.active: altState.pressed

                down: Plasmoid.currentIndex === index
                menuIsOpen: Plasmoid.currentIndex !== -1

                // No menu construction here. This is now only the same native
                // active-index trigger used by Plasma Global Menu.
                onActivated: Plasmoid.trigger(this, index)

                // Same mnemonic-state source used by Plasma Global Menu.
                KeyboardIndicator.KeyState {
                    id: altState
                    key: Qt.Key_Alt
                }
            }
        }

    }
}
