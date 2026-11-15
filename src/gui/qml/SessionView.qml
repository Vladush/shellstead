import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Shellstead 1.0

Item {
    id: root
    property var session: ({})
    property bool viewOnly: false
    property bool isActiveTile: true
    property string focusKey: ""
    readonly property bool isLightTheme: !!(typeof controller !== "undefined" && controller && controller.ui && controller.ui.theme === "light")
    readonly property int uiFontSize: (typeof controller !== "undefined" && controller && controller.ui && controller.ui.fontSize) ? controller.ui.fontSize : 14
    function focusTerminal() {
        if (root.viewOnly || !root.isActiveTile || !root.visible || controller.dialogs.length || (root.session.overlays || []).length) return
        if (root.session.split && root.session.splitFocused && !root.session.scratch) secondary.forceActiveFocus()
        else primary.forceActiveFocus()
    }
    onSessionChanged: {
        const key = [session.id, session.active, root.isActiveTile, session.scratch, session.split, session.splitFocused,
                     (session.overlays || []).map(o => o.id).join(",")].join(":")
        if (key !== focusKey) {
            focusKey = key
            Qt.callLater(root.focusTerminal)
        }
    }
    function surface(role) {
        const list = session.surfaces || []
        for (let i = 0; i < list.length; ++i) if (list[i].kind === role) return list[i].paneID
        return ""
    }
    Rectangle { anchors.fill: parent; color: root.isLightTheme ? "#f4f6f9" : "#10151e" }
    SplitView {
        id: split
        property bool lightTheme: root.isLightTheme
        anchors.fill: parent
        orientation: root.session.splitAxis === "horizontal" ? Qt.Vertical : Qt.Horizontal
        handle: Rectangle {
            implicitWidth: 5; implicitHeight: 5
            color: SplitHandle.pressed ? "#69d5ad" : ((parent && parent.lightTheme) ? "#c8d2e0" : "#303a49")
        }
        TerminalSurface {
            id: primary; objectName: root.viewOnly ? "previewTerminal" : (root.isActiveTile ? "primaryTerminal" : "swarmTerminal-" + (root.session.id || ""))
            fontSize: root.uiFontSize
            bridge: controller
            paneId: root.session.scratch ? root.surface("scratch") : root.surface("primary")
            viewOnly: root.viewOnly
            SplitView.minimumWidth: 60; SplitView.minimumHeight: 40
            SplitView.fillWidth: !(root.session.split && !root.session.scratch)
            SplitView.fillHeight: !(root.session.split && !root.session.scratch)
            SplitView.preferredWidth: root.session.split && !root.session.scratch ? split.width * (root.session.splitRatio || 0.5) : split.width
            SplitView.preferredHeight: root.session.split && !root.session.scratch ? split.height * (root.session.splitRatio || 0.5) : split.height
            onActivated: {
                if (!root.session.active && root.session.id) controller.command("session.select", {}, root.session.id)
                if (!root.session.scratch && root.session.id) controller.command("session.focus", {pane: "left"}, root.session.id)
            }
            onPaneIdChanged: if (!viewOnly && root.isActiveTile && visible) forceActiveFocus()
        }
        TerminalSurface {
            id: secondary; objectName: root.viewOnly ? "previewSplit" : (root.isActiveTile ? "splitTerminal" : "swarmSplit-" + (root.session.id || ""))
            visible: !!root.session.split && !root.session.scratch
            fontSize: root.uiFontSize
            bridge: controller
            paneId: visible ? root.surface("right") : ""
            viewOnly: root.viewOnly
            SplitView.fillWidth: true; SplitView.fillHeight: true
            SplitView.minimumWidth: 60; SplitView.minimumHeight: 40
            onActivated: {
                if (!root.session.active && root.session.id) controller.command("session.select", {}, root.session.id)
                if (root.session.id) controller.command("session.focus", {pane: "right"}, root.session.id)
            }
        }
        onResizingChanged: if (!resizing && root.session.split && !root.viewOnly) {
            const ratio = orientation === Qt.Horizontal ? primary.width / width : primary.height / height
            if (Math.abs(ratio - (root.session.splitRatio || 0.5)) > 0.01)
                controller.command("session.resize", {splitRatio: ratio}, root.session.id)
        }
    }
    Rectangle {
        anchors.top: parent.top; anchors.right: parent.right; anchors.margins: 12; z: 4
        visible: !!root.session.hud && !!root.session.hud.open
        width: Math.min(root.width - 24, hudLabel.implicitWidth + 24); height: hudLabel.implicitHeight + 20
        color: root.isLightTheme ? "#e3e9f2" : "#263244"; radius: 6
        Label { id: hudLabel; objectName: root.viewOnly ? "previewSessionHud" : "sessionHud"; anchors.fill: parent; anchors.margins: 10; text: root.session.hud ? root.session.hud.text : "";
            textFormat: Text.PlainText; wrapMode: Text.Wrap; color: root.isLightTheme ? "#1b2430" : "#e4e9f2" }
    }
    Repeater {
        model: root.session.overlays || []
        delegate: Item {
            required property var modelData
            property bool leftPane: modelData.pane === "left"
            property bool rightPane: modelData.pane === "right"
            property bool vertical: root.session.splitAxis !== "horizontal"
            x: rightPane && vertical ? secondary.x : 0
            y: rightPane && !vertical ? secondary.y : 0
            width: leftPane ? primary.width : rightPane ? secondary.width : root.width
            height: leftPane ? primary.height : rightPane ? secondary.height : root.height
            Rectangle {
                anchors.centerIn: parent
                width: parent.width * modelData.sizePercent / 100
                height: parent.height * modelData.sizePercent / 100
                color: root.isLightTheme ? "#ffffff" : "#151c27"; border.color: "#6ed6b0"; border.width: 1; radius: 4
                TerminalSurface {
                    visible: !modelData.format || modelData.format === "command"
                    anchors.fill: parent; anchors.margins: 5
                    fontSize: root.uiFontSize
                    bridge: controller; paneId: modelData.paneID; viewOnly: root.viewOnly
                    Component.onCompleted: if (!viewOnly && root.isActiveTile && visible) forceActiveFocus()
                }
                ScrollView {
                    anchors.fill: parent; anchors.margins: 10
                    visible: ["text", "markdown"].indexOf(modelData.format) >= 0
                    TextArea {
                        objectName: root.viewOnly ? "previewOverlayText" : "overlayText"
                        readOnly: true; selectByMouse: true; wrapMode: TextEdit.Wrap
                        textFormat: modelData.format === "markdown" ? TextEdit.MarkdownText : TextEdit.PlainText
                        text: modelData.content || ""; color: root.isLightTheme ? "#1b2430" : "#e4e9f2"; font.pixelSize: root.uiFontSize
                    }
                }
                Image {
                    objectName: root.viewOnly ? "previewOverlayImage" : "overlayImage"
                    anchors.fill: parent; anchors.margins: 10; visible: modelData.format === "image"
                    source: visible ? controller.fileUrl(modelData.content) : ""
                    fillMode: Image.PreserveAspectFit; asynchronous: true
                }
                Loader {
                    anchors.fill: parent; anchors.margins: 6
                    active: modelData.format === "html" || modelData.format === "url"
                    source: active ? "qrc:/src/gui/qml/WebOverlay.qml" : ""
                    onLoaded: { item.format = modelData.format; item.content = modelData.content }
                }
                ToolButton {
                    anchors.right: parent.right; text: "×"; visible: !root.viewOnly
                    onClicked: controller.command("session.overlay.close", {pane: modelData.pane}, root.session.id)
                }
            }
        }
    }
}
