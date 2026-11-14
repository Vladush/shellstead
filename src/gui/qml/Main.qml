import QtQml.Models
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
    property bool sidebarVisible: true
    property bool dashboardVisible: false
    function statusColor(session) {
        if (session.statusColor) return session.statusColor
        return {active: "#6dd6ad", blocked: "#f5b861", completed: "#76a9ff", idle: "#657286"}[session.status] || "#657286"
    }
    function statusGlyph(session) { return {active: "●", blocked: "◆", completed: "✓", idle: "○"}[session.status] || "○" }
    function focusTerminal() {
        if (!app.dashboardVisible && !controller.dialogs.length && mainSessionLoader.item) {
            mainSessionLoader.item.focusTerminal()
        }
    }
    function toggleSidebar() {
        app.sidebarVisible = !app.sidebarVisible
        Qt.callLater(app.focusTerminal)
    }
    function selectSession(sessionId) {
        app.dashboardVisible = false
        controller.command("session.select", {}, sessionId)
    }
    function workspaceIdForSession(sessionId) {
        const spaces = controller.workspaces || []
        for (let i = 0; i < spaces.length; ++i) {
            const sessions = spaces[i].sessions || []
            for (let j = 0; j < sessions.length; ++j) {
                if (sessions[j].id === sessionId) return spaces[i].id || ""
                const companions = sessions[j].companions || []
                for (let k = 0; k < companions.length; ++k) {
                    if (companions[k].id === sessionId) return spaces[i].id || ""
                }
            }
        }
        return ""
    }
    function openWorkspaceMenu(ws, sourceItem, x, y) {
        if (!ws) return
        workspaceMenu.workspaceId = ws.id || ""
        workspaceMenu.workspaceName = ws.name || ""
        workspaceMenu.workspaceCollapsed = !!ws.collapsed
        workspaceMenu.workspaceFlagged = !!ws.flagged
        workspaceMenu.popup(sourceItem, x, y)
    }
    function openSessionMenu(session, workspaceId, sourceItem, x, y) {
        if (!session) return
        sessionMenu.sessionId = session.id || ""
        sessionMenu.sessionName = session.name || ""
        sessionMenu.parentId = session.parentID || ""
        sessionMenu.workspaceId = workspaceId || app.workspaceIdForSession(session.id)
        sessionMenu.isSplit = !!session.split
        sessionMenu.splitAxis = session.splitAxis || "vertical"
        sessionMenu.isScratch = !!session.scratch
        sessionMenu.isFlagged = !!session.flagged
        sessionMenu.popup(sourceItem, x, y)
    }
    Shortcut { sequence: "Ctrl+J"; onActivated: controller.command("session.scratch", {mode: "toggle"}) }
    Shortcut { sequence: "Ctrl+`"; onActivated: controller.toggleQuick() }
    Shortcut { sequence: "Ctrl+Shift+B"; onActivated: app.toggleSidebar() }
    Shortcut { sequence: "Ctrl+Shift+T"; onActivated: controller.command("session.new", {}) }
    Shortcut { sequence: "Ctrl+Shift+D"; onActivated: controller.command("session.split", {mode: "toggle", axis: "vertical"}) }
    Shortcut { sequence: "Ctrl+Shift+Q"; onActivated: controller.quit() }
    header: ToolBar {
        background: Rectangle { color: "#18202b"; border.color: "#283446" }
        RowLayout {
            anchors.fill: parent; anchors.leftMargin: 10; anchors.rightMargin: 10; spacing: 10
            ToolButton {
                id: sidebarButton
                objectName: "sidebarButton"
                checkable: true
                checked: app.sidebarVisible
                focusPolicy: Qt.NoFocus
                padding: 6
                ToolTip.visible: hovered
                ToolTip.text: (app.sidebarVisible ? "Hide" : "Show") + " workspaces panel (Ctrl+Shift+B)"
                onClicked: app.toggleSidebar()
                contentItem: Item {
                    implicitWidth: 16
                    implicitHeight: 12
                    Rectangle {
                        anchors.centerIn: parent
                        width: 15
                        height: 11
                        radius: 2
                        color: "transparent"
                        border.color: app.sidebarVisible ? "#6dd6ad" : "#8795a9"
                        border.width: 1
                        Rectangle {
                            x: 1; y: 1; width: 4; height: parent.height - 2
                            color: app.sidebarVisible ? "#6dd6ad" : "transparent"
                        }
                        Rectangle {
                            x: 5; y: 1; width: 1; height: parent.height - 2
                            color: app.sidebarVisible ? "#6dd6ad" : "#8795a9"
                        }
                    }
                }
            }
            Label { text: "Shellstead"; font.pixelSize: 18; font.bold: true; color: "#6dd6ad" }
            Label { text: controller.selectedSession.name || "Terminal"; color: "#c5cfdd"; elide: Text.ElideRight; Layout.fillWidth: true }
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
            id: sidebarPanel
            objectName: "sidebarPanel"
            visible: app.sidebarVisible
            Layout.preferredWidth: 246; Layout.fillHeight: true; color: "#171f2a"
            ColumnLayout {
                anchors.fill: parent; anchors.margins: 12; spacing: 10
                Item {
                    id: workspacesHeader
                    Layout.fillWidth: true
                    implicitHeight: workspacesHeaderRow.implicitHeight
                    MouseArea {
                        anchors.fill: parent
                        acceptedButtons: Qt.RightButton
                        onClicked: function(mouse) { workspacesHeaderMenu.popup(workspacesHeader, mouse.x, mouse.y) }
                    }
                    RowLayout {
                        id: workspacesHeaderRow
                        anchors.fill: parent
                        Label { text: "WORKSPACES"; font.pixelSize: 11; font.letterSpacing: 1.2; color: "#8795a9"; Layout.fillWidth: true }
                        ToolButton {
                            objectName: "newWorkspaceButton"
                            text: "+"
                            focusPolicy: Qt.NoFocus
                            ToolTip.visible: hovered
                            ToolTip.text: "New workspace"
                            onClicked: workspaceDialog.open()
                        }
                    }
                }
                ScrollView {
                    Layout.fillWidth: true; Layout.fillHeight: true; clip: true
                    Column {
                        width: parent.width; spacing: 14
                        Repeater {
                            model: controller.workspaces
                            delegate: Column {
                                required property var modelData
                                property var workspaceData: modelData
                                width: parent.width; spacing: 3
                                Item {
                                    id: workspaceHeader
                                    objectName: "workspaceEntry-" + workspaceData.id
                                    width: parent.width
                                    height: workspaceHeaderRow.implicitHeight
                                    MouseArea {
                                        anchors.fill: parent
                                        acceptedButtons: Qt.RightButton
                                        onClicked: function(mouse) { app.openWorkspaceMenu(workspaceData, workspaceHeader, mouse.x, mouse.y) }
                                    }
                                    RowLayout {
                                        id: workspaceHeaderRow
                                        anchors.fill: parent
                                        spacing: 2
                                        ToolButton {
                                            objectName: "workspaceCollapse-" + workspaceData.id
                                            text: workspaceData.collapsed ? "▸" : "▾"
                                            focusPolicy: Qt.NoFocus
                                            padding: 2
                                            implicitWidth: 22
                                            implicitHeight: 24
                                            palette.buttonText: "#8795a9"
                                            ToolTip.visible: hovered
                                            ToolTip.text: workspaceData.collapsed ? "Expand workspace" : "Collapse workspace"
                                            onClicked: controller.command(workspaceData.collapsed ? "workspace.expand" : "workspace.collapse", {}, workspaceData.id)
                                        }
                                        Label {
                                            text: (workspaceData.flagged ? "⚑ " : "") + workspaceData.name
                                            font.bold: true
                                            color: workspaceData.active ? "#e4e9f2" : "#cbd6e5"
                                            elide: Text.ElideRight
                                            Layout.fillWidth: true
                                        }
                                        ToolButton {
                                            objectName: "workspaceNewSession-" + workspaceData.id
                                            text: "+"
                                            focusPolicy: Qt.NoFocus
                                            ToolTip.visible: hovered
                                            ToolTip.text: "New session"
                                            onClicked: controller.command("session.new", {workspace: workspaceData.id})
                                        }
                                    }
                                }
                                Repeater {
                                    model: workspaceData.collapsed ? [] : workspaceData.sessions
                                    delegate: Column {
                                        required property var modelData
                                        width: parent.width; spacing: 2
                                        ItemDelegate {
                                            id: sessionEntry
                                            objectName: "sessionEntry-" + modelData.id
                                            width: parent.width; highlighted: modelData.active
                                            text: (modelData.flagged ? "⚑ " : "") + app.statusGlyph(modelData) + "   " + modelData.name
                                            palette.text: app.statusColor(modelData)
                                            onClicked: app.selectSession(modelData.id)
                                            ToolTip.visible: hovered; ToolTip.text: modelData.cwd + " · " + modelData.status
                                            MouseArea {
                                                anchors.fill: parent
                                                acceptedButtons: Qt.RightButton
                                                onClicked: function(mouse) { app.openSessionMenu(modelData, workspaceData.id, sessionEntry, mouse.x, mouse.y) }
                                            }
                                        }
                                        Repeater {
                                            model: modelData.companions || []
                                            delegate: ItemDelegate {
                                                id: companionEntry
                                                required property var modelData
                                                objectName: "sessionEntry-" + modelData.id
                                                x: 17; width: parent.width - 17; highlighted: modelData.active
                                                text: (modelData.flagged ? "⚑ " : "") + app.statusGlyph(modelData) + "   " + modelData.name
                                                palette.text: app.statusColor(modelData)
                                                onClicked: app.selectSession(modelData.id)
                                                ToolTip.visible: hovered; ToolTip.text: modelData.cwd + " · " + modelData.status
                                                MouseArea {
                                                    anchors.fill: parent
                                                    acceptedButtons: Qt.RightButton
                                                    onClicked: function(mouse) { app.openSessionMenu(modelData, workspaceData.id, companionEntry, mouse.x, mouse.y) }
                                                }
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
                id: mainSessionLoader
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
                            objectName: "dashboardTile-" + modelData.id
                            Layout.fillWidth: true; Layout.fillHeight: true; Layout.preferredWidth: 300; Layout.preferredHeight: 200
                            color: tileMouse.containsMouse ? "#1d2837" : "#18222f"
                            border.color: modelData.active ? "#6dd6ad" : (tileMouse.containsMouse ? "#5b799e" : "#334257")
                            border.width: modelData.active ? 2 : 1
                            radius: 5
                            RowLayout {
                                id: tileHeader
                                anchors.top: parent.top; anchors.left: parent.left; anchors.right: parent.right
                                anchors.topMargin: 5; anchors.leftMargin: 9; anchors.rightMargin: 5; spacing: 6
                                z: 2
                                Label {
                                    text: (modelData.flagged ? "⚑ " : "") + app.statusGlyph(modelData) + " " + modelData.name
                                    color: app.statusColor(modelData)
                                    elide: Text.ElideRight
                                    Layout.fillWidth: true
                                }
                                Label {
                                    visible: !!modelData.active
                                    text: "ACTIVE"
                                    font.pixelSize: 10
                                    font.bold: true
                                    color: "#6dd6ad"
                                }
                                ToolButton {
                                    objectName: "dashboardClose-" + modelData.id
                                    text: "×"
                                    font.pixelSize: 14
                                    focusPolicy: Qt.NoFocus
                                    padding: 2
                                    implicitWidth: 24
                                    implicitHeight: 24
                                    palette.buttonText: hovered ? "#ff8b8b" : "#8795a9"
                                    ToolTip.visible: hovered
                                    ToolTip.text: "Close session"
                                    onClicked: controller.command("session.close", {}, modelData.id)
                                }
                            }
                            SessionView {
                                anchors.top: tileHeader.bottom; anchors.bottom: parent.bottom
                                anchors.left: parent.left; anchors.right: parent.right; anchors.margins: 5
                                session: modelData; viewOnly: true; z: 0
                            }
                            MouseArea {
                                id: tileMouse
                                objectName: "dashboardSelect-" + modelData.id
                                anchors.fill: parent
                                z: 1
                                hoverEnabled: true
                                acceptedButtons: Qt.LeftButton | Qt.RightButton
                                cursorShape: Qt.PointingHandCursor
                                onClicked: function(mouse) {
                                    if (mouse.button === Qt.RightButton) {
                                        app.openSessionMenu(modelData, "", tileMouse, mouse.x, mouse.y)
                                    } else {
                                        app.selectSession(modelData.id)
                                    }
                                }
                            }
                        }
                    }
                }
            }
            ColumnLayout {
                anchors.centerIn: parent
                spacing: 10
                visible: (!controller.selectedSession.id && !app.dashboardVisible) || (app.dashboardVisible && controller.dashboard.length === 0)
                Label {
                    Layout.alignment: Qt.AlignHCenter
                    text: "Create a session to open a terminal"
                    color: "#8795a9"
                }
                Button {
                    objectName: "emptyNewSessionButton"
                    Layout.alignment: Qt.AlignHCenter
                    text: "+ New session"
                    onClicked: {
                        app.dashboardVisible = false
                        controller.command("session.new", {})
                    }
                }
            }
        }
    }
    footer: Label {
        height: controller.error ? 30 : 24
        leftPadding: 14; verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight
        text: controller.error || "Ctrl+Shift+T  New session     Ctrl+J  Scratch     Ctrl+`  Quick     Ctrl+Shift+B  Sidebar     Ctrl+Shift+Q  Quit"
        color: controller.error ? "#f5b861" : "#8795a9"; font.pixelSize: 11
        background: Rectangle { color: "#18202b" }
    }
    Menu {
        id: workspacesHeaderMenu
        objectName: "workspacesHeaderMenu"
        MenuItem {
            objectName: "headerMenuNewWorkspace"
            text: "New workspace…"
            onTriggered: workspaceDialog.open()
        }
        MenuItem {
            objectName: "headerMenuHideSidebar"
            text: "Hide workspaces panel"
            onTriggered: app.toggleSidebar()
        }
    }
    Menu {
        id: workspaceMenu
        objectName: "workspaceMenu"
        property string workspaceId: ""
        property string workspaceName: ""
        property bool workspaceCollapsed: false
        property bool workspaceFlagged: false
        MenuItem {
            objectName: "wsMenuSelect"
            text: "Select workspace"
            onTriggered: {
                app.dashboardVisible = false
                controller.command("workspace.select", {}, workspaceMenu.workspaceId)
            }
        }
        MenuItem {
            objectName: "wsMenuNewSession"
            text: "New session"
            onTriggered: controller.command("session.new", {workspace: workspaceMenu.workspaceId})
        }
        MenuItem {
            objectName: "wsMenuRename"
            text: "Rename…"
            onTriggered: renameDialog.openFor("workspace.rename", workspaceMenu.workspaceId, "Rename workspace", workspaceMenu.workspaceName)
        }
        MenuItem {
            objectName: "wsMenuCollapse"
            text: workspaceMenu.workspaceCollapsed ? "Expand" : "Collapse"
            onTriggered: controller.command(workspaceMenu.workspaceCollapsed ? "workspace.expand" : "workspace.collapse", {}, workspaceMenu.workspaceId)
        }
        MenuItem {
            objectName: "wsMenuFlag"
            text: workspaceMenu.workspaceFlagged ? "Unflag" : "Flag"
            onTriggered: controller.command("workspace.flag", {value: !workspaceMenu.workspaceFlagged}, workspaceMenu.workspaceId)
        }
        MenuSeparator {}
        MenuItem {
            objectName: "wsMenuClose"
            text: "Close workspace"
            enabled: controller.workspaces.length > 1
            onTriggered: controller.command("workspace.close", {}, workspaceMenu.workspaceId)
        }
    }
    Menu {
        id: sessionMenu
        objectName: "sessionMenu"
        property string sessionId: ""
        property string sessionName: ""
        property string parentId: ""
        property string workspaceId: ""
        property bool isSplit: false
        property string splitAxis: "vertical"
        property bool isScratch: false
        property bool isFlagged: false
        MenuItem {
            objectName: "sessionMenuSelect"
            text: "Activate"
            onTriggered: app.selectSession(sessionMenu.sessionId)
        }
        MenuItem {
            objectName: "sessionMenuCompanion"
            text: "New companion"
            onTriggered: {
                app.dashboardVisible = false
                controller.command("session.companion.new", {name: "companion"}, sessionMenu.sessionId)
            }
        }
        MenuItem {
            objectName: "sessionMenuRename"
            text: "Rename…"
            onTriggered: renameDialog.openFor("session.rename", sessionMenu.sessionId, "Rename session", sessionMenu.sessionName)
        }
        MenuSeparator {}
        MenuItem {
            objectName: "sessionMenuSplitV"
            text: "Split ↔"
            onTriggered: controller.command("session.split", {mode: "on", axis: "vertical"}, sessionMenu.sessionId)
        }
        MenuItem {
            objectName: "sessionMenuSplitH"
            text: "Split ↕"
            onTriggered: controller.command("session.split", {mode: "on", axis: "horizontal"}, sessionMenu.sessionId)
        }
        MenuItem {
            objectName: "sessionMenuSplitClose"
            text: "Close split"
            enabled: sessionMenu.isSplit
            onTriggered: controller.command("session.split.close", {}, sessionMenu.sessionId)
        }
        MenuItem {
            objectName: "sessionMenuScratch"
            text: sessionMenu.isScratch ? "Exit scratch" : "Scratch"
            onTriggered: controller.command("session.scratch", {mode: "toggle"}, sessionMenu.sessionId)
        }
        MenuSeparator {}
        MenuItem {
            objectName: "sessionMenuFlag"
            text: sessionMenu.isFlagged ? "Unflag" : "Flag"
            onTriggered: controller.command("session.flag", {value: !sessionMenu.isFlagged}, sessionMenu.sessionId)
        }
        Menu {
            id: moveWorkspaceMenu
            title: "Move to workspace"
            enabled: !sessionMenu.parentId && controller.workspaces.length > 1
            Instantiator {
                model: controller.workspaces
                delegate: MenuItem {
                    required property var modelData
                    objectName: "sessionMenuMove-" + modelData.id
                    text: modelData.name
                    enabled: modelData.id !== sessionMenu.workspaceId
                    onTriggered: controller.command("session.move", {workspace: modelData.id}, sessionMenu.sessionId)
                }
                onObjectAdded: function(index, object) { moveWorkspaceMenu.insertItem(index, object) }
                onObjectRemoved: function(index, object) { if (moveWorkspaceMenu) moveWorkspaceMenu.removeItem(object) }
            }
        }
        MenuSeparator {}
        MenuItem {
            objectName: "sessionMenuClose"
            text: "Close session"
            onTriggered: controller.command("session.close", {}, sessionMenu.sessionId)
        }
    }
    Dialog {
        id: workspaceDialog; anchors.centerIn: parent; title: "New workspace"; modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: Qt.callLater(function() { workspaceName.forceActiveFocus() })
        TextField { id: workspaceName; placeholderText: "Workspace name"; focus: true; onAccepted: workspaceDialog.accept() }
        onAccepted: { if (workspaceName.text.trim()) controller.command("workspace.new", {name: workspaceName.text.replace(/[\r\n\t]+/g, " ").trim()}); workspaceName.clear() }
    }
    Dialog {
        id: renameDialog
        objectName: "renameDialog"
        anchors.centerIn: parent
        modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        property string commandName: ""
        property string targetId: ""
        function openFor(commandName, targetId, dialogTitle, currentName) {
            renameDialog.commandName = commandName
            renameDialog.targetId = targetId
            renameDialog.title = dialogTitle
            renameInput.text = currentName || ""
            renameDialog.open()
            Qt.callLater(function() {
                renameInput.forceActiveFocus()
                renameInput.selectAll()
            })
        }
        TextField {
            id: renameInput
            objectName: "renameInput"
            placeholderText: "Name"
            focus: true
            onAccepted: renameDialog.accept()
        }
        onAccepted: {
            const clean = renameInput.text.replace(/[\r\n\t]+/g, " ").trim()
            if (clean && renameDialog.commandName && renameDialog.targetId) {
                controller.command(renameDialog.commandName, {name: clean}, renameDialog.targetId)
            }
        }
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
