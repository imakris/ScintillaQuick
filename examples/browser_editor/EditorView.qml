// Copyright (c) 2026, Ioannis Makris
// Licensed under the BSD 2-Clause License, see LICENSE file for details.

import QtQuick
import QtQuick.Controls
import BrowserEditor 1.0

Item {
    id: view
    property bool dark: true
    property int exampleIndex: 0
    property var fontFamilies: []
    onExampleIndexChanged: example.currentIndex = exampleIndex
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

    // Keep the popup and closed control on the same Qt surface as the editor.
    // The host can supply its own ComboBox, including its normal hover policy.
    component EditorCombo: BrowserCombo {
        id: control
        dark: view.dark
        height: 30
        Keys.priority: Keys.AfterItem
        property Item previousFocus
        // A pointer press on a TabFocus combo normally leaves focus in the
        // document. Route keys to the open list so Enter cannot edit source.
        Connections {
            target: control.popup
            function onAboutToShow() {
                control.previousFocus = view.Window.activeFocusItem
                control.forceActiveFocus(Qt.PopupFocusReason)
            }
            function onClosed() {
                if (control.previousFocus && control.previousFocus.visible)
                    control.previousFocus.forceActiveFocus(Qt.PopupFocusReason)
                control.previousFocus = null
            }
        }
    }

    Rectangle {
        id: toolbar
        width: parent.width
        height: selectors.implicitHeight + 12
        color: view.dark ? "#292929" : "#bdc0c3"

        Flow {
            id: selectors
            x: 16
            y: 4
            width: Math.max(0, parent.width - 2 * x)
            spacing: 12

            Row {
                spacing: 6
                Label { text: qsTr("Example"); color: view.foreground; anchors.verticalCenter: parent.verticalCenter }
                EditorCombo {
                    id: example
                    objectName: "sample"
                    Accessible.name: qsTr("Example")
                    width: 112
                    model: ["C / C++", "Python", "JSON", "CMake", "Rust", "Plain text"]
                    displayText: currentIndex < 0 ? qsTr("Custom") : currentText
                    onActivated: index => {
                        // Keep the previous selection until the browser confirms
                        // replacement of a possibly modified document.
                        currentIndex = view.exampleIndex
                        document.requestExample(index)
                    }
                }
            }
            Row {
                spacing: 6
                Label { id: fontLabel; text: qsTr("Font"); color: view.foreground; anchors.verticalCenter: parent.verticalCenter }
                EditorCombo {
                    objectName: "font"
                    Accessible.name: fontLabel.text
                    width: Math.min(258, Math.max(90, selectors.width - fontLabel.width - 6))
                    model: view.fontFamilies
                    currentIndex: view.fontFamilies.indexOf(document.font.family)
                    onActivated: index => document.chooseFont(model[index], document.font.pixelSize)
                }
            }
            Row {
                spacing: 6
                Label { text: qsTr("Size (px)"); color: view.foreground; anchors.verticalCenter: parent.verticalCenter }
                EditorCombo {
                    objectName: "size"
                    Accessible.name: qsTr("Size (px)")
                    width: 72
                    model: [10, 12, 13, 14, 18, 24]
                    currentIndex: model.indexOf(document.font.pixelSize)
                    displayText: String(document.font.pixelSize)
                    onActivated: index => document.chooseFont(document.font.family, model[index])
                }
            }
        }
    }

    SourceEditor {
        id: document
        objectName: "document"
        anchors.left: parent.left
        anchors.top: toolbar.bottom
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
            const point = view.mapFromGlobal(pos.x, pos.y)
            editMenu.popup(view, point.x, point.y)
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
        anchors.top: document.top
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
