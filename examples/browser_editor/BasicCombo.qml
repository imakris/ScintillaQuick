// Copyright (c) 2026, Ioannis Makris
// Licensed under the BSD 2-Clause License, see LICENSE file for details.

import QtQuick
import QtQuick.Controls

ComboBox {
    property bool dark: true
    hoverEnabled: enabled
    wheelEnabled: true
    focusPolicy: Qt.TabFocus
    palette.button: down ? parent.palette.midlight : hovered ? parent.palette.light : parent.palette.window
    palette.base: parent.palette.window
    palette.highlight: parent.palette.dark
}
