// Copyright (c) 2026, Ioannis Makris
// Licensed under the BSD 2-Clause License, see LICENSE file for details.

import QtQuick
import QtQuick.Controls

// Standalone adapter for Qt's stock control when no host QML is supplied.
ScrollBar {
    required property int scroll_max
    required property int scroll_page
    required property int scroll_value
    signal position_requested(int value)

    readonly property real extent: Math.max(1, scroll_page + scroll_max)
    policy: ScrollBar.AlwaysOn
    size: scroll_page / extent
    position: scroll_value / extent
    onPositionChanged: if (pressed) position_requested(Math.round(position * extent))
}
