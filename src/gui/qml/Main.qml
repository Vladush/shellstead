import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import Shellstead 1.0

ApplicationWindow {
    id: app; objectName: "mainWindow"
    width: 1280; height: 820; minimumWidth: 760; minimumHeight: 460
    visible: true
    title: controller.windowName && controller.windowName !== "shellstead" ? "Shellstead — " + controller.windowName : "Shellstead"
    onClosing: function(close) { close.accepted = true; controller.quit() }
    color: "#10151e"
    palette.window: "#10151e"; palette.windowText: "#e4e9f2"
    palette.base: "#1c2532"; palette.text: "#e4e9f2"; palette.button: "#253143"
    palette.buttonText: "#e4e9f2"; palette.highlight: "#386a59"; palette.highlightedText: "#ffffff"
    property bool dashboardVisible: false
    function statusColor(session) {
        if (session.statusColor) return session.statusColor
        return {active: "#6dd6ad", blocked: "#f5b861", completed: "#76a9ff", idle: "#657286"}[session.status] || "#657286"
    }
    function statusGlyph(session) { return {active: "●", blocked: "◆", completed: "✓", idle: "○"}[session.status] || "○" }
    Shortcut { sequence: "Ctrl+J"; onActivated: controller.command("session.scratch", {mode: "toggle"}) }
    Shortcut { sequence: "Ctrl+`"; onActivated: controller.toggleQuick() }
    Shortcut { sequence: "Ctrl+Shift+T"; onActivated: controller.command("session.new", {}) }
    Shortcut { sequence: "Ctrl+Shift+D"; onActivated: controller.command("session.split", {mode: "toggle", axis: "vertical"}) }
    Shortcut { sequence: "Ctrl+Shift+Q"; onActivated: controller.quit() }
    header: ToolBar {
        background: Rectangle { color: "#18202b"; border.color: "#283446" }
        RowLayout {
            anchors.fill: parent; anchors.leftMargin: 14; anchors.rightMargin: 10; spacing: 12
            Label { text: "Shellstead"; font.pixelSize: 18; font.bold: true; color: "#6dd6ad" }
            Label { text: controller.selectedSession.name || "Terminal"; color: "#c5cfdd"; Layout.fillWidth: true }
            ToolButton { objectName: "newWindowButton"; text: "Window +"; onClicked: controller.command("window.new", {}) }
            ToolButton { text: "Split ↔"; enabled: !!controller.selectedSession.id; onClicked: controller.command("session.split", {mode: "on", axis: "vertical"}) }
            ToolButton { text: "Split ↕"; enabled: !!controller.selectedSession.id; onClicked: controller.command("session.split", {mode: "on", axis: "horizontal"}) }
            ToolButton { text: "Scratch"; checkable: true; checked: !!controller.selectedSession.scratch; onClicked: controller.command("session.scratch", {mode: "toggle"}) }
            ToolButton { text: "Quick"; onClicked: controller.toggleQuick() }
            ToolButton { objectName: "dashboardButton"; text: "Dashboard"; checkable: true; checked: app.dashboardVisible; onClicked: app.dashboardVisible = !app.dashboardVisible }
            ToolButton { objectName: "quitButton"; text: "Quit"; onClicked: controller.quit() }
        }
    }
    RowLayout {
        anchors.fill: parent; spacing: 1
        Rectangle {
            Layout.preferredWidth: 246; Layout.fillHeight: true; color: "#171f2a"
            ColumnLayout {
                anchors.fill: parent; anchors.margins: 12; spacing: 10
                RowLayout {
                    Label { text: "WORKSPACES"; font.pixelSize: 11; font.letterSpacing: 1.2; color: "#8795a9"; Layout.fillWidth: true }
                    ToolButton { text: "+"; onClicked: workspaceDialog.open() }
                }
                ScrollView {
                    Layout.fillWidth: true; Layout.fillHeight: true; clip: true
                    Column {
                        width: parent.width; spacing: 14
                        Repeater {
                            model: controller.workspaces
                            delegate: Column {
                                required property var modelData
                                width: parent.width; spacing: 3
                                RowLayout {
                                    width: parent.width
                                    Label { text: modelData.name; font.bold: true; color: "#cbd6e5"; Layout.fillWidth: true }
                                    ToolButton { text: "+"; onClicked: controller.command("session.new", {workspace: modelData.id}) }
                                }
                                Repeater {
                                    model: modelData.sessions
                                    delegate: Column {
                                        required property var modelData
                                        width: parent.width; spacing: 2
                                        ItemDelegate {
                                            width: parent.width; highlighted: modelData.active
                                            text: app.statusGlyph(modelData) + "   " + modelData.name
                                            palette.text: app.statusColor(modelData)
                                            onClicked: { app.dashboardVisible = false; controller.command("session.select", {}, modelData.id) }
                                            ToolTip.visible: hovered; ToolTip.text: modelData.cwd + " · " + modelData.status
                                        }
                                        Repeater {
                                            model: modelData.companions || []
                                            delegate: ItemDelegate {
                                                required property var modelData
                                                x: 17; width: parent.width - 17; highlighted: modelData.active
                                                text: app.statusGlyph(modelData) + "   " + modelData.name
                                                palette.text: app.statusColor(modelData)
                                                onClicked: { app.dashboardVisible = false; controller.command("session.select", {}, modelData.id) }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
                Button { text: "+ Companion"; Layout.fillWidth: true; enabled: !!controller.selectedSession.id; onClicked: controller.command("session.companion.new", {name: "companion"}) }
                Button { text: "Close session"; Layout.fillWidth: true; enabled: !!controller.selectedSession.id; onClicked: controller.command("session.close", {}) }
                Label { text: controller.connected ? "● Connected" : "○ Reconnecting…"; color: controller.connected ? "#6dd6ad" : "#f5b861"; font.pixelSize: 11 }
            }
        }
        Item {
            Layout.fillWidth: true; Layout.fillHeight: true
            Loader {
                anchors.fill: parent; anchors.margins: 8
                active: !app.dashboardVisible
                sourceComponent: SessionView { session: controller.selectedSession }
            }
            Loader {
                anchors.fill: parent; anchors.margins: 10
                active: app.dashboardVisible
                sourceComponent: GridLayout {
                    columns: 3; rowSpacing: 10; columnSpacing: 10
                    Repeater {
                        model: controller.dashboard
                        delegate: Rectangle {
                            required property var modelData
                            Layout.fillWidth: true; Layout.fillHeight: true; Layout.preferredWidth: 300; Layout.preferredHeight: 200
                            color: "#18222f"; border.color: "#334257"; radius: 5
                            Label { id: caption; anchors.top: parent.top; anchors.left: parent.left; anchors.margins: 9; text: app.statusGlyph(modelData) + " " + modelData.name; color: app.statusColor(modelData) }
                            SessionView { anchors.top: caption.bottom; anchors.bottom: parent.bottom; anchors.left: parent.left; anchors.right: parent.right; anchors.margins: 5; session: modelData; viewOnly: true }
                        }
                    }
                }
            }
            Label { anchors.centerIn: parent; visible: !controller.selectedSession.id && !app.dashboardVisible; text: "Create a session to open a terminal"; color: "#8795a9" }
        }
    }
    footer: Label {
        height: controller.error ? 30 : 24
        leftPadding: 14; verticalAlignment: Text.AlignVCenter
        text: controller.error || "Ctrl+Shift+T  New session     Ctrl+J  Scratch     Ctrl+`  Quick     Ctrl+Shift+Q  Quit"
        color: controller.error ? "#f5b861" : "#8795a9"; font.pixelSize: 11
        background: Rectangle { color: "#18202b" }
    }
    Dialog {
        id: workspaceDialog; anchors.centerIn: parent; title: "New workspace"; modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        TextField { id: workspaceName; placeholderText: "Workspace name"; focus: true }
        onAccepted: { if (workspaceName.text.trim()) controller.command("workspace.new", {name: workspaceName.text}); workspaceName.clear() }
    }
    Dialog {
        id: prompt; objectName: "remotePrompt"; anchors.centerIn: parent; width: Math.min(620, app.width - 60); modal: true
        focus: true
        contentHeight: prompt.job && prompt.job.kind === "pick" ? 380 : 160
        closePolicy: Popup.CloseOnEscape
        property var job: controller.dialogs.length ? controller.dialogs[0] : null
        property var config: job ? job.args : ({})
        property string shownJob: ""
        title: job && job.kind === "pick" ? (config.prompt || "Choose an item") : (config.title || "Question")
        onJobChanged: {
            if (job && job.id !== shownJob) {
                shownJob = job.id; query.text = job.args.query || ""; input.text = job.args.value || ""; open()
                if (job.kind === "pick") query.forceActiveFocus(); else if (job.args.input) input.forceActiveFocus(); else prompt.forceActiveFocus()
            } else if (!job) { shownJob = ""; close() }
        }
        onRejected: if (job) controller.answer(job.id, "", "", true)
        contentItem: ColumnLayout {
            id: promptLayout
            spacing: 14
            Label { visible: !!prompt.config.message; text: prompt.config.message || ""; wrapMode: Text.Wrap; Layout.fillWidth: true }
            TextField { id: query; objectName: "remoteQuery"; visible: prompt.job && prompt.job.kind === "pick"; placeholderText: "Filter choices…"; Layout.fillWidth: true }
            ScrollView {
                id: pickScroll
                visible: prompt.job && prompt.job.kind === "pick"
                Layout.fillWidth: true
                Layout.preferredWidth: prompt.width - 40
                Layout.preferredHeight: 300
                implicitWidth: prompt.width - 40
                implicitHeight: visible ? 300 : 0
                contentWidth: availableWidth
                contentHeight: pickColumn.height
                Column {
                    id: pickColumn
                    width: pickScroll.availableWidth > 0 ? pickScroll.availableWidth : (prompt.width - 40)
                    height: childrenRect.height
                    Repeater {
                        model: prompt.config.items || []
                        delegate: ItemDelegate {
                            required property var modelData
                            width: parent ? parent.width : (prompt.width - 40)
                            visible: {
                                const needle = query.text.toLowerCase(), hay = modelData.label.toLowerCase()
                                let j = 0; for (let i = 0; i < hay.length && j < needle.length; ++i) if (hay[i] === needle[j]) ++j
                                return j === needle.length
                            }
                            height: visible ? implicitHeight : 0
                            objectName: "pick-" + modelData.id
                            text: modelData.label + (modelData.subtitle ? "  ·  " + modelData.subtitle : "")
                            onClicked: controller.answer(prompt.job.id, modelData.id, "")
                        }
                    }
                }
            }
            ScrollView {
                visible: !!prompt.config.input; Layout.fillWidth: true; Layout.preferredHeight: prompt.config.input === "multiline" ? 140 : 55
                implicitHeight: visible ? (prompt.config.input === "multiline" ? 140 : 55) : 0
                TextArea { id: input; objectName: "remoteInput"; placeholderText: prompt.config.placeholder || ""; wrapMode: TextEdit.Wrap }
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                Button { visible: prompt.job && prompt.job.kind === "pick" && !!prompt.config.allowCustom; text: "Use typed value"; onClicked: controller.answer(prompt.job.id, "", query.text) }
                Repeater {
                    model: prompt.job && prompt.job.kind === "ask" ? (prompt.config.buttons || []) : []
                    delegate: Button { required property var modelData; objectName: "answer-" + modelData.id; text: modelData.label; onClicked: controller.answer(prompt.job.id, modelData.id, input.text) }
                }
                Button { visible: prompt.job && prompt.job.kind === "pick"; text: "Cancel"; onClicked: controller.answer(prompt.job.id, "", "", true) }
            }
        }
    }
    Window {
        id: quickWindow; objectName: "quickWindow"; width: 800; height: 440; title: "Quick Terminal"
        color: "#10151e"; flags: Qt.Tool | Qt.WindowStaysOnTopHint
        visible: controller.quickVisible
        onVisibleChanged: if (visible) { requestActivate(); quickTerminal.forceActiveFocus() }
        onClosing: function(close) { close.accepted = false; controller.command("quick", {mode: "off"}) }
        TerminalSurface { id: quickTerminal; anchors.fill: parent; anchors.margins: 8; bridge: controller; paneId: controller.quickVisible ? controller.quickPane : "" }
        Shortcut { sequence: "Ctrl+`"; onActivated: controller.toggleQuick() }
    }
}
