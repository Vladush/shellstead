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
    color: bgColor
    palette.window: bgColor; palette.windowText: textColor
    palette.base: isLight ? "#ffffff" : "#1c2532"; palette.text: textColor; palette.button: isLight ? "#dce3ec" : "#253143"
    palette.buttonText: textColor; palette.highlight: isLight ? "#cdebe0" : "#386a59"; palette.highlightedText: isLight ? "#1b2430" : "#ffffff"
    readonly property bool isLight: !!(controller.ui && controller.ui.theme === "light")
    readonly property string bgColor: isLight ? "#f4f6f9" : "#10151e"
    readonly property string chromeColor: isLight ? "#e8edf3" : "#18202b"
    readonly property string sidebarColor: isLight ? "#eef2f7" : "#171f2a"
    readonly property string borderColor: isLight ? "#c8d2e0" : "#283446"
    readonly property string textColor: isLight ? "#1b2430" : "#e4e9f2"
    readonly property string mutedColor: isLight ? "#526071" : "#8795a9"
    readonly property string cardColor: isLight ? "#ffffff" : "#18222f"
    readonly property string cardHoverColor: isLight ? "#eef3f9" : "#1d2837"
    readonly property string brandColor: isLight ? "#157a55" : "#6dd6ad"
    readonly property string brandHoverColor: isLight ? "#1e996b" : "#8df0c9"
    property bool sidebarVisible: true
    property bool dashboardVisible: false
    property bool prevAppliedServerDashboard: false
    property int pendingDashboardCommands: 0
    property bool awaitingDashboardSnapshot: false
    property var lastServerGeom: ({})
    property var swarmModes: ({})
    property var swarmLeads: ({})
    property var swarmHidden: ({})
    readonly property var currentRootSession: app.rootSessionFor(controller.selectedSession, controller.workspaces)
    readonly property string currentSwarmMode: app.swarmModeFor(currentRootSession.id || "", app.swarmModes)
    readonly property var currentSwarmTiles: app.swarmTilesFor(currentRootSession, app.swarmLeads, app.swarmHidden)
    readonly property bool swarmActive: !app.dashboardVisible && app.currentSwarmMode !== "solo" && app.currentSwarmTiles.length > 1
    function statusColor(session) {
        if (session.statusColor) return session.statusColor
        return {
            active: app.brandColor,
            blocked: app.isLight ? "#b45309" : "#f5b861",
            completed: app.isLight ? "#1d4ed8" : "#76a9ff",
            idle: app.isLight ? "#526071" : "#657286"
        }[session.status] || (app.isLight ? "#526071" : "#657286")
    }
    function statusGlyph(session) { return {active: "●", blocked: "◆", completed: "✓", idle: "○"}[session.status] || "○" }
    function setDashboardVisible(value) {
        const next = !!value
        const changed = app.dashboardVisible !== next
        if (changed) {
            app.dashboardVisible = next
        }
        if (changed || app.prevAppliedServerDashboard !== next || app.pendingDashboardCommands > 0 || app.awaitingDashboardSnapshot) {
            app.pendingDashboardCommands += 1
            app.awaitingDashboardSnapshot = true
            controller.command("dashboard.control", {mode: next ? "on" : "off"})
        }
        Qt.callLater(app.focusTerminal)
    }
    function findActiveSwarmView(item) {
        if (!item) return null
        if (typeof item.focusTerminal === "function" && item.isActiveTile) return item
        const list = item.children || []
        for (let i = 0; i < list.length; ++i) {
            const found = findActiveSwarmView(list[i])
            if (found) return found
        }
        return null
    }
    function focusTerminal() {
        if (app.dashboardVisible || controller.dialogs.length ||
            aboutDialog.opened || workspaceDialog.opened || renameDialog.opened) {
            return
        }
        if (app.swarmActive && swarmViewLoader.item) {
            const activeView = app.findActiveSwarmView(swarmViewLoader.item)
            if (activeView) activeView.focusTerminal()
        } else if (mainSessionLoader.item) {
            mainSessionLoader.item.focusTerminal()
        }
    }
    function workspaceSummary() {
        const spaces = controller.workspaces || []
        let sessions = 0
        let companions = 0
        for (let i = 0; i < spaces.length; ++i) {
            const list = spaces[i].sessions || []
            sessions += list.length
            for (let j = 0; j < list.length; ++j) companions += (list[j].companions || []).length
        }
        const total = sessions + companions
        const wsText = spaces.length === 1 ? "1 workspace" : spaces.length + " workspaces"
        const sessText = total === 1 ? "1 session" : total + " sessions"
        if (!companions) return wsText + " · " + sessText
        const compText = companions === 1 ? "1 companion" : companions + " companions"
        return wsText + " · " + sessText + " (" + compText + ")"
    }
    function sessionMatchesFilter(session, query) {
        if (!query || !query.length) return true
        const q = query.toLowerCase()
        const fields = [session.name, session.cwd, session.status, session.context, session.info]
        for (let i = 0; i < fields.length; ++i) {
            if (fields[i] && String(fields[i]).toLowerCase().indexOf(q) >= 0) return true
        }
        const companions = session.companions || []
        for (let j = 0; j < companions.length; ++j) {
            const c = companions[j]
            const cFields = [c.name, c.cwd, c.status, c.context, c.info]
            for (let k = 0; k < cFields.length; ++k) {
                if (cFields[k] && String(cFields[k]).toLowerCase().indexOf(q) >= 0) return true
            }
        }
        return false
    }
    function filteredSessions(ws) {
        if (!ws || ws.collapsed) return []
        const list = ws.sessions || []
        const q = ws.filter || ""
        if (!q.length) return list
        return list.filter(function(s) { return app.sessionMatchesFilter(s, q) })
    }
    function workspaceTooltip(ws) {
        const parts = [ws.name || "workspace"]
        if (ws.context) parts.push("Context: " + ws.context)
        if (ws.info) parts.push("Info: " + ws.info)
        if (ws.filter) parts.push("Filter: " + ws.filter)
        return parts.join("\n")
    }
    function sessionTooltip(session) {
        const parts = [(session.cwd || "") + " · " + (session.status || "idle")]
        if (session.context) parts.push("Context: " + session.context)
        if (session.info) parts.push("Info: " + session.info)
        return parts.join("\n")
    }
    function rootSessionFor(selected, spaces) {
        if (!selected || !selected.id) return ({})
        const targetId = selected.parentID || selected.id
        const list = spaces || []
        for (let i = 0; i < list.length; ++i) {
            const sessions = list[i].sessions || []
            for (let j = 0; j < sessions.length; ++j) {
                if (sessions[j].id === targetId) return sessions[j]
            }
        }
        return selected
    }
    function swarmModeFor(rootId, modes) {
        if (!rootId) return "solo"
        const map = modes || app.swarmModes
        return map[rootId] || "solo"
    }
    function swarmModeLabel(rootId, modes) {
        const mode = app.swarmModeFor(rootId, modes)
        return ({
            "solo": "Solo",
            "main-stack": "Main + Stack",
            "grid": "Grid",
            "columns": "Columns",
            "rows": "Rows"
        })[mode] || "Solo"
    }
    function setSwarmMode(rootId, mode) {
        if (!rootId) return
        const next = Object.assign({}, app.swarmModes)
        next[rootId] = mode
        app.swarmModes = next
        Qt.callLater(app.focusTerminal)
    }
    function promoteSwarmTile(rootId, sessionId) {
        if (!rootId || !sessionId) return
        const next = Object.assign({}, app.swarmLeads)
        next[rootId] = sessionId
        app.swarmLeads = next
    }
    function setTileHidden(sessionId, hidden) {
        if (!sessionId) return
        const next = Object.assign({}, app.swarmHidden)
        if (hidden) next[sessionId] = true
        else delete next[sessionId]
        app.swarmHidden = next
    }
    function hasHiddenCompanions(root, hiddenMap) {
        if (!root || !root.companions) return false
        const map = hiddenMap || app.swarmHidden
        const list = root.companions || []
        for (let i = 0; i < list.length; ++i) {
            if (map[list[i].id]) return true
        }
        return false
    }
    function unhideAllTiles(root) {
        if (!root || !root.companions) return
        const next = Object.assign({}, app.swarmHidden)
        const list = root.companions || []
        for (let i = 0; i < list.length; ++i) delete next[list[i].id]
        app.swarmHidden = next
    }
    function swarmTilesFor(root, leadsMap, hiddenMap) {
        if (!root || !root.id) return []
        const hidden = hiddenMap || app.swarmHidden
        const leads = leadsMap || app.swarmLeads
        const all = [root]
        const companions = root.companions || []
        for (let i = 0; i < companions.length; ++i) {
            if (!hidden[companions[i].id]) all.push(companions[i])
        }
        const leadId = leads[root.id]
        if (!leadId || leadId === root.id) return all
        const ordered = []
        let leadTile = null
        for (let j = 0; j < all.length; ++j) {
            if (all[j].id === leadId) leadTile = all[j]
            else ordered.push(all[j])
        }
        return leadTile ? [leadTile].concat(ordered) : all
    }
    function swarmSessionById(sessionId, root) {
        if (!sessionId || !root || !root.id) return ({})
        if (root.id === sessionId) return root
        const list = root.companions || []
        for (let i = 0; i < list.length; ++i) {
            if (list[i].id === sessionId) return list[i]
        }
        return ({})
    }
    function syncIdListModel(model, ids) {
        if (!model) return
        const target = ids || []
        for (let i = model.count - 1; i >= 0; --i) {
            if (target.indexOf(model.get(i).tileId) < 0) model.remove(i, 1)
        }
        for (let j = 0; j < target.length; ++j) {
            const wantId = target[j]
            let found = -1
            for (let k = j; k < model.count; ++k) {
                if (model.get(k).tileId === wantId) { found = k; break }
            }
            if (found < 0) {
                model.insert(j, {tileId: wantId})
            } else if (found !== j) {
                model.move(found, j, 1)
            }
        }
    }
    function addSwarmPanel() {
        const root = app.currentRootSession
        if (!root || !root.id) return
        app.setDashboardVisible(false)
        if (app.swarmModeFor(root.id, app.swarmModes) === "solo") {
            app.setSwarmMode(root.id, "main-stack")
        }
        app.unhideAllTiles(root)
        const panelNum = (root.companions || []).length + 2
        controller.command("session.companion.new", {name: "panel " + panelNum}, root.id)
    }
    function toggleSidebar() {
        app.sidebarVisible = !app.sidebarVisible
        Qt.callLater(app.focusTerminal)
    }
    function selectSession(sessionId) {
        app.setDashboardVisible(false)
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
        sessionMenu.rootId = session.parentID || session.id || ""
        sessionMenu.workspaceId = workspaceId || app.workspaceIdForSession(session.id)
        sessionMenu.isSplit = !!session.split
        sessionMenu.splitAxis = session.splitAxis || "vertical"
        sessionMenu.isScratch = !!session.scratch
        sessionMenu.isFlagged = !!session.flagged
        sessionMenu.popup(sourceItem, x, y)
    }
    Connections {
        target: controller
        function onCommandFinished(commandName, response) {
            if (commandName === "dashboard.control" && app.pendingDashboardCommands > 0) {
                app.pendingDashboardCommands -= 1
                const remoteDash = !!(controller.ui && controller.ui.dashboard)
                if (app.pendingDashboardCommands === 0 && remoteDash === app.dashboardVisible) {
                    app.awaitingDashboardSnapshot = false
                    app.prevAppliedServerDashboard = remoteDash
                }
            }
        }
        function onStateChanged() {
            const uiMap = controller.ui || ({})
            const remoteDash = !!uiMap.dashboard
            if (app.pendingDashboardCommands > 0 || app.awaitingDashboardSnapshot) {
                if (app.pendingDashboardCommands === 0 && remoteDash === app.dashboardVisible) {
                    app.awaitingDashboardSnapshot = false
                    app.prevAppliedServerDashboard = remoteDash
                }
            } else if (remoteDash !== app.prevAppliedServerDashboard) {
                app.prevAppliedServerDashboard = remoteDash
                if (app.dashboardVisible !== remoteDash) {
                    app.dashboardVisible = remoteDash
                    Qt.callLater(app.focusTerminal)
                }
            }
            const geom = controller.geometry || ({})
            const prev = app.lastServerGeom || ({})
            const nextGeom = {}
            if (geom.x !== undefined) {
                nextGeom.x = geom.x
                if (geom.x !== prev.x) app.x = geom.x
            }
            if (geom.y !== undefined) {
                nextGeom.y = geom.y
                if (geom.y !== prev.y) app.y = geom.y
            }
            if (geom.width !== undefined) {
                nextGeom.width = geom.width
                if (geom.width !== prev.width) app.width = geom.width
            }
            if (geom.height !== undefined) {
                nextGeom.height = geom.height
                if (geom.height !== prev.height) app.height = geom.height
            }
            if (geom.enabled !== undefined) {
                nextGeom.enabled = !!geom.enabled
                if (prev.enabled === undefined || nextGeom.enabled !== !!prev.enabled) {
                    app.visibility = nextGeom.enabled ? Window.FullScreen : Window.Windowed
                }
            }
            app.lastServerGeom = nextGeom
        }
    }
    Shortcut { sequence: "Ctrl+J"; onActivated: controller.command("session.scratch", {mode: "toggle"}) }
    Shortcut { sequence: "Ctrl+`"; onActivated: controller.toggleQuick() }
    Shortcut { sequence: "Ctrl+Shift+B"; onActivated: app.toggleSidebar() }
    Shortcut { sequence: "Ctrl+Shift+T"; onActivated: controller.command("session.new", {}) }
    Shortcut { sequence: "Ctrl+Shift+P"; onActivated: if (controller.selectedSession.id) app.addSwarmPanel() }
    Shortcut { sequence: "Ctrl+Shift+D"; onActivated: controller.command("session.split", {mode: "toggle", axis: "vertical"}) }
    Shortcut { sequence: "Ctrl+Shift+Q"; onActivated: controller.quit() }
    header: ToolBar {
        background: Rectangle { color: app.chromeColor; border.color: app.borderColor }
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
                        border.color: app.sidebarVisible ? app.brandColor : app.mutedColor
                        border.width: 1
                        Rectangle {
                            x: 1; y: 1; width: 4; height: parent.height - 2
                            color: app.sidebarVisible ? app.brandColor : "transparent"
                        }
                        Rectangle {
                            x: 5; y: 1; width: 1; height: parent.height - 2
                            color: app.sidebarVisible ? app.brandColor : app.mutedColor
                        }
                    }
                }
            }
            Label {
                id: brandLabel
                objectName: "brandButton"
                text: "Shellstead"
                font.pixelSize: 18
                font.bold: true
                color: brandMouse.containsMouse ? app.brandHoverColor : app.brandColor
                ToolTip.visible: brandMouse.containsMouse
                ToolTip.text: "About Shellstead"
                MouseArea {
                    id: brandMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: aboutDialog.open()
                }
            }
            Label { text: controller.selectedSession.name || "Terminal"; color: app.isLight ? "#334155" : "#c5cfdd"; elide: Text.ElideRight; Layout.fillWidth: true }
            ToolButton { objectName: "newWindowButton"; text: "Window +"; onClicked: controller.command("window.new", {}) }
            ToolButton { text: "Split ↔"; enabled: !!controller.selectedSession.id; onClicked: controller.command("session.split", {mode: "on", axis: "vertical"}) }
            ToolButton { text: "Split ↕"; enabled: !!controller.selectedSession.id; onClicked: controller.command("session.split", {mode: "on", axis: "horizontal"}) }
            ToolButton {
                objectName: "addPanelButton"
                text: "Panel +"
                enabled: !!controller.selectedSession.id
                ToolTip.visible: hovered
                ToolTip.text: "Add companion panel to swarm view (Ctrl+Shift+P)"
                onClicked: app.addSwarmPanel()
            }
            ToolButton {
                id: swarmLayoutButton
                objectName: "swarmLayoutButton"
                text: "Layout: " + app.swarmModeLabel(app.currentRootSession.id || "", app.swarmModes)
                enabled: !!controller.selectedSession.id
                ToolTip.visible: hovered
                ToolTip.text: "Switch multi-panel swarm layout"
                onClicked: swarmLayoutMenu.popup(swarmLayoutButton, 0, swarmLayoutButton.height)
            }
            ToolButton { text: "Scratch"; checkable: true; checked: !!controller.selectedSession.scratch; onClicked: controller.command("session.scratch", {mode: "toggle"}) }
            ToolButton { text: "Quick"; onClicked: controller.toggleQuick() }
            ToolButton { objectName: "dashboardButton"; text: "Dashboard"; checkable: true; checked: app.dashboardVisible; onClicked: app.setDashboardVisible(!app.dashboardVisible) }
            ToolButton { objectName: "quitButton"; text: "Quit"; onClicked: controller.quit() }
        }
    }
    RowLayout {
        anchors.fill: parent; spacing: 1
        Rectangle {
            id: sidebarPanel
            objectName: "sidebarPanel"
            visible: app.sidebarVisible
            Layout.preferredWidth: 246; Layout.fillHeight: true; color: app.sidebarColor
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
                        Label { text: "WORKSPACES"; font.pixelSize: 11; font.letterSpacing: 1.2; color: app.mutedColor; Layout.fillWidth: true }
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
                                    ToolTip.visible: wsHeaderMouse.containsMouse
                                    ToolTip.text: app.workspaceTooltip(workspaceData)
                                    MouseArea {
                                        id: wsHeaderMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        acceptedButtons: Qt.RightButton
                                        onClicked: function(mouse) { app.openWorkspaceMenu(workspaceData, workspaceHeader, mouse.x, mouse.y) }
                                    }
                                    RowLayout {
                                        id: workspaceHeaderRow
                                        anchors.fill: parent
                                        spacing: 2
                                        Rectangle {
                                            visible: !!(workspaceData.tint && workspaceData.tint.length > 0)
                                            width: 3
                                            Layout.preferredHeight: 16
                                            radius: 1.5
                                            color: (workspaceData.tint && workspaceData.tint.length > 0) ? workspaceData.tint : "transparent"
                                        }
                                        ToolButton {
                                            objectName: "workspaceCollapse-" + workspaceData.id
                                            text: workspaceData.collapsed ? "▸" : "▾"
                                            focusPolicy: Qt.NoFocus
                                            padding: 2
                                            implicitWidth: 22
                                            implicitHeight: 24
                                            palette.buttonText: app.mutedColor
                                            ToolTip.visible: hovered
                                            ToolTip.text: workspaceData.collapsed ? "Expand workspace" : "Collapse workspace"
                                            onClicked: controller.command(workspaceData.collapsed ? "workspace.expand" : "workspace.collapse", {}, workspaceData.id)
                                        }
                                        Label {
                                            text: (workspaceData.flagged ? "⚑ " : "") + workspaceData.name
                                            font.bold: true
                                            color: workspaceData.active ? app.textColor : (app.isLight ? "#334155" : "#cbd6e5")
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
                                ToolButton {
                                    objectName: "workspaceClearFilter-" + workspaceData.id
                                    visible: !!(workspaceData.filter && workspaceData.filter.length > 0)
                                    height: visible ? implicitHeight : 0
                                    text: "Filter: " + (workspaceData.filter || "") + "  ×"
                                    font.pixelSize: 11
                                    focusPolicy: Qt.NoFocus
                                    padding: 3
                                    palette.buttonText: app.brandColor
                                    ToolTip.visible: hovered
                                    ToolTip.text: "Clear workspace filter"
                                    onClicked: controller.command("workspace.filter", {query: ""}, workspaceData.id)
                                }
                                Repeater {
                                    model: app.filteredSessions(workspaceData)
                                    delegate: Column {
                                        required property var modelData
                                        width: parent.width; spacing: 2
                                        ItemDelegate {
                                            id: sessionEntry
                                            objectName: "sessionEntry-" + modelData.id
                                            width: parent.width; highlighted: modelData.active
                                            leftPadding: (modelData.tint && modelData.tint.length > 0) ? 14 : 10
                                            text: (modelData.flagged ? "⚑ " : "") + app.statusGlyph(modelData) + "   " + modelData.name
                                            palette.text: app.statusColor(modelData)
                                            onClicked: app.selectSession(modelData.id)
                                            ToolTip.visible: hovered; ToolTip.text: app.sessionTooltip(modelData)
                                            Rectangle {
                                                visible: !!(modelData.tint && modelData.tint.length > 0)
                                                anchors { left: parent.left; top: parent.top; bottom: parent.bottom; leftMargin: 4; topMargin: 4; bottomMargin: 4 }
                                                width: 3; radius: 1.5
                                                color: (modelData.tint && modelData.tint.length > 0) ? modelData.tint : "transparent"
                                            }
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
                                                leftPadding: (modelData.tint && modelData.tint.length > 0) ? 14 : 10
                                                text: (modelData.flagged ? "⚑ " : "") + app.statusGlyph(modelData) + "   " + modelData.name
                                                palette.text: app.statusColor(modelData)
                                                onClicked: app.selectSession(modelData.id)
                                                ToolTip.visible: hovered; ToolTip.text: app.sessionTooltip(modelData)
                                                Rectangle {
                                                    visible: !!(modelData.tint && modelData.tint.length > 0)
                                                    anchors { left: parent.left; top: parent.top; bottom: parent.bottom; leftMargin: 4; topMargin: 4; bottomMargin: 4 }
                                                    width: 3; radius: 1.5
                                                    color: (modelData.tint && modelData.tint.length > 0) ? modelData.tint : "transparent"
                                                }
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
                Button { text: controller.selectedSession.parentID ? "Close panel" : "Close session"; Layout.fillWidth: true; enabled: !!controller.selectedSession.id; onClicked: controller.command("session.close", {}) }
                Label { text: controller.connected ? "● Connected" : "○ Reconnecting…"; color: controller.connected ? app.brandColor : (app.isLight ? "#b45309" : "#f5b861"); font.pixelSize: 11 }
            }
        }
        Item {
            Layout.fillWidth: true; Layout.fillHeight: true
            Component {
                id: swarmTileComponent
                Rectangle {
                    id: tileCard
                    readonly property var tileSession: parent ? (parent.tileSession || ({})) : ({})
                    readonly property int tileIndex: parent ? parent.tileIndex : 0
                    readonly property int tileTotal: parent ? parent.tileTotal : 0
                    readonly property string rootId: parent ? parent.rootId : ""
                    readonly property bool tileActive: !!tileSession.active || (controller.selectedSession.id === tileSession.id)
                    objectName: "swarmTile-" + (tileSession.id || "")
                    color: app.cardColor
                    border.color: tileActive ? app.brandColor : app.borderColor
                    border.width: tileActive ? 2 : 1
                    radius: 4
                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 4
                        spacing: 4
                        RowLayout {
                            id: tileBar
                            Layout.fillWidth: true
                            spacing: 4
                            Rectangle {
                                visible: !!(tileSession.tint && tileSession.tint.length > 0)
                                width: 3
                                Layout.preferredHeight: 14
                                radius: 1.5
                                color: (tileSession.tint && tileSession.tint.length > 0) ? tileSession.tint : "transparent"
                            }
                            Label {
                                text: (tileSession.flagged ? "⚑ " : "") + app.statusGlyph(tileSession) + " " + (tileSession.name || "panel")
                                color: app.statusColor(tileSession)
                                font.pixelSize: 12
                                font.bold: tileActive
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                            Label {
                                visible: tileIndex === 0
                                text: "MAIN"
                                font.pixelSize: 9
                                font.bold: true
                                color: app.brandColor
                            }
                            ToolButton {
                                objectName: "swarmPromote-" + (tileSession.id || "")
                                visible: tileIndex > 0
                                text: "★"
                                focusPolicy: Qt.NoFocus
                                padding: 2
                                implicitWidth: 22
                                implicitHeight: 22
                                ToolTip.visible: hovered
                                ToolTip.text: "Promote to main panel"
                                onClicked: {
                                    app.promoteSwarmTile(tileCard.rootId, tileSession.id)
                                    controller.command("session.select", {}, tileSession.id)
                                }
                            }
                            ToolButton {
                                objectName: "swarmSolo-" + (tileSession.id || "")
                                text: "□"
                                focusPolicy: Qt.NoFocus
                                padding: 2
                                implicitWidth: 22
                                implicitHeight: 22
                                ToolTip.visible: hovered
                                ToolTip.text: "Solo this panel"
                                onClicked: {
                                    app.setSwarmMode(tileCard.rootId, "solo")
                                    controller.command("session.select", {}, tileSession.id)
                                }
                            }
                            ToolButton {
                                objectName: "swarmHide-" + (tileSession.id || "")
                                visible: !!tileSession.parentID
                                text: "−"
                                focusPolicy: Qt.NoFocus
                                padding: 2
                                implicitWidth: 22
                                implicitHeight: 22
                                ToolTip.visible: hovered
                                ToolTip.text: "Hide from swarm grid"
                                onClicked: app.setTileHidden(tileSession.id, true)
                            }
                            ToolButton {
                                objectName: "swarmClose-" + (tileSession.id || "")
                                visible: tileTotal > 1
                                text: "×"
                                font.pixelSize: 13
                                focusPolicy: Qt.NoFocus
                                padding: 2
                                implicitWidth: 22
                                implicitHeight: 22
                                palette.buttonText: hovered ? "#ff8b8b" : app.mutedColor
                                ToolTip.visible: hovered
                                ToolTip.text: tileSession.parentID ? "Close panel" : "Close session"
                                onClicked: controller.command("session.close", {}, tileSession.id)
                            }
                        }
                        SessionView {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            session: tileCard.tileSession
                            isActiveTile: tileCard.tileActive
                        }
                    }
                }
            }
            Loader {
                id: mainSessionLoader
                anchors.fill: parent; anchors.margins: 8
                active: !app.dashboardVisible && !app.swarmActive
                sourceComponent: SessionView { session: controller.selectedSession }
            }
            Loader {
                id: swarmViewLoader
                objectName: "swarmView"
                anchors.fill: parent; anchors.margins: 8
                active: app.swarmActive
                sourceComponent: Item {
                    id: swarmContainer
                    anchors.fill: parent
                    ListModel { id: swarmStackModel }
                    ListModel { id: swarmGridModel }
                    function syncModels() {
                        const tiles = app.currentSwarmTiles || []
                        const allIds = tiles.map(function(t) { return t.id })
                        const stackIds = allIds.length > 1 ? allIds.slice(1) : []
                        app.syncIdListModel(swarmStackModel, stackIds)
                        app.syncIdListModel(swarmGridModel, allIds)
                    }
                    Component.onCompleted: syncModels()
                    Connections {
                        target: app
                        function onCurrentSwarmTilesChanged() { swarmContainer.syncModels() }
                    }
                    Loader {
                        anchors.fill: parent
                        active: app.currentSwarmMode === "main-stack"
                        sourceComponent: RowLayout {
                            anchors.fill: parent
                            spacing: 6
                            Loader {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                Layout.minimumWidth: 60
                                Layout.minimumHeight: 40
                                Layout.preferredWidth: Math.round(parent.width * 0.55)
                                readonly property var tileSession: app.currentSwarmTiles.length > 0 ? app.currentSwarmTiles[0] : ({})
                                readonly property int tileIndex: 0
                                readonly property int tileTotal: app.currentSwarmTiles.length
                                readonly property string rootId: app.currentRootSession.id || ""
                                sourceComponent: app.currentSwarmTiles.length > 0 ? swarmTileComponent : null
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                Layout.minimumWidth: 60
                                Layout.minimumHeight: 40
                                Layout.preferredWidth: Math.round(parent.width * 0.45)
                                spacing: 6
                                Repeater {
                                    model: swarmStackModel
                                    delegate: Loader {
                                        required property string tileId
                                        required property int index
                                        Layout.fillWidth: true
                                        Layout.fillHeight: true
                                        Layout.minimumWidth: 60
                                        Layout.minimumHeight: 40
                                        readonly property var tileSession: app.swarmSessionById(tileId, app.currentRootSession)
                                        readonly property int tileIndex: index + 1
                                        readonly property int tileTotal: app.currentSwarmTiles.length
                                        readonly property string rootId: app.currentRootSession.id || ""
                                        sourceComponent: (tileSession && tileSession.id) ? swarmTileComponent : null
                                    }
                                }
                            }
                        }
                    }
                    Loader {
                        anchors.fill: parent
                        active: app.currentSwarmMode !== "main-stack"
                        sourceComponent: GridLayout {
                            id: swarmGridLayout
                            anchors.fill: parent
                            rowSpacing: 6
                            columnSpacing: 6
                            readonly property int gridColumns: app.currentSwarmMode === "rows" ? 1 : (app.currentSwarmMode === "columns" ? Math.max(1, app.currentSwarmTiles.length) : (app.currentSwarmTiles.length <= 4 ? 2 : 3))
                            columns: gridColumns
                            Repeater {
                                model: swarmGridModel
                                delegate: Loader {
                                    required property string tileId
                                    required property int index
                                    readonly property int tileTotal: app.currentSwarmTiles.length
                                    readonly property bool threeGrid: app.currentSwarmMode === "grid" && tileTotal === 3
                                    Layout.fillWidth: true
                                    Layout.fillHeight: true
                                    Layout.minimumWidth: 60
                                    Layout.minimumHeight: 40
                                    Layout.rowSpan: (threeGrid && index === 0) ? 2 : 1
                                    Layout.row: app.currentSwarmMode === "rows" ? index : (app.currentSwarmMode === "columns" ? 0 : (threeGrid ? (index === 2 ? 1 : 0) : Math.floor(index / Math.max(1, swarmGridLayout.gridColumns))))
                                    Layout.column: app.currentSwarmMode === "rows" ? 0 : (app.currentSwarmMode === "columns" ? index : (threeGrid ? (index === 0 ? 0 : 1) : (index % Math.max(1, swarmGridLayout.gridColumns))))
                                    readonly property var tileSession: app.swarmSessionById(tileId, app.currentRootSession)
                                    readonly property int tileIndex: index
                                    readonly property string rootId: app.currentRootSession.id || ""
                                    sourceComponent: (tileSession && tileSession.id) ? swarmTileComponent : null
                                }
                            }
                        }
                    }
                }
            }
            Loader {
                anchors.fill: parent; anchors.margins: 10
                active: app.dashboardVisible
                sourceComponent: GridLayout {
                    columns: controller.dashboard.length <= 1 ? 1 : (controller.dashboard.length <= 4 ? 2 : (controller.dashboard.length <= 9 ? 3 : 4)); rowSpacing: 10; columnSpacing: 10
                    Repeater {
                        model: controller.dashboard
                        delegate: Rectangle {
                            required property var modelData
                            objectName: "dashboardTile-" + modelData.id
                            Layout.fillWidth: true; Layout.fillHeight: true; Layout.preferredWidth: 300; Layout.preferredHeight: 200
                            color: tileMouse.containsMouse ? app.cardHoverColor : app.cardColor
                            border.color: modelData.active ? app.brandColor : (tileMouse.containsMouse ? "#5b799e" : app.borderColor)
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
                                    color: app.brandColor
                                }
                                ToolButton {
                                    objectName: "dashboardClose-" + modelData.id
                                    text: "×"
                                    font.pixelSize: 14
                                    focusPolicy: Qt.NoFocus
                                    padding: 2
                                    implicitWidth: 24
                                    implicitHeight: 24
                                    palette.buttonText: hovered ? "#ff8b8b" : app.mutedColor
                                    ToolTip.visible: hovered
                                    ToolTip.text: modelData.parentID ? "Close panel" : "Close session"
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
                    color: app.mutedColor
                }
                Button {
                    objectName: "emptyNewSessionButton"
                    Layout.alignment: Qt.AlignHCenter
                    text: "+ New session"
                    onClicked: {
                        app.setDashboardVisible(false)
                        controller.command("session.new", {})
                    }
                }
            }
        }
    }
    footer: Label {
        height: controller.error ? 30 : 24
        leftPadding: 14; verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight
        text: controller.error || "Ctrl+Shift+T  New session     Ctrl+Shift+P  Panel +     Ctrl+J  Scratch     Ctrl+`  Quick     Ctrl+Shift+B  Sidebar     Ctrl+Shift+Q  Quit"
        color: controller.error ? (app.isLight ? "#b45309" : "#f5b861") : app.mutedColor; font.pixelSize: 11
        background: Rectangle { color: app.chromeColor }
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
                app.setDashboardVisible(false)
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
        id: swarmLayoutMenu
        objectName: "swarmLayoutMenu"
        MenuItem {
            objectName: "layoutMenuSolo"
            text: "Solo (1 session)"
            checkable: true
            checked: app.currentSwarmMode === "solo"
            onTriggered: app.setSwarmMode(app.currentRootSession.id, "solo")
        }
        MenuItem {
            objectName: "layoutMenuMainStack"
            text: "Main + Stack"
            checkable: true
            checked: app.currentSwarmMode === "main-stack"
            onTriggered: app.setSwarmMode(app.currentRootSession.id, "main-stack")
        }
        MenuItem {
            objectName: "layoutMenuGrid"
            text: "Grid"
            checkable: true
            checked: app.currentSwarmMode === "grid"
            onTriggered: app.setSwarmMode(app.currentRootSession.id, "grid")
        }
        MenuItem {
            objectName: "layoutMenuColumns"
            text: "Columns"
            checkable: true
            checked: app.currentSwarmMode === "columns"
            onTriggered: app.setSwarmMode(app.currentRootSession.id, "columns")
        }
        MenuItem {
            objectName: "layoutMenuRows"
            text: "Rows"
            checkable: true
            checked: app.currentSwarmMode === "rows"
            onTriggered: app.setSwarmMode(app.currentRootSession.id, "rows")
        }
        MenuSeparator {}
        MenuItem {
            objectName: "layoutMenuUnhideAll"
            text: "Show hidden panels"
            enabled: app.hasHiddenCompanions(app.currentRootSession, app.swarmHidden)
            onTriggered: app.unhideAllTiles(app.currentRootSession)
        }
    }
    Menu {
        id: sessionMenu
        objectName: "sessionMenu"
        property string sessionId: ""
        property string sessionName: ""
        property string parentId: ""
        property string rootId: ""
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
                app.setDashboardVisible(false)
                controller.command("session.companion.new", {name: "companion"}, sessionMenu.sessionId)
            }
        }
        MenuItem {
            objectName: "sessionMenuAddPanel"
            text: "Add swarm panel"
            onTriggered: {
                app.setDashboardVisible(false)
                const rId = sessionMenu.rootId || sessionMenu.sessionId
                if (app.swarmModeFor(rId, app.swarmModes) === "solo") app.setSwarmMode(rId, "main-stack")
                controller.command("session.companion.new", {name: "panel"}, rId)
            }
        }
        MenuItem {
            objectName: "sessionMenuPromote"
            text: "Promote to main panel"
            enabled: !!sessionMenu.parentId
            onTriggered: {
                app.setDashboardVisible(false)
                const rId = sessionMenu.rootId || sessionMenu.sessionId
                app.setTileHidden(sessionMenu.sessionId, false)
                app.promoteSwarmTile(rId, sessionMenu.sessionId)
                if (app.swarmModeFor(rId, app.swarmModes) === "solo") app.setSwarmMode(rId, "main-stack")
                controller.command("session.select", {}, sessionMenu.sessionId)
            }
        }
        Menu {
            title: "Swarm layout"
            MenuItem {
                text: "Solo (1 session)"
                onTriggered: app.setSwarmMode(sessionMenu.rootId || sessionMenu.sessionId, "solo")
            }
            MenuItem {
                text: "Main + Stack"
                onTriggered: {
                    app.setDashboardVisible(false)
                    app.setSwarmMode(sessionMenu.rootId || sessionMenu.sessionId, "main-stack")
                    controller.command("session.select", {}, sessionMenu.sessionId)
                }
            }
            MenuItem {
                text: "Grid"
                onTriggered: {
                    app.setDashboardVisible(false)
                    app.setSwarmMode(sessionMenu.rootId || sessionMenu.sessionId, "grid")
                    controller.command("session.select", {}, sessionMenu.sessionId)
                }
            }
            MenuItem {
                text: "Columns"
                onTriggered: {
                    app.setDashboardVisible(false)
                    app.setSwarmMode(sessionMenu.rootId || sessionMenu.sessionId, "columns")
                    controller.command("session.select", {}, sessionMenu.sessionId)
                }
            }
            MenuItem {
                text: "Rows"
                onTriggered: {
                    app.setDashboardVisible(false)
                    app.setSwarmMode(sessionMenu.rootId || sessionMenu.sessionId, "rows")
                    controller.command("session.select", {}, sessionMenu.sessionId)
                }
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
        id: aboutDialog
        objectName: "aboutDialog"
        anchors.centerIn: parent
        width: Math.min(440, app.width - 60)
        title: "About Shellstead"
        modal: true
        standardButtons: Dialog.Ok
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        onClosed: Qt.callLater(app.focusTerminal)
        contentItem: ColumnLayout {
            spacing: 12
            RowLayout {
                spacing: 12
                Image {
                    source: "qrc:/packaging/linux/local.shellstead.Shellstead.svg"
                    Layout.preferredWidth: 36
                    Layout.preferredHeight: 36
                    sourceSize.width: 36
                    sourceSize.height: 36
                    fillMode: Image.PreserveAspectFit
                }
                ColumnLayout {
                    spacing: 2
                    Layout.fillWidth: true
                    Label {
                        text: "Shellstead"
                        font.pixelSize: 18
                        font.bold: true
                        color: app.brandColor
                    }
                    Label {
                        objectName: "aboutVersionLabel"
                        text: "v" + (Qt.application.version || "0.5.0")
                        font.pixelSize: 12
                        color: app.mutedColor
                    }
                }
            }
            Label {
                text: "Native GPU terminal multiplexer with persistent sessions, workspaces, and agent orchestration."
                wrapMode: Text.Wrap
                color: app.isLight ? "#334155" : "#c5cfdd"
                Layout.fillWidth: true
            }
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: infoGrid.implicitHeight + 20
                color: app.isLight ? "#e8edf3" : "#151c27"
                border.color: app.borderColor
                radius: 4
                GridLayout {
                    id: infoGrid
                    anchors.fill: parent
                    anchors.margins: 10
                    columns: 2
                    columnSpacing: 14
                    rowSpacing: 6
                    Label { text: "Daemon"; color: app.mutedColor; font.pixelSize: 12 }
                    Label { text: controller.connected ? "Connected" : "Reconnecting…"; color: controller.connected ? app.brandColor : (app.isLight ? "#b45309" : "#f5b861"); font.pixelSize: 12; Layout.fillWidth: true }
                    Label { text: "Window"; color: app.mutedColor; font.pixelSize: 12 }
                    Label { text: controller.windowName || "shellstead"; color: app.textColor; font.pixelSize: 12; elide: Text.ElideRight; Layout.fillWidth: true }
                    Label { text: "Active"; color: app.mutedColor; font.pixelSize: 12 }
                    Label { text: app.workspaceSummary(); color: app.textColor; font.pixelSize: 12; wrapMode: Text.Wrap; Layout.fillWidth: true }
                    Label { text: "Platform"; color: app.mutedColor; font.pixelSize: 12 }
                    Label { text: Qt.platform.pluginName || Qt.platform.os; color: app.textColor; font.pixelSize: 12; Layout.fillWidth: true }
                    Label { text: "Renderer"; color: app.mutedColor; font.pixelSize: 12 }
                    Label { text: "Ghostty VT · Qt Quick QRhi"; color: app.textColor; font.pixelSize: 12; Layout.fillWidth: true }
                }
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
        color: app.bgColor; flags: Qt.Tool | Qt.WindowStaysOnTopHint
        visible: controller.quickVisible
        onVisibleChanged: if (visible) { requestActivate(); quickTerminal.forceActiveFocus() }
        onClosing: function(close) { close.accepted = false; controller.command("quick", {mode: "off"}) }
        TerminalSurface { id: quickTerminal; anchors.fill: parent; anchors.margins: 8; bridge: controller; paneId: controller.quickVisible ? controller.quickPane : "" }
        Shortcut { sequence: "Ctrl+`"; onActivated: controller.toggleQuick() }
    }
}
