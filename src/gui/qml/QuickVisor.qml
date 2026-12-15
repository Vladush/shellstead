import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import Shellstead 1.0

// Yakuake-style drop-down visor for the retained Quick pane. The daemon owns
// visibility truth (controller.quickVisible); this window stages the slide
// animation and never blanks the terminal mid-close (held paneId below).
Window {
    id: quickWindow
    objectName: "quickWindow"

    required property bool isLight
    required property color bgColor
    required property color chromeColor
    required property color borderColor
    required property color brandColor
    required property color mutedColor

    signal needsActivation()
    signal openMainWindowRequested()

    title: "Quick Terminal"
    // Windows D3D11 composition can corrupt QQuickRhiItem glyph output in a
    // translucent top-level window. Keep the slide translucent, then compose
    // the settled visor opaquely.
    color: controller.animationsEnabled && !(controller.isWindowsPlatform && visorState === "open")
           ? "transparent" : bgColor
    flags: controller.isWindowsPlatform
           ? (Qt.FramelessWindowHint | Qt.Window | Qt.WindowStaysOnTopHint)
           : (Qt.FramelessWindowHint | Qt.Tool | Qt.WindowStaysOnTopHint)

    // --- Preferences: daemon quickPrefs overlaid on safe defaults; localPrefs
    // keeps controls responsive before the first snapshot echoes back. ---
    property var localPrefs: ({})
    readonly property var prefs: {
        const merged = { widthPercent: 90, heightPercent: 48, align: "center", pinned: false,
                         autoHideOnBlur: true, followCursorScreen: true, closeToTray: false, hotkey: "Ctrl+`" }
        for (const key in localPrefs) merged[key] = localPrefs[key]
        const stored = controller.quickPrefs
        if (stored && typeof stored === "object")
            for (const key in merged)
                if (typeof stored[key] !== "undefined" && stored[key] !== null)
                    merged[key] = stored[key]
        return merged
    }
    function updatePrefs(patch) {
        localPrefs = Object.assign({}, localPrefs, patch)
        controller.updateQuickPrefs(patch)
    }
    function clampPercent(value, lo, hi, fallback) {
        const n = Math.round(Number(value))
        return isNaN(n) ? fallback : Math.max(lo, Math.min(hi, n))
    }

    readonly property int widthPercent: clampPercent(prefs.widthPercent, 40, 100, 90)
    readonly property int heightPercent: clampPercent(prefs.heightPercent, 20, 90, 48)
    property int liveHeightPercent: -1
    readonly property int effectiveHeightPercent: liveHeightPercent >= 0 ? liveHeightPercent : heightPercent
    readonly property string align: ["left", "center", "right"].indexOf(String(prefs.align)) >= 0 ? String(prefs.align) : "center"
    readonly property bool pinned: prefs.pinned === true
    readonly property bool autoHideOnBlur: prefs.autoHideOnBlur !== false
    readonly property bool followCursorScreen: prefs.followCursorScreen !== false
    readonly property bool closeToTrayPref: prefs.closeToTray === true
    readonly property string hotkey: typeof prefs.hotkey === "string" && prefs.hotkey.length > 0 ? prefs.hotkey : "Ctrl+`"
    readonly property color statusColor: {
        const status = String(controller.quickStatus || "")
        if (status === "exited" || status === "dead" || status === "failed") return "#f5b861"
        return status.length > 0 ? brandColor : mutedColor
    }

    // Sizing is imperative (not bound) so C++ positionQuickWindow can also
    // write width/height without breaking a QML binding.
    onWidthPercentChanged: applySize()
    onEffectiveHeightPercentChanged: applySize()
    function applySize() {
        const availW = Screen.desktopAvailableWidth > 0 ? Screen.desktopAvailableWidth : 1280
        const availH = Screen.desktopAvailableHeight > 0 ? Screen.desktopAvailableHeight : 800
        width = Math.max(480, Math.min(availW, Math.round(availW * widthPercent / 100)))
        height = Math.max(220, Math.min(availH, Math.round(availH * effectiveHeightPercent / 100)))
    }

    // --- Slide state machine: closed -> opening -> open -> closing -> closed.
    // quickPane/quickVisible notify via the shared stateChanged signal, so
    // edges are observed through these adapter properties instead of
    // Connections handlers. ---
    property string visorState: "closed"
    property string lastPaneId: ""
    // Windows can refuse focus to a newly shown top-level window while another
    // application owns the foreground. Do not auto-hide before the visor has
    // ever received activation, or it flashes open/closed on every hotkey.
    property bool everActive: false
    visible: visorState !== "closed"
    readonly property bool controllerVisible: controller.quickVisible === true
    readonly property string controllerPane: controller.quickPane ? String(controller.quickPane) : ""
    onControllerPaneChanged: syncLastPaneId()

    function syncLastPaneId() {
        if (controllerVisible && controllerPane.length > 0)
            lastPaneId = controllerPane
    }
    function goOpening() {
        focusLossTimer.stop()
        everActive = false
        syncLastPaneId()
        controller.positionQuickWindow(quickWindow, widthPercent, heightPercent, align, followCursorScreen)
        visorState = "opening"
        if (!controller.animationsEnabled) {
            visorBody.y = 0
            finishOpen()
        } else {
            closeAnim.stop()
            openAnim.restart()
        }
        needsActivation()
    }
    function goClosing() {
        focusLossTimer.stop()
        if (!controller.animationsEnabled) {
            visorBody.y = -quickWindow.height
            finishClose()
            return
        }
        visorState = "closing"
        openAnim.stop()
        closeAnim.restart()
    }
    function finishOpen() {
        visorState = "open"
        quickTerminal.forceActiveFocus()
    }
    function finishClose() {
        // Releases the held paneId only after the slide, so the surface lease
        // (and frame streaming) survives the close animation.
        visorState = "closed"
    }

    Component.onCompleted: {
        applySize()
        syncLastPaneId()
        if (controllerVisible) goOpening()
    }
    onControllerVisibleChanged: {
        syncLastPaneId()
        controllerVisible ? goOpening() : goClosing()
    }

    NumberAnimation {
        id: openAnim
        target: visorBody; property: "y"; to: 0
        duration: 140; easing.type: Easing.OutCubic
        onStopped: if (quickWindow.visorState === "opening") quickWindow.finishOpen()
    }
    NumberAnimation {
        id: closeAnim
        target: visorBody; property: "y"; to: -quickWindow.height
        duration: 110; easing.type: Easing.InCubic
        onStopped: if (quickWindow.visorState === "closing") quickWindow.finishClose()
    }

    // --- Auto-hide on focus loss; the timer re-validates every guard at fire
    // time (a popup or menu may have opened after the timer was started). ---
    onActiveChanged: {
        if (active) { everActive = true; focusLossTimer.stop(); return }
        if (everActive && controllerVisible && !pinned && autoHideOnBlur
            && visorState === "open")
            focusLossTimer.restart()
    }
    Timer {
        id: focusLossTimer
        objectName: "quickFocusLossTimer"
        interval: 150
        onTriggered: {
            if (quickWindow.everActive && !quickWindow.active && quickWindow.controllerVisible
                && !quickWindow.pinned && quickWindow.autoHideOnBlur && quickWindow.visorState === "open"
                && !settingsPopup.opened && !quickContextMenu.opened)
                controller.command("quick", { mode: "off" })
        }
    }
    onClosing: function(close) {
        close.accepted = false
        controller.command("quick", { mode: "off" })
    }

    Item {
        id: clipContainer
        anchors.fill: parent
        clip: true

        Rectangle {
            id: visorBody
            width: quickWindow.width
            height: quickWindow.height
            y: -quickWindow.height
            color: quickWindow.bgColor
            border.color: quickWindow.borderColor
            border.width: 1

            TerminalSurface {
                id: quickTerminal
                objectName: "quickTerminal"
                anchors.top: parent.top; anchors.left: parent.left; anchors.right: parent.right
                anchors.bottom: chromeBar.top; anchors.margins: 8
                fontSize: (controller.ui && controller.ui.fontSize) ? controller.ui.fontSize : 14
                bridge: controller
                // Held during Closing so the lease and frames survive the slide.
                paneId: controller.quickVisible ? controller.quickPane
                                                : (quickWindow.visorState === "closing" ? quickWindow.lastPaneId : "")
                onContextMenuRequested: (x, y) => quickContextMenu.popup(quickTerminal, x, y)
            }

            Rectangle {
                id: chromeBar
                anchors.left: parent.left; anchors.right: parent.right
                anchors.bottom: resizeHandle.top
                height: 28
                color: quickWindow.chromeColor

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 8; anchors.rightMargin: 4
                    spacing: 2

                    Rectangle {
                        Layout.alignment: Qt.AlignVCenter
                        width: 8; height: 8; radius: 4
                        color: quickWindow.statusColor
                    }
                    Label {
                        Layout.alignment: Qt.AlignVCenter
                        leftPadding: 4
                        text: "Quick Terminal"
                        font.pixelSize: 11
                        color: quickWindow.isLight ? "#1b2430" : "#e4e9f2"
                    }
                    Rectangle {
                        Layout.alignment: Qt.AlignVCenter
                        Layout.leftMargin: 6
                        radius: 8
                        implicitWidth: pillLabel.implicitWidth + 12
                        implicitHeight: 16
                        color: quickWindow.isLight ? "#1b24301a" : "#e4e9f21a"
                        Label {
                            id: pillLabel
                            anchors.centerIn: parent
                            text: controller.quickShortcutDisplay || quickWindow.hotkey
                            font.pixelSize: 10
                            color: quickWindow.mutedColor
                        }
                    }
                    Item { Layout.fillWidth: true }
                    ToolButton {
                        objectName: "quickPromoteButton"
                        text: "Promote"
                        font.pixelSize: 11
                        onClicked: { controller.promoteQuick(); quickWindow.openMainWindowRequested() }
                    }
                    ToolButton {
                        id: pinButton
                        objectName: "quickPinButton"
                        text: quickWindow.pinned ? "Pinned" : "Pin"
                        font.pixelSize: 11
                        contentItem: Text {
                            text: pinButton.text; font: pinButton.font
                            color: quickWindow.pinned ? quickWindow.brandColor
                                  : (pinButton.hovered ? (quickWindow.isLight ? "#1b2430" : "#e4e9f2")
                                                       : quickWindow.mutedColor)
                            verticalAlignment: Text.AlignVCenter
                        }
                        onClicked: {
                            quickWindow.updatePrefs({ pinned: !quickWindow.pinned })
                            quickTerminal.forceActiveFocus()
                        }
                    }
                    ToolButton {
                        objectName: "quickSettingsButton"
                        text: "Settings"
                        font.pixelSize: 11
                        onClicked: settingsPopup.open()
                    }
                    ToolButton {
                        objectName: "quickOpenWindowButton"
                        text: "Open Window"
                        font.pixelSize: 11
                        onClicked: quickWindow.openMainWindowRequested()
                    }
                    ToolButton {
                        objectName: "quickHideButton"
                        text: "Hide"
                        font.pixelSize: 11
                        onClicked: controller.command("quick", { mode: "off" })
                    }
                }
            }

            MouseArea {
                id: resizeHandle
                objectName: "quickResizeHandle"
                anchors.left: parent.left; anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 6
                cursorShape: Qt.SizeVerCursor
                acceptedButtons: Qt.LeftButton
                enabled: quickWindow.visorState === "open"
                // The visor is top-anchored, so while the grab holds, the
                // cursor's window-relative y IS the desired height: the bottom
                // edge rides the cursor through the live heightPercent.
                onPositionChanged: (mouse) => {
                    if (!pressed) return
                    const cursorY = mapToItem(quickWindow.contentItem, mouse.x, mouse.y).y
                    const availH = Screen.desktopAvailableHeight > 0 ? Screen.desktopAvailableHeight : quickWindow.height
                    quickWindow.liveHeightPercent =
                        quickWindow.clampPercent(Math.round(cursorY / availH * 100), 20, 90, quickWindow.heightPercent)
                }
                onReleased: (mouse) => {
                    if (quickWindow.liveHeightPercent >= 0)
                        quickWindow.updatePrefs({ heightPercent: quickWindow.liveHeightPercent })
                    quickWindow.liveHeightPercent = -1
                }
                onCanceled: quickWindow.liveHeightPercent = -1
            }
        }
    }

    Popup {
        id: settingsPopup
        objectName: "quickSettingsPopup"
        parent: quickWindow.contentItem
        anchors.centerIn: parent
        width: 380
        padding: 12
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: Rectangle {
            color: quickWindow.chromeColor
            border.color: quickWindow.borderColor
            radius: 6
        }
        onAboutToShow: {
            widthSlider.value = quickWindow.widthPercent
            heightSlider.value = quickWindow.effectiveHeightPercent
            autoHideCheck.checked = quickWindow.autoHideOnBlur
            followCheck.checked = quickWindow.followCursorScreen
            trayCheck.checked = quickWindow.closeToTrayPref
            hotkeyField.text = quickWindow.hotkey
        }
        contentItem: ColumnLayout {
            spacing: 8

            Label { text: "Quick Terminal Settings"; font.bold: true; font.pixelSize: 12 }

            RowLayout {
                Layout.fillWidth: true
                Label { text: "Width %"; font.pixelSize: 11; Layout.preferredWidth: 64 }
                Slider {
                    id: widthSlider
                    Layout.fillWidth: true
                    from: 40; to: 100; stepSize: 1
                    onPressedChanged: if (!pressed) quickWindow.updatePrefs({ widthPercent: Math.round(value) })
                }
                Label { text: widthSlider.value + "%"; font.pixelSize: 11; Layout.preferredWidth: 36 }
            }
            RowLayout {
                Layout.fillWidth: true
                Label { text: "Height %"; font.pixelSize: 11; Layout.preferredWidth: 64 }
                Slider {
                    id: heightSlider
                    Layout.fillWidth: true
                    from: 20; to: 90; stepSize: 1
                    onPressedChanged: if (!pressed) quickWindow.updatePrefs({ heightPercent: Math.round(value) })
                }
                Label { text: heightSlider.value + "%"; font.pixelSize: 11; Layout.preferredWidth: 36 }
            }
            RowLayout {
                Layout.fillWidth: true
                Label { text: "Align"; font.pixelSize: 11; Layout.preferredWidth: 64 }
                Repeater {
                    model: ["left", "center", "right"]
                    delegate: Button {
                        required property var modelData
                        font.pixelSize: 10
                        text: (quickWindow.align === modelData ? "● " : "") + modelData
                        onClicked: quickWindow.updatePrefs({ align: modelData })
                    }
                }
                Item { Layout.fillWidth: true }
            }
            CheckBox {
                id: autoHideCheck
                font.pixelSize: 11
                text: "Auto-hide on focus loss"
                onToggled: quickWindow.updatePrefs({ autoHideOnBlur: checked })
            }
            CheckBox {
                id: followCheck
                font.pixelSize: 11
                text: "Open on the screen under the cursor"
                onToggled: quickWindow.updatePrefs({ followCursorScreen: checked })
            }
            CheckBox {
                id: trayCheck
                font.pixelSize: 11
                text: "Close main window to tray"
                onToggled: quickWindow.updatePrefs({ closeToTray: checked })
            }
            RowLayout {
                Layout.fillWidth: true
                Label { text: "Hotkey"; font.pixelSize: 11; Layout.preferredWidth: 64 }
                Repeater {
                    model: ["Ctrl+`", "F12", "Alt+Space"]
                    delegate: Button {
                        required property var modelData
                        font.pixelSize: 10
                        text: (quickWindow.hotkey === modelData ? "● " : "") + modelData
                        onClicked: quickWindow.updatePrefs({ hotkey: modelData })
                    }
                }
            }
            TextField {
                id: hotkeyField
                Layout.fillWidth: true
                font.pixelSize: 11
                placeholderText: "Custom shortcut sequence"
                onEditingFinished: {
                    const seq = text.trim()
                    if (seq.length > 0 && seq !== quickWindow.hotkey) quickWindow.updatePrefs({ hotkey: seq })
                }
            }
            Button {
                Layout.fillWidth: true
                visible: controller.canConfigureGlobalShortcut === true
                font.pixelSize: 11
                text: "Configure Global Shortcut (Wayland)…"
                onClicked: controller.requestConfigureGlobalShortcut()
            }
        }
    }

    Menu {
        id: quickContextMenu
        objectName: "quickContextMenu"
        MenuItem { text: "Copy"; onTriggered: quickTerminal.copy() }
        MenuItem { text: "Paste"; onTriggered: quickTerminal.paste() }
        MenuItem {
            text: "Promote to Workspace"
            onTriggered: { controller.promoteQuick(); quickWindow.openMainWindowRequested() }
        }
        MenuItem { text: "Reset Quick Shell"; onTriggered: controller.closeQuick() }
    }

    Shortcut {
        sequence: quickWindow.hotkey
        enabled: quickWindow.hotkey.length > 0
        onActivated: controller.toggleQuick()
    }
}
