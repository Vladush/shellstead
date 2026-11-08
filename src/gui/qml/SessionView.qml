import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Shellstead 1.0

Item {
    id: root
    property var session: ({})
    property bool viewOnly: false
    property string focusKey: ""
    onSessionChanged: {
        const key = [session.id, session.scratch, session.split, session.splitFocused,
                     (session.overlays || []).map(o => o.id).join(",")].join(":")
        if (key !== focusKey) {
            focusKey = key
            Qt.callLater(function() {
                if (root.viewOnly || !root.visible || controller.dialogs.length || (root.session.overlays || []).length) return
                if (root.session.split && root.session.splitFocused && !root.session.scratch) secondary.forceActiveFocus()
                else primary.forceActiveFocus()
            })
        }
    }
    function surface(role) {
        const list = session.surfaces || []
        for (let i = 0; i < list.length; ++i) if (list[i].kind === role) return list[i].paneID
        return ""
    }
    Rectangle { anchors.fill: parent; color: "#10151e" }
    SplitView {
        id: split
        anchors.fill: parent
        orientation: root.session.splitAxis === "horizontal" ? Qt.Vertical : Qt.Horizontal
        handle: Rectangle { implicitWidth: 5; implicitHeight: 5; color: SplitHandle.pressed ? "#69d5ad" : "#303a49" }
        TerminalSurface {
            id: primary; objectName: root.viewOnly ? "previewTerminal" : "primaryTerminal"
            bridge: controller
            paneId: root.session.scratch ? root.surface("scratch") : root.surface("primary")
            viewOnly: root.viewOnly
            SplitView.minimumWidth: 60; SplitView.minimumHeight: 40
            SplitView.preferredWidth: split.width * (root.session.splitRatio || 0.5)
            SplitView.preferredHeight: split.height * (root.session.splitRatio || 0.5)
            onActivated: if (!root.session.scratch) controller.command("session.focus", {pane: "left"}, root.session.id)
            onPaneIdChanged: if (!viewOnly && visible) forceActiveFocus()
        }
        TerminalSurface {
            id: secondary; objectName: root.viewOnly ? "previewSplit" : "splitTerminal"
            visible: !!root.session.split && !root.session.scratch
            bridge: controller
            paneId: visible ? root.surface("right") : ""
            viewOnly: root.viewOnly
            SplitView.fillWidth: true; SplitView.fillHeight: true
            SplitView.minimumWidth: 60; SplitView.minimumHeight: 40
            onActivated: controller.command("session.focus", {pane: "right"}, root.session.id)
        }
        onResizingChanged: if (!resizing && root.session.split && !root.viewOnly) {
            const ratio = orientation === Qt.Horizontal ? primary.width / width : primary.height / height
            if (Math.abs(ratio - (root.session.splitRatio || 0.5)) > 0.01)
                controller.command("session.resize", {splitRatio: ratio}, root.session.id)
        }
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
                color: "#151c27"; border.color: "#6ed6b0"; border.width: 1; radius: 4
                TerminalSurface {
                    anchors.fill: parent; anchors.margins: 5
                    bridge: controller; paneId: modelData.paneID; viewOnly: root.viewOnly
                    Component.onCompleted: if (!viewOnly) forceActiveFocus()
                }
                ToolButton {
                    anchors.right: parent.right; text: "×"; visible: !root.viewOnly
                    onClicked: controller.command("session.overlay.close", {pane: modelData.pane}, root.session.id)
                }
            }
        }
    }
}
