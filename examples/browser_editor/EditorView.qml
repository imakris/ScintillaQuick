// Copyright (c) 2026, Ioannis Makris
// Licensed under the BSD 2-Clause License, see LICENSE file for details.

import QtQuick
import QtQuick.Controls
import BrowserEditor 1.0

Item {
    id: view
    property bool dark: true
    readonly property color accent: dark ? "#8094b0" : "#638ceb"
    readonly property color foreground: dark ? "#e6e6e6" : "#202020"
    palette.window: dark ? "#202020" : "#e1e7ea"
    palette.windowText: foreground
    palette.text: foreground
    palette.buttonText: foreground
    palette.mid: dark ? "#8a8a8a" : "#606060"
    palette.light: dark ? "#505050" : "#dadaef"
    palette.midlight: dark ? "#434343" : "#babfcf"
    palette.dark: accent
    palette.highlightedText: foreground

    // Changing the viewport can publish new ranges during layout. Apply the
    // final values together outside the editor's resize and capture callbacks.
    function syncScrollbars() {
        overview.visible = document.vertical_scroll_max > 0
        horizontal.visible = document.horizontal_scroll_max > 0
    }
    Component.onCompleted: syncScrollbars()

    SourceEditor {
        id: document
        objectName: "document"
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.right: overview.visible ? overview.left : parent.right
        anchors.bottom: horizontal.visible ? horizontal.top : parent.bottom
        onVertical_scroll_max_changed: Qt.callLater(view.syncScrollbars)
        onHorizontal_scroll_max_changed: Qt.callLater(view.syncScrollbars)
        // Scintilla supplies the available actions, labels, enabled states and
        // command IDs for this selection. Qt only hosts the popup.
        onClearContextMenu: {
            while (editMenu.count)
                editMenu.removeAction(editMenu.actionAt(0))
        }
        onAddToContextMenu: (menuId, label, available) => {
            editMenu.addAction(editCommand.createObject(editMenu, {
                commandId: menuId, text: label, enabled: available
            }))
        }
        onShowContextMenu: pos => {
            const point = mapFromGlobal(pos.x, pos.y)
            editMenu.popup(document, point.x, point.y)
        }
    }

    Menu {
        id: editMenu
        palette: view.palette
        height: Math.min(implicitHeight, view.height)
        delegate: MenuItem {
            implicitHeight: 30
            palette.windowText: enabled ? view.foreground : (view.dark ? "#858585" : "#808080")
        }
    }

    Component {
        id: editCommand
        Action {
            required property int commandId
            onTriggered: document.cmdContextMenu(commandId)
        }
    }

    SourcePreview {
        id: overview
        objectName: "overview"
        anchors.top: parent.top
        anchors.right: parent.right
        anchors.bottom: document.bottom
        visible: false
        editor: document
        viewport_color: view.accent
        bookmark_color: view.accent
        occurrence_color: view.dark ? "#ffc87840" : "#e8a040"
        detailed_view: detailed.checked

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.RightButton
            onClicked: mouse => modes.popup(overview, mouse.x, mouse.y)
        }
        ButtonGroup { id: presentation }
        Menu {
            id: modes
            palette: view.palette
            onClosed: document.forceActiveFocus()
            MenuItem {
                text: qsTr("Compact view")
                checkable: true
                ButtonGroup.group: presentation
            }
            MenuItem {
                id: detailed
                text: qsTr("Detailed view")
                checkable: true
                checked: true
                ButtonGroup.group: presentation
            }
        }
    }

    EditorScrollBar {
        id: horizontal
        orientation: Qt.Horizontal
        anchors.left: parent.left
        anchors.right: document.right
        anchors.bottom: parent.bottom
        visible: false
        scroll_max: document.horizontal_scroll_max
        scroll_page: document.horizontal_scroll_page
        scroll_value: document.horizontal_scroll_value
        onPosition_requested: value => document.scrollHorizontal(value)
    }
}
