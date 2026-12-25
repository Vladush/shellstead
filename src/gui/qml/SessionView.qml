import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Shellstead 1.0

Item {
    id: root
    property var session: ({})
    readonly property var safeSession: root.session || ({})
    property bool viewOnly: false
    property bool isActiveTile: true
    property string focusKey: ""
    property var overlayOwner: null
    property var localOverlayRects: ({})
    property int localOverlayVersion: 0
    readonly property int overlayRectRev: root.overlayOwner ? root.overlayOwner.overlayRectVersion : root.localOverlayVersion
    readonly property bool isLightTheme: !!(typeof controller !== "undefined" && controller && controller.ui && controller.ui.theme === "light")
    readonly property int uiFontSize: (typeof controller !== "undefined" && controller && controller.ui && controller.ui.fontSize) ? controller.ui.fontSize : 14
    function overlayKey(data) {
        if (!data) return ""
        return String(root.safeSession.id || "") + ":" + String(data.id || data.pane || "session")
    }
    function defaultOverlayRect(data) {
        const rawPct = data && data.sizePercent !== undefined ? Number(data.sizePercent) : 70
        const frac = Math.max(0.2, Math.min(0.98, (isNaN(rawPct) || rawPct <= 0 ? 70 : rawPct) / 100.0))
        const margin = (1.0 - frac) * 0.5
        return { x: margin, y: margin, w: frac, h: frac }
    }
    function readOverlayRect(data) {
        const rev = root.overlayRectRev
        const key = overlayKey(data)
        if (rev >= 0 && key) {
            const stored = root.overlayOwner ? root.overlayOwner.getOverlayRect(key) : root.localOverlayRects[key]
            if (stored && stored.w > 0 && stored.h > 0) return stored
        }
        return defaultOverlayRect(data)
    }
    function saveOverlayRect(data, rect) {
        const key = overlayKey(data)
        if (!key) return
        if (root.overlayOwner) {
            root.overlayOwner.setOverlayRect(key, rect)
            return
        }
        const next = Object.assign({}, root.localOverlayRects)
        next[key] = rect
        root.localOverlayRects = next
        root.localOverlayVersion += 1
    }
    function resetOverlayRect(data) {
        const key = overlayKey(data)
        if (!key) return
        if (root.overlayOwner) {
            root.overlayOwner.setOverlayRect(key, null)
            return
        }
        const next = Object.assign({}, root.localOverlayRects)
        delete next[key]
        root.localOverlayRects = next
        root.localOverlayVersion += 1
    }
    function focusSurface(surfaceItem) {
        if (!surfaceItem || root.viewOnly || !root.isActiveTile || !root.visible || terminalContextMenu.opened) return
        if (root.overlayOwner && typeof root.overlayOwner.requestTerminalFocus === "function") {
            root.overlayOwner.requestTerminalFocus(surfaceItem)
            return
        }
        if (controller && controller.dialogs && controller.dialogs.length) return
        surfaceItem.forceActiveFocus()
    }
    function focusTerminal() {
        if (root.viewOnly || !root.isActiveTile || !root.visible || terminalContextMenu.opened || (root.safeSession.overlays || []).length) return
        if (root.safeSession.split && root.safeSession.splitFocused && !root.safeSession.scratch) root.focusSurface(secondary)
        else root.focusSurface(primary)
    }
    onSessionChanged: {
        const key = [root.safeSession.id, root.safeSession.active, root.isActiveTile, root.safeSession.scratch, root.safeSession.split, root.safeSession.splitFocused,
                     (root.safeSession.overlays || []).map(o => o && o.id ? o.id : "").join(",")].join(":")
        if (key !== focusKey) {
            focusKey = key
            Qt.callLater(root.focusTerminal)
        }
    }
    function surface(role) {
        const list = root.safeSession.surfaces || []
        for (let i = 0; i < list.length; ++i) if (list[i] && list[i].kind === role) return list[i].paneID
        return ""
    }
    Rectangle { anchors.fill: parent; color: root.isLightTheme ? "#f4f6f9" : "#10151e" }
    Item {
        id: split
        anchors.fill: parent
        opacity: controller.isSessionExited(root.safeSession) ? 0.72 : 1.0
        readonly property bool splitActive: !!root.safeSession.split && !root.safeSession.scratch
        readonly property bool verticalAxis: root.safeSession.splitAxis === "horizontal"
        readonly property real serverRatio: root.safeSession.splitRatio || 0.5
        property bool draggingHandle: false
        property real dragRatio: 0.5
        readonly property real effectiveRatio: draggingHandle ? dragRatio : serverRatio
        readonly property int handleThickness: 5
        readonly property real availSpan: Math.max(0, (verticalAxis ? height : width) - handleThickness)
        readonly property real minSpan: verticalAxis ? 40 : 60
        function clampedRatio(raw) {
            if (availSpan <= minSpan * 2) return 0.5
            const minR = minSpan / availSpan
            const maxR = 1.0 - minR
            return Math.max(0.05, Math.min(0.95, Math.max(minR, Math.min(maxR, raw))))
        }
        readonly property real firstSpan: Math.round(availSpan * clampedRatio(effectiveRatio))
        TerminalSurface {
            id: primary; objectName: root.viewOnly ? "previewTerminal" : (root.isActiveTile ? "primaryTerminal" : "swarmTerminal-" + (root.safeSession.id || ""))
            fontSize: root.uiFontSize
            bridge: controller
            paneId: root.safeSession.scratch ? root.surface("scratch") : root.surface("primary")
            viewOnly: root.viewOnly
            x: 0
            y: 0
            width: split.splitActive && !split.verticalAxis ? split.firstSpan : split.width
            height: split.splitActive && split.verticalAxis ? split.firstSpan : split.height
            onActivated: {
                if (!root.safeSession.active && root.safeSession.id) controller.command("session.select", {}, root.safeSession.id)
                if (!root.safeSession.scratch && root.safeSession.id) controller.command("session.focus", {pane: "left"}, root.safeSession.id)
            }
            onContextMenuRequested: (x, y) => {
                terminalContextMenu.targetSurface = primary
                const pt = primary.mapToItem(root, x, y)
                terminalContextMenu.popup(root, pt.x, pt.y)
            }
            onPaneIdChanged: if (!viewOnly && root.isActiveTile && visible) root.focusTerminal()
        }
        Rectangle {
            id: splitHandle
            visible: split.splitActive
            x: split.verticalAxis ? 0 : split.firstSpan
            y: split.verticalAxis ? split.firstSpan : 0
            width: split.verticalAxis ? split.width : split.handleThickness
            height: split.verticalAxis ? split.handleThickness : split.height
            z: 5
            color: (splitHandleMouse.pressed || split.draggingHandle)
                       ? "#69d5ad"
                       : (splitHandleMouse.containsMouse ? "#8fe2c4" : (root.isLightTheme ? "#c8d2e0" : "#303a49"))
            MouseArea {
                id: splitHandleMouse
                anchors.fill: parent
                enabled: !root.viewOnly
                hoverEnabled: true
                preventStealing: true
                acceptedButtons: Qt.LeftButton
                cursorShape: split.verticalAxis ? Qt.SplitVCursor : Qt.SplitHCursor
                property real startCoord: 0
                property real startRatio: 0.5
                onPressed: mouse => {
                    startCoord = split.verticalAxis
                        ? splitHandleMouse.mapToItem(split, mouse.x, mouse.y).y
                        : splitHandleMouse.mapToItem(split, mouse.x, mouse.y).x
                    startRatio = split.clampedRatio(split.serverRatio)
                    split.dragRatio = startRatio
                    split.draggingHandle = true
                    mouse.accepted = true
                }
                onPositionChanged: mouse => {
                    if (!pressed || !split.draggingHandle || split.availSpan <= 0) return
                    const curCoord = split.verticalAxis
                        ? splitHandleMouse.mapToItem(split, mouse.x, mouse.y).y
                        : splitHandleMouse.mapToItem(split, mouse.x, mouse.y).x
                    split.dragRatio = split.clampedRatio(startRatio + (curCoord - startCoord) / split.availSpan)
                }
                onReleased: {
                    const finalRatio = split.clampedRatio(split.dragRatio)
                    split.draggingHandle = false
                    if (root.safeSession.split && !root.viewOnly && Math.abs(finalRatio - split.serverRatio) > 0.01) {
                        controller.command("session.resize", {splitRatio: finalRatio}, root.safeSession.id)
                    }
                }
                onCanceled: split.draggingHandle = false
            }
        }
        TerminalSurface {
            id: secondary; objectName: root.viewOnly ? "previewSplit" : (root.isActiveTile ? "splitTerminal" : "swarmSplit-" + (root.safeSession.id || ""))
            visible: split.splitActive
            fontSize: root.uiFontSize
            bridge: controller
            paneId: visible ? root.surface("right") : ""
            viewOnly: root.viewOnly
            x: split.verticalAxis ? 0 : split.firstSpan + split.handleThickness
            y: split.verticalAxis ? split.firstSpan + split.handleThickness : 0
            width: split.verticalAxis ? split.width : Math.max(0, split.width - split.firstSpan - split.handleThickness)
            height: split.verticalAxis ? Math.max(0, split.height - split.firstSpan - split.handleThickness) : split.height
            onActivated: {
                if (!root.safeSession.active && root.safeSession.id) controller.command("session.select", {}, root.safeSession.id)
                if (root.safeSession.id) controller.command("session.focus", {pane: "right"}, root.safeSession.id)
            }
            onContextMenuRequested: (x, y) => {
                terminalContextMenu.targetSurface = secondary
                const pt = secondary.mapToItem(root, x, y)
                terminalContextMenu.popup(root, pt.x, pt.y)
            }
        }
    }
    Rectangle {
        anchors.top: parent.top; anchors.right: parent.right; anchors.margins: 12; z: 4
        visible: !!root.safeSession.hud && !!root.safeSession.hud.open
        width: Math.min(root.width - 24, hudLabel.implicitWidth + 24); height: hudLabel.implicitHeight + 20
        color: root.isLightTheme ? "#e3e9f2" : "#263244"; radius: 6
        Label { id: hudLabel; objectName: root.viewOnly ? "previewSessionHud" : "sessionHud"; anchors.fill: parent; anchors.margins: 10; text: root.safeSession.hud ? root.safeSession.hud.text : "";
            textFormat: Text.PlainText; wrapMode: Text.Wrap; color: root.isLightTheme ? "#1b2430" : "#e4e9f2" }
    }
    Rectangle {
        id: exitedBanner
        objectName: root.viewOnly ? "previewExitedIndicator" : "exitedIndicator"
        visible: !root.viewOnly && controller.isSessionExited(root.safeSession)
        anchors.right: parent.right; anchors.bottom: parent.bottom; anchors.margins: 10; z: 4
        height: 22; width: exitedBannerLabel.implicitWidth + 14; radius: 4
        color: root.isLightTheme ? "#e6ecf4" : "#1c2533"
        border.color: root.isLightTheme ? "#94a3b8" : "#4b5b73"; border.width: 1
        Label {
            id: exitedBannerLabel
            anchors.centerIn: parent
            textFormat: Text.PlainText
            text: "○ EXITED"
            font.pixelSize: 10; font.bold: true
            color: root.isLightTheme ? "#475569" : "#94a3b8"
        }
    }
    Repeater {
        model: root.safeSession.overlays || []
        delegate: Item {
            id: overlayHost
            required property var modelData
            readonly property var overlayData: modelData || ({})
            property bool leftPane: overlayData.pane === "left"
            property bool rightPane: overlayData.pane === "right"
            property bool vertical: root.safeSession.splitAxis !== "horizontal"
            readonly property int minOverlayW: Math.min(Math.max(1, overlayHost.width), 140)
            readonly property int minOverlayH: Math.min(Math.max(1, overlayHost.height), 90)
            readonly property var rectFrac: root.readOverlayRect(overlayData)
            function beginResize(edges, handleItem, mouse) {
                if (root.viewOnly || overlayHost.width <= 0 || overlayHost.height <= 0) return null
                const pt = handleItem.mapToItem(overlayHost, mouse.x, mouse.y)
                const r = root.readOverlayRect(overlayData)
                overlayCard.resizing = true
                return {
                    sx: pt.x, sy: pt.y,
                    x: r.x * overlayHost.width,
                    y: r.y * overlayHost.height,
                    w: r.w * overlayHost.width,
                    h: r.h * overlayHost.height,
                    edges: edges
                }
            }
            function updateResize(state, handleItem, mouse) {
                if (!state || overlayHost.width <= 0 || overlayHost.height <= 0) return
                const pt = handleItem.mapToItem(overlayHost, mouse.x, mouse.y)
                const dx = pt.x - state.sx
                const dy = pt.y - state.sy
                const hostW = overlayHost.width
                const hostH = overlayHost.height
                const minW = overlayHost.minOverlayW
                const minH = overlayHost.minOverlayH
                let left = state.x
                let right = state.x + state.w
                let top = state.y
                let bottom = state.y + state.h
                if (state.edges.l) left = Math.max(0, Math.min(right - minW, state.x + dx))
                if (state.edges.r) right = Math.min(hostW, Math.max(left + minW, state.x + state.w + dx))
                if (state.edges.t) top = Math.max(0, Math.min(bottom - minH, state.y + dy))
                if (state.edges.b) bottom = Math.min(hostH, Math.max(top + minH, state.y + state.h + dy))
                root.saveOverlayRect(overlayData, {
                    x: left / hostW,
                    y: top / hostH,
                    w: (right - left) / hostW,
                    h: (bottom - top) / hostH
                })
            }
            x: rightPane && vertical ? secondary.x : 0
            y: rightPane && !vertical ? secondary.y : 0
            width: leftPane ? primary.width : rightPane ? secondary.width : root.width
            height: leftPane ? primary.height : rightPane ? secondary.height : root.height
            Rectangle {
                id: overlayCard
                objectName: root.viewOnly ? "" : "overlayCard"
                property bool resizing: false
                readonly property int closeButtonSize: 28
                readonly property int cornerSize: 14
                readonly property int edgePad: 7
                readonly property int cardW: overlayHost.width <= 0 ? 0 : Math.min(overlayHost.width, Math.max(overlayHost.minOverlayW, Math.round(overlayHost.rectFrac.w * overlayHost.width)))
                readonly property int cardH: overlayHost.height <= 0 ? 0 : Math.min(overlayHost.height, Math.max(overlayHost.minOverlayH, Math.round(overlayHost.rectFrac.h * overlayHost.height)))
                x: overlayHost.width <= 0 ? 0 : Math.max(0, Math.min(overlayHost.width - cardW, Math.round(overlayHost.rectFrac.x * overlayHost.width)))
                y: overlayHost.height <= 0 ? 0 : Math.max(0, Math.min(overlayHost.height - cardH, Math.round(overlayHost.rectFrac.y * overlayHost.height)))
                width: cardW
                height: cardH
                color: root.isLightTheme ? "#ffffff" : "#151c27"
                border.color: resizing ? "#9bf0d1" : "#6ed6b0"
                border.width: resizing ? 2 : 1
                radius: 4
                TerminalSurface {
                    visible: !overlayHost.overlayData.format || overlayHost.overlayData.format === "command"
                    anchors.fill: parent; anchors.margins: 5
                    fontSize: root.uiFontSize
                    bridge: controller; paneId: overlayHost.overlayData.paneID; viewOnly: root.viewOnly
                    Component.onCompleted: if (!viewOnly && root.isActiveTile && visible) root.focusSurface(this)
                }
                ScrollView {
                    anchors.fill: parent; anchors.margins: 10
                    visible: ["text", "markdown"].indexOf(overlayHost.overlayData.format) >= 0
                    TextArea {
                        objectName: root.viewOnly ? "previewOverlayText" : "overlayText"
                        readOnly: true; selectByMouse: true; wrapMode: TextEdit.Wrap
                        textFormat: overlayHost.overlayData.format === "markdown" ? TextEdit.MarkdownText : TextEdit.PlainText
                        text: overlayHost.overlayData.content || ""; color: root.isLightTheme ? "#1b2430" : "#e4e9f2"; font.pixelSize: root.uiFontSize
                    }
                }
                Image {
                    objectName: root.viewOnly ? "previewOverlayImage" : "overlayImage"
                    anchors.fill: parent; anchors.margins: 10; visible: overlayHost.overlayData.format === "image"
                    source: visible ? controller.fileUrl(overlayHost.overlayData.content) : ""
                    fillMode: Image.PreserveAspectFit; asynchronous: true
                }
                Loader {
                    id: webOverlayLoader
                    anchors.fill: parent; anchors.margins: 6
                    active: !!controller.webOverlayUrl && (overlayHost.overlayData.format === "html" || overlayHost.overlayData.format === "url")
                    source: active ? controller.webOverlayUrl : ""
                    onLoaded: { item.format = overlayHost.overlayData.format; item.content = overlayHost.overlayData.content }
                }
                Connections {
                    target: overlayHost
                    function onOverlayDataChanged() {
                        if (webOverlayLoader.item) {
                            webOverlayLoader.item.format = overlayHost.overlayData.format
                            webOverlayLoader.item.content = overlayHost.overlayData.content
                        }
                    }
                }
                ToolButton {
                    id: overlayCloseButton
                    objectName: root.viewOnly ? "" : "overlayCloseButton"
                    anchors.top: parent.top; anchors.right: parent.right
                    width: overlayCard.closeButtonSize; height: overlayCard.closeButtonSize; padding: 0; z: 6
                    focusPolicy: Qt.NoFocus
                    text: "×"; visible: !root.viewOnly
                    onClicked: {
                        const pane = overlayHost.overlayData.pane
                        root.resetOverlayRect(overlayHost.overlayData)
                        if (root.safeSession.id) controller.command("session.overlay.close", pane ? {pane: pane} : ({}), root.safeSession.id)
                        Qt.callLater(root.focusTerminal)
                    }
                }
                Item {
                    visible: !root.viewOnly
                    anchors.right: parent.right; anchors.bottom: parent.bottom
                    anchors.margins: 3; width: 10; height: 10; z: 3
                    Rectangle { width: 9; height: 1.5; x: 1; y: 5; rotation: -45; color: overlayCard.resizing ? "#9bf0d1" : "#6ed6b0"; opacity: 0.75 }
                    Rectangle { width: 5; height: 1.5; x: 5; y: 7; rotation: -45; color: overlayCard.resizing ? "#9bf0d1" : "#6ed6b0"; opacity: 0.75 }
                }
                Repeater {
                    model: root.viewOnly ? [] : [
                        { key: "Right", l: false, r: true, t: false, b: false, cur: Qt.SizeHorCursor },
                        { key: "Left", l: true, r: false, t: false, b: false, cur: Qt.SizeHorCursor },
                        { key: "Bottom", l: false, r: false, t: false, b: true, cur: Qt.SizeVerCursor },
                        { key: "Top", l: false, r: false, t: true, b: false, cur: Qt.SizeVerCursor },
                        { key: "BottomRight", l: false, r: true, t: false, b: true, cur: Qt.SizeFDiagCursor },
                        { key: "BottomLeft", l: true, r: false, t: false, b: true, cur: Qt.SizeBDiagCursor },
                        { key: "TopLeft", l: true, r: false, t: true, b: false, cur: Qt.SizeFDiagCursor }
                    ]
                    delegate: MouseArea {
                        id: edgeHandle
                        required property var modelData
                        readonly property bool isCorner: (modelData.l || modelData.r) && (modelData.t || modelData.b)
                        property var dragState: null
                        objectName: "overlayResize" + modelData.key
                        z: isCorner ? 5 : 4
                        hoverEnabled: true
                        preventStealing: true
                        acceptedButtons: Qt.LeftButton
                        cursorShape: modelData.cur
                        x: isCorner ? (modelData.r ? overlayCard.width - overlayCard.cornerSize : 0)
                           : (modelData.r ? overlayCard.width - overlayCard.edgePad : (modelData.l ? 0 : overlayCard.cornerSize))
                        y: isCorner ? (modelData.b ? overlayCard.height - overlayCard.cornerSize : 0)
                           : (modelData.b ? overlayCard.height - overlayCard.edgePad
                              : (modelData.t ? 0 : (modelData.r ? overlayCard.closeButtonSize : overlayCard.cornerSize)))
                        width: isCorner ? overlayCard.cornerSize
                               : ((modelData.l || modelData.r) ? overlayCard.edgePad
                                  : Math.max(0, overlayCard.width - overlayCard.cornerSize - (modelData.t ? overlayCard.closeButtonSize : overlayCard.cornerSize)))
                        height: isCorner ? overlayCard.cornerSize
                                : ((modelData.t || modelData.b) ? overlayCard.edgePad
                                   : Math.max(0, overlayCard.height - overlayCard.cornerSize - (modelData.r ? overlayCard.closeButtonSize : overlayCard.cornerSize)))
                        onPressed: mouse => {
                            dragState = overlayHost.beginResize(modelData, edgeHandle, mouse)
                            mouse.accepted = true
                        }
                        onPositionChanged: mouse => {
                            if (pressed && dragState) overlayHost.updateResize(dragState, edgeHandle, mouse)
                        }
                        onReleased: { dragState = null; overlayCard.resizing = false }
                        onCanceled: { dragState = null; overlayCard.resizing = false }
                        onDoubleClicked: root.resetOverlayRect(overlayHost.overlayData)
                    }
                }
            }
        }
    }
    Menu {
        id: terminalContextMenu
        property var targetSurface: primary
        MenuItem {
            text: "Copy"
            onTriggered: if (terminalContextMenu.targetSurface) terminalContextMenu.targetSurface.copy()
        }
        MenuItem {
            text: "Paste"
            enabled: !root.viewOnly
            onTriggered: if (terminalContextMenu.targetSurface) terminalContextMenu.targetSurface.paste()
        }
        MenuItem {
            text: "Select All Visible"
            onTriggered: if (terminalContextMenu.targetSurface) terminalContextMenu.targetSurface.selectAllVisible()
        }
        MenuSeparator {}
        MenuItem {
            text: "Split Right"
            enabled: !root.viewOnly && !!root.safeSession.id
            onTriggered: controller.command("session.split", {mode: "on", axis: "vertical"}, root.safeSession.id)
        }
        MenuItem {
            text: "Split Down"
            enabled: !root.viewOnly && !!root.safeSession.id
            onTriggered: controller.command("session.split", {mode: "on", axis: "horizontal"}, root.safeSession.id)
        }
        MenuItem {
            text: "Close Split"
            enabled: !root.viewOnly && !!root.safeSession.id && !!root.safeSession.split
            onTriggered: controller.command("session.split.close", {}, root.safeSession.id)
        }
        MenuItem {
            text: "Toggle Scratch"
            enabled: !root.viewOnly && !!root.safeSession.id
            onTriggered: controller.command("session.scratch", {mode: "toggle"}, root.safeSession.id)
        }
    }
}
