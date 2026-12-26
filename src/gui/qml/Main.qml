import QtQml.Models
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import Shellstead 1.0

ApplicationWindow {
    id: app; objectName: "mainWindow"
    width: 1280; height: 820; minimumWidth: 760; minimumHeight: 460
    // --tray / --quick startup: the shellsteadStartHidden context property
    // keeps the main window in the tray while the visor drops on hotkey.
    property bool startHidden: typeof shellsteadStartHidden !== "undefined" && Boolean(shellsteadStartHidden)
    visible: startHidden ? false : true
    title: controller.windowName && controller.windowName !== "shellstead" ? "Shellstead — " + controller.windowName : "Shellstead"
    onClosing: function(close) {
        if (controller.quickPrefs && controller.quickPrefs.closeToTray
            && (controller.trayAvailable || controller.globalShortcutActive)) {
            app.persistGuiLayout(true)
            close.accepted = false
            app.visible = false
            return
        }
        app.persistGuiLayout(true)
        close.accepted = true
        controller.quit()
    }
    onWidthChanged: {
        if (!app.guiLayoutReady) return
        if (app.visibility === Window.Windowed && app.width >= app.minimumWidth) app.lastNormalWidth = Math.round(app.width)
        app.scheduleGuiLayoutSave()
    }
    onHeightChanged: {
        if (!app.guiLayoutReady) return
        if (app.visibility === Window.Windowed && app.height >= app.minimumHeight) app.lastNormalHeight = Math.round(app.height)
        app.scheduleGuiLayoutSave()
    }
    onXChanged: {
        if (!app.guiLayoutReady || !controller.supportsWindowPositioning) return
        if (app.visibility === Window.Windowed) { app.lastNormalX = Math.round(app.x); app.hasNormalPos = true }
        app.scheduleGuiLayoutSave()
    }
    onYChanged: {
        if (!app.guiLayoutReady || !controller.supportsWindowPositioning) return
        if (app.visibility === Window.Windowed) { app.lastNormalY = Math.round(app.y); app.hasNormalPos = true }
        app.scheduleGuiLayoutSave()
    }
    onVisibilityChanged: {
        if (!app.guiLayoutReady) return
        if (app.visibility === Window.Windowed) {
            if (app.width >= app.minimumWidth) app.lastNormalWidth = Math.round(app.width)
            if (app.height >= app.minimumHeight) app.lastNormalHeight = Math.round(app.height)
            if (controller.supportsWindowPositioning) {
                app.lastNormalX = Math.round(app.x)
                app.lastNormalY = Math.round(app.y)
                app.hasNormalPos = true
            }
        }
        app.scheduleGuiLayoutSave()
    }
    Component.onCompleted: app.restoreGuiLayout()
    Component.onDestruction: app.persistGuiLayout(true)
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
    readonly property string quickHotkey: (controller.quickPrefs && typeof controller.quickPrefs.hotkey === "string" && controller.quickPrefs.hotkey.length > 0) ? controller.quickPrefs.hotkey : "Ctrl+`"
    property bool sidebarVisible: true
    onSidebarVisibleChanged: app.scheduleGuiLayoutSave()
    property bool dashboardVisible: false
    property bool prevAppliedServerDashboard: false
    property int pendingDashboardCommands: 0
    property bool awaitingDashboardSnapshot: false
    property var lastServerGeom: ({})
    property var swarmModes: ({})
    property var swarmLeads: ({})
    property var swarmHidden: ({})
    property int sidebarPreferredWidth: 246
    onSidebarPreferredWidthChanged: app.scheduleGuiLayoutSave()
    property string lastMultiPanelSwarmMode: "main-stack"
    onLastMultiPanelSwarmModeChanged: app.scheduleGuiLayoutSave()
    property string titleMode: "smart"
    onTitleModeChanged: app.scheduleGuiLayoutSave()
    property var savedGuiLayout: ({})
    property bool guiLayoutReady: false
    property bool swarmsHydrated: false
    property bool persistedOnExit: false
    property int lastNormalWidth: 1280
    property int lastNormalHeight: 820
    property int lastNormalX: 0
    property int lastNormalY: 0
    property bool hasNormalPos: false
    property var swarmLayouts: ({})
    property var overlayRects: ({})
    property int overlayRectVersion: 0
    Timer {
        id: guiLayoutSaveTimer
        interval: 250
        repeat: false
        onTriggered: app.persistGuiLayout()
    }
    function scheduleGuiLayoutSave() {
        if (app.guiLayoutReady) guiLayoutSaveTimer.restart()
    }
    function restoreGuiLayout() {
        app.lastNormalWidth = Math.round(app.width)
        app.lastNormalHeight = Math.round(app.height)
        const saved = controller.loadGuiLayout() || ({})
        app.savedGuiLayout = saved
        if (saved.lastMultiPanelSwarmMode) app.lastMultiPanelSwarmMode = saved.lastMultiPanelSwarmMode
        if (saved.titleMode === "smart" || saved.titleMode === "name-only") app.titleMode = saved.titleMode
        if (saved.sidebarVisible !== undefined) app.sidebarVisible = !!saved.sidebarVisible
        if (saved.sidebarPreferredWidth !== undefined) app.sidebarPreferredWidth = Math.round(saved.sidebarPreferredWidth)
        if (saved.window) {
            const win = saved.window
            const desktopW = (app.screen && app.screen.desktopAvailableWidth > 0) ? app.screen.desktopAvailableWidth : 0
            const desktopH = (app.screen && app.screen.desktopAvailableHeight > 0) ? app.screen.desktopAvailableHeight : 0
            const maxW = desktopW > 0 ? Math.max(app.minimumWidth, desktopW) : 16384
            const maxH = desktopH > 0 ? Math.max(app.minimumHeight, desktopH) : 16384
            if (win.width !== undefined) {
                const w = Math.max(app.minimumWidth, Math.min(maxW, Math.round(win.width)))
                app.lastNormalWidth = w
                app.width = w
            }
            if (win.height !== undefined) {
                const h = Math.max(app.minimumHeight, Math.min(maxH, Math.round(win.height)))
                app.lastNormalHeight = h
                app.height = h
            }
            if (controller.supportsWindowPositioning && win.x !== undefined && win.y !== undefined) {
                const wx = Math.round(win.x)
                const wy = Math.round(win.y)
                const screens = Qt.application.screens || []
                let onScreen = !screens.length
                for (let si = 0; si < screens.length; ++si) {
                    const sc = screens[si]
                    const sx = sc.virtualX !== undefined ? sc.virtualX : 0
                    const sy = sc.virtualY !== undefined ? sc.virtualY : 0
                    const sw = sc.width || 0
                    const sh = sc.height || 0
                    if (wx + 40 > sx && wx < sx + sw - 40 && wy + 40 > sy && wy < sy + sh - 40) {
                        onScreen = true
                        break
                    }
                }
                if (onScreen) {
                    app.lastNormalX = wx
                    app.lastNormalY = wy
                    app.hasNormalPos = true
                    app.x = wx
                    app.y = wy
                }
            }
            if (win.fullscreen === true) app.visibility = Window.FullScreen
            else if (win.maximized === true) app.visibility = Window.Maximized
        }
        app.guiLayoutReady = true
        if (controller.workspaces && controller.workspaces.length > 0) app.hydrateSwarmsFromSaved()
    }
    function hydrateSwarmsFromSaved() {
        if (!app.guiLayoutReady || app.swarmsHydrated) return
        const spaces = controller.workspaces || []
        if (!spaces.length) return
        const entries = (app.savedGuiLayout && app.savedGuiLayout.swarms) ? app.savedGuiLayout.swarms : []
        if (!entries.length) {
            app.swarmsHydrated = true
            return
        }
        const roots = []
        for (let wi = 0; wi < spaces.length; ++wi) {
            const ws = spaces[wi]
            const sessions = ws.sessions || []
            for (let ri = 0; ri < sessions.length; ++ri) {
                const r = sessions[ri]
                if (r && r.id) {
                    roots.push({
                        wsIndex: wi,
                        wsName: ws.name || "",
                        rootIndex: ri,
                        root: r,
                        claimed: false
                    })
                }
            }
        }
        if (!roots.length) return
        const nextModes = Object.assign({}, app.swarmModes)
        const nextLayouts = Object.assign({}, app.swarmLayouts)
        const nextLeads = Object.assign({}, app.swarmLeads)
        const nextHidden = Object.assign({}, app.swarmHidden)
        for (let ei = 0; ei < entries.length; ++ei) {
            const entry = entries[ei]
            if (!entry) continue
            let match = null
            if (entry.rootId) {
                for (let i = 0; i < roots.length; ++i) {
                    if (!roots[i].claimed && roots[i].root.id === entry.rootId) { match = roots[i]; break }
                }
            }
            if (!match && entry.rootName) {
                let bestScore = -1
                for (let i = 0; i < roots.length; ++i) {
                    if (roots[i].claimed) continue
                    if (roots[i].root.name !== entry.rootName) continue
                    if (entry.workspaceName && roots[i].wsName !== entry.workspaceName) continue
                    let score = 1
                    if (entry.workspaceIndex !== undefined && roots[i].wsIndex === entry.workspaceIndex) score += 2
                    if (entry.rootIndex !== undefined && roots[i].rootIndex === entry.rootIndex) score += 1
                    if (score > bestScore) { bestScore = score; match = roots[i] }
                }
            }
            if (!match && entry.workspaceIndex !== undefined && entry.rootIndex !== undefined) {
                for (let i = 0; i < roots.length; ++i) {
                    if (!roots[i].claimed && roots[i].wsIndex === entry.workspaceIndex && roots[i].rootIndex === entry.rootIndex) {
                        match = roots[i]
                        break
                    }
                }
            }
            if (!match) continue
            match.claimed = true
            const targetRoot = match.root
            if (entry.mode && entry.mode !== "solo") nextModes[targetRoot.id] = entry.mode
            if (entry.layout) {
                const rawLayout = entry.layout
                nextLayouts[targetRoot.id] = {
                    mainRatio: rawLayout.mainRatio !== undefined ? rawLayout.mainRatio : 0.55,
                    stackWeights: (rawLayout.stackWeights || []).slice(),
                    colWeights: (rawLayout.colWeights || []).slice(),
                    rowWeights: (rawLayout.rowWeights || []).slice(),
                    gridAxis: rawLayout.gridAxis || "auto",
                    rowColWeights: app.cloneMatrix(rawLayout.rowColWeights),
                    colRowWeights: app.cloneMatrix(rawLayout.colRowWeights)
                }
            }
            const companions = targetRoot.companions || []
            const allTiles = [targetRoot].concat(companions)
            if (entry.leadId || entry.leadName) {
                let leadTile = null
                if (entry.leadId) {
                    for (let j = 0; j < allTiles.length; ++j) {
                        if (allTiles[j].id === entry.leadId) { leadTile = allTiles[j]; break }
                    }
                }
                if (!leadTile && entry.leadName) {
                    for (let j = 0; j < allTiles.length; ++j) {
                        if (allTiles[j].name === entry.leadName) { leadTile = allTiles[j]; break }
                    }
                }
                if (leadTile && leadTile.id !== targetRoot.id) nextLeads[targetRoot.id] = leadTile.id
            }
            const hiddenIds = entry.hiddenIds || []
            const hiddenNames = entry.hiddenNames || []
            let matchedById = false
            for (let j = 0; j < companions.length; ++j) {
                if (hiddenIds.indexOf(companions[j].id) >= 0) {
                    nextHidden[companions[j].id] = true
                    matchedById = true
                }
            }
            if (!matchedById && hiddenNames.length) {
                const remainingNames = hiddenNames.slice()
                for (let j = 0; j < companions.length; ++j) {
                    const idx = remainingNames.indexOf(companions[j].name || "")
                    if (idx >= 0) {
                        nextHidden[companions[j].id] = true
                        remainingNames.splice(idx, 1)
                    }
                }
            }
        }
        app.swarmModes = nextModes
        app.swarmLayouts = nextLayouts
        app.swarmLeads = nextLeads
        app.swarmHidden = nextHidden
        app.swarmsHydrated = true
    }
    function buildGuiLayoutSnapshot() {
        const isFullscreen = app.visibility === Window.FullScreen
        const isMaximized = app.visibility === Window.Maximized
        const winWidth = (!isFullscreen && !isMaximized && app.width >= app.minimumWidth) ? Math.round(app.width) : app.lastNormalWidth
        const winHeight = (!isFullscreen && !isMaximized && app.height >= app.minimumHeight) ? Math.round(app.height) : app.lastNormalHeight
        const winObj = {
            width: winWidth,
            height: winHeight,
            maximized: isMaximized,
            fullscreen: isFullscreen
        }
        if (controller.supportsWindowPositioning) {
            if (!isFullscreen && !isMaximized) {
                winObj.x = Math.round(app.x)
                winObj.y = Math.round(app.y)
            } else if (app.hasNormalPos) {
                winObj.x = app.lastNormalX
                winObj.y = app.lastNormalY
            }
        }
        let swarms = []
        if (!app.swarmsHydrated) {
            swarms = (app.savedGuiLayout && app.savedGuiLayout.swarms) ? app.savedGuiLayout.swarms : []
        } else {
            const spaces = controller.workspaces || []
            for (let wi = 0; wi < spaces.length; ++wi) {
                const ws = spaces[wi]
                const sessions = ws.sessions || []
                for (let ri = 0; ri < sessions.length; ++ri) {
                    const root = sessions[ri]
                    if (!root || !root.id) continue
                    const mode = app.swarmModeFor(root.id, app.swarmModes)
                    const layout = app.swarmLayouts[root.id]
                    const leadId = app.swarmLeads[root.id] || ""
                    const companions = root.companions || []
                    let leadName = ""
                    if (leadId) {
                        if (root.id === leadId) leadName = root.name || ""
                        else {
                            for (let ci = 0; ci < companions.length; ++ci) {
                                if (companions[ci].id === leadId) { leadName = companions[ci].name || ""; break }
                            }
                        }
                    }
                    const hiddenIds = []
                    const hiddenNames = []
                    for (let ci = 0; ci < companions.length; ++ci) {
                        if (app.swarmHidden[companions[ci].id]) {
                            hiddenIds.push(companions[ci].id)
                            if (companions[ci].name) hiddenNames.push(companions[ci].name)
                        }
                    }
                    const hasCustom = !!(layout && !app.isSwarmLayoutDefault(layout))
                    if (mode === "solo" && !hasCustom && !leadId && !hiddenIds.length) continue
                    const entry = {
                        rootId: root.id,
                        workspaceName: ws.name || "",
                        rootName: root.name || "",
                        workspaceIndex: wi,
                        rootIndex: ri,
                        mode: mode
                    }
                    if (leadId) {
                        entry.leadId = leadId
                        if (leadName) entry.leadName = leadName
                    }
                    if (hiddenIds.length) {
                        entry.hiddenIds = hiddenIds
                        if (hiddenNames.length) entry.hiddenNames = hiddenNames
                    }
                    if (hasCustom) entry.layout = app.cloneSwarmLayout(root.id)
                    swarms.push(entry)
                }
            }
        }
        return {
            version: 1,
            window: winObj,
            sidebarVisible: !!app.sidebarVisible,
            sidebarPreferredWidth: Math.round(app.sidebarPreferredWidth),
            lastMultiPanelSwarmMode: app.lastMultiPanelSwarmMode || "main-stack",
            titleMode: app.titleMode === "name-only" ? "name-only" : "smart",
            swarms: swarms
        }
    }
    function persistGuiLayout(isExit) {
        if (!app.guiLayoutReady) return
        if (isExit === true) {
            if (app.persistedOnExit) return
            app.persistedOnExit = true
        }
        guiLayoutSaveTimer.stop()
        controller.saveGuiLayout(app.buildGuiLayoutSnapshot())
    }
    function pruneStaleUiMaps() {
        const spaces = controller.workspaces || []
        const liveRoots = {}
        const liveSessions = {}
        const liveOverlays = {}
        for (let wi = 0; wi < spaces.length; ++wi) {
            const sessions = spaces[wi].sessions || []
            for (let ri = 0; ri < sessions.length; ++ri) {
                const r = sessions[ri]
                if (!r || !r.id) continue
                liveRoots[r.id] = true
                liveSessions[r.id] = true
                const ros = r.overlays || []
                for (let oi = 0; oi < ros.length; ++oi) {
                    const ov = ros[oi]
                    if (ov) liveOverlays[r.id + ":" + String(ov.id || ov.pane || "session")] = true
                }
                const comps = r.companions || []
                for (let ci = 0; ci < comps.length; ++ci) {
                    const c = comps[ci]
                    if (!c || !c.id) continue
                    liveSessions[c.id] = true
                    const cos = c.overlays || []
                    for (let oi = 0; oi < cos.length; ++oi) {
                        const ov = cos[oi]
                        if (ov) liveOverlays[c.id + ":" + String(ov.id || ov.pane || "session")] = true
                    }
                }
            }
        }
        const pruneMap = (map, allowed) => {
            let changed = false
            const next = {}
            const keys = Object.keys(map || {})
            for (let i = 0; i < keys.length; ++i) {
                if (allowed[keys[i]]) next[keys[i]] = map[keys[i]]
                else changed = true
            }
            return changed ? next : null
        }
        const nextModes = pruneMap(app.swarmModes, liveRoots)
        if (nextModes) app.swarmModes = nextModes
        const nextLayouts = pruneMap(app.swarmLayouts, liveRoots)
        if (nextLayouts) app.swarmLayouts = nextLayouts
        const nextLeads = pruneMap(app.swarmLeads, liveRoots)
        if (nextLeads) app.swarmLeads = nextLeads
        const nextHidden = pruneMap(app.swarmHidden, liveSessions)
        if (nextHidden) app.swarmHidden = nextHidden
        const nextOverlayRects = pruneMap(app.overlayRects, liveOverlays)
        if (nextOverlayRects) {
            app.overlayRects = nextOverlayRects
            app.overlayRectVersion += 1
        }
    }
    readonly property var currentRootSession: app.rootSessionFor(controller.selectedSession, controller.workspaces)
    readonly property string currentSwarmMode: app.swarmModeFor(currentRootSession.id || "", app.swarmModes)
    readonly property var currentSwarmTiles: app.swarmTilesFor(currentRootSession, app.swarmLeads, app.swarmHidden)
    readonly property bool swarmActive: !app.dashboardVisible && app.currentSwarmMode !== "solo" && app.currentSwarmTiles.length > 1
    function getOverlayRect(key) {
        const rev = app.overlayRectVersion
        return (rev >= 0 && key) ? app.overlayRects[key] : null
    }
    function setOverlayRect(key, rect) {
        if (!key) return
        const next = Object.assign({}, app.overlayRects)
        if (rect && rect.w > 0 && rect.h > 0) next[key] = rect
        else delete next[key]
        app.overlayRects = next
        app.overlayRectVersion += 1
    }
    function defaultSwarmLayout() {
        return {
            mainRatio: 0.55,
            stackWeights: [],
            colWeights: [],
            rowWeights: [],
            gridAxis: "auto",
            rowColWeights: [],
            colRowWeights: []
        }
    }
    function swarmLayoutFor(rootId, map) {
        const entry = (rootId && map && map[rootId]) ? map[rootId] : null
        return entry || app.defaultSwarmLayout()
    }
    function cloneMatrix(rows) {
        if (!rows || !rows.length) return []
        const out = []
        for (let i = 0; i < rows.length; ++i) out.push((rows[i] || []).slice())
        return out
    }
    function isSwarmLayoutDefault(entry) {
        if (!entry) return true
        const ratio = entry.mainRatio !== undefined ? entry.mainRatio : 0.55
        return Math.abs(ratio - 0.55) < 0.001 &&
               !(entry.stackWeights && entry.stackWeights.length) &&
               !(entry.colWeights && entry.colWeights.length) &&
               !(entry.rowWeights && entry.rowWeights.length) &&
               !(entry.rowColWeights && entry.rowColWeights.length) &&
               !(entry.colRowWeights && entry.colRowWeights.length)
    }
    function hasCustomSwarmLayout(rootId, map) {
        return !!(rootId && map && map[rootId] && !app.isSwarmLayoutDefault(map[rootId]))
    }
    function cloneSwarmLayout(rootId) {
        const cur = app.swarmLayoutFor(rootId, app.swarmLayouts)
        return {
            mainRatio: cur.mainRatio !== undefined ? cur.mainRatio : 0.55,
            stackWeights: (cur.stackWeights || []).slice(),
            colWeights: (cur.colWeights || []).slice(),
            rowWeights: (cur.rowWeights || []).slice(),
            gridAxis: cur.gridAxis || "auto",
            rowColWeights: app.cloneMatrix(cur.rowColWeights),
            colRowWeights: app.cloneMatrix(cur.colRowWeights)
        }
    }
    function normalizedTrackWeights(raw, count) {
        const n = Math.max(1, count)
        const out = []
        let sum = 0
        for (let i = 0; i < n; ++i) {
            const w = (raw && i < raw.length && Number(raw[i]) > 0) ? Number(raw[i]) : (1.0 / n)
            out.push(w)
            sum += w
        }
        if (sum <= 0) {
            for (let j = 0; j < n; ++j) out[j] = 1.0 / n
            return out
        }
        for (let k = 0; k < n; ++k) out[k] = out[k] / sum
        return out
    }
    function trackMetrics(rawWeights, count, totalPx, gapPx) {
        const n = Math.max(1, count)
        const weights = app.normalizedTrackWeights(rawWeights, n)
        const gap = Math.max(0, gapPx)
        const avail = Math.max(0, totalPx - Math.max(0, n - 1) * gap)
        const positions = []
        const sizes = []
        let cursor = 0
        let used = 0
        for (let i = 0; i < n; ++i) {
            const sz = (i === n - 1) ? Math.max(0, avail - used) : Math.max(0, Math.round(avail * weights[i]))
            positions.push(cursor)
            sizes.push(sz)
            cursor += sz + gap
            used += sz
        }
        return { positions: positions, sizes: sizes, weights: weights, avail: avail }
    }
    function adjustedTrackWeights(startWeights, index, totalCount, deltaPx, availPx, minPx) {
        const base = app.normalizedTrackWeights(startWeights, totalCount)
        if (index < 0 || index + 1 >= totalCount) return base
        const avail = Math.max(1, availPx)
        const pairTotal = base[index] + base[index + 1]
        const minW = Math.min(pairTotal * 0.45, Math.max(10, minPx) / avail)
        const nextFirst = Math.max(minW, Math.min(pairTotal - minW, base[index] + deltaPx / avail))
        base[index] = nextFirst
        base[index + 1] = pairTotal - nextFirst
        return base
    }
    function isUniformTrack(weights) {
        if (!weights || weights.length <= 1) return true
        const eq = 1.0 / weights.length
        for (let i = 0; i < weights.length; ++i) {
            if (Math.abs(weights[i] - eq) > 0.002) return false
        }
        return true
    }
    function tracksNearlyEqual(matrix) {
        if (!matrix || matrix.length <= 1) return true
        const first = matrix[0] || []
        for (let i = 1; i < matrix.length; ++i) {
            const cur = matrix[i] || []
            if (cur.length !== first.length) return false
            for (let j = 0; j < first.length; ++j) {
                if (Math.abs(cur[j] - first[j]) > 0.002) return false
            }
        }
        return true
    }
    function allTracksUniform(matrix) {
        if (!matrix || !matrix.length) return true
        for (let i = 0; i < matrix.length; ++i) {
            if (!app.isUniformTrack(matrix[i])) return false
        }
        return true
    }
    function saveSwarmLayout(rootId, updated) {
        if (!rootId) return
        const next = Object.assign({}, app.swarmLayouts)
        next[rootId] = updated
        app.swarmLayouts = next
        app.scheduleGuiLayoutSave()
    }
    function commitSwarmLayout(rootId, updated) {
        if (!rootId) return
        if (updated.gridAxis === "rows") {
            if (app.tracksNearlyEqual(updated.rowColWeights)) {
                const shared = (updated.rowColWeights && updated.rowColWeights.length) ? updated.rowColWeights[0].slice() : []
                updated.colWeights = app.isUniformTrack(shared) ? [] : shared
                updated.rowColWeights = []
                updated.colRowWeights = []
                updated.gridAxis = "auto"
            } else if (app.allTracksUniform(updated.rowColWeights)) {
                updated.colWeights = []
                updated.rowColWeights = []
                updated.colRowWeights = []
                updated.gridAxis = "auto"
            }
        } else if (updated.gridAxis === "cols" && app.tracksNearlyEqual(updated.colRowWeights)) {
            const shared = (updated.colRowWeights && updated.colRowWeights.length) ? updated.colRowWeights[0].slice() : []
            updated.rowWeights = app.isUniformTrack(shared) ? [] : shared
            updated.colRowWeights = []
            updated.rowColWeights = []
            updated.gridAxis = "auto"
        }
        if (app.isSwarmLayoutDefault(updated)) app.resetSwarmLayout(rootId)
        else app.saveSwarmLayout(rootId, updated)
    }
    function setSwarmMainRatio(rootId, ratio) {
        if (!rootId) return
        const updated = app.cloneSwarmLayout(rootId)
        updated.mainRatio = Math.max(0.15, Math.min(0.85, ratio))
        app.commitSwarmLayout(rootId, updated)
    }
    function resizeSwarmTrackPair(rootId, axisKey, index, totalCount, startWeights, deltaPx, availPx, minPx) {
        if (!rootId || index < 0 || index + 1 >= totalCount) return
        const updated = app.cloneSwarmLayout(rootId)
        const next = app.adjustedTrackWeights(startWeights, index, totalCount, deltaPx, availPx, minPx)
        updated[axisKey] = app.isUniformTrack(next) ? [] : next
        app.commitSwarmLayout(rootId, updated)
    }
    function resizeSwarmGridTrack(rootId, kind, trackIndex, index, totalCount, seedAllWeights, startWeights, deltaPx, availPx, minPx) {
        if (!rootId || trackIndex < 0 || index < 0 || index + 1 >= totalCount) return
        const isRowCol = (kind === "rowCol")
        const matrix = app.cloneMatrix(seedAllWeights)
        while (matrix.length <= trackIndex) matrix.push(app.normalizedTrackWeights([], totalCount))
        matrix[trackIndex] = app.adjustedTrackWeights(startWeights, index, totalCount, deltaPx, availPx, minPx)
        const updated = app.cloneSwarmLayout(rootId)
        updated.gridAxis = isRowCol ? "rows" : "cols"
        updated[isRowCol ? "rowColWeights" : "colRowWeights"] = matrix
        updated[isRowCol ? "colRowWeights" : "rowColWeights"] = []
        app.commitSwarmLayout(rootId, updated)
    }
    function resizeSwarmCross(rootId, colIndex, rowIndex, colCount, rowCount, startColWeights, startRowWeights, deltaX, deltaY, colAvailPx, rowAvailPx) {
        if (!rootId) return
        const nextCols = app.adjustedTrackWeights(startColWeights, colIndex, colCount, deltaX, colAvailPx, 60)
        const nextRows = app.adjustedTrackWeights(startRowWeights, rowIndex, rowCount, deltaY, rowAvailPx, 40)
        const updated = app.cloneSwarmLayout(rootId)
        updated.gridAxis = "auto"
        updated.colWeights = app.isUniformTrack(nextCols) ? [] : nextCols
        updated.rowWeights = app.isUniformTrack(nextRows) ? [] : nextRows
        updated.rowColWeights = []
        updated.colRowWeights = []
        app.commitSwarmLayout(rootId, updated)
    }
    function resetSwarmGridTrack(rootId, kind, trackIndex, count) {
        if (!rootId || !app.swarmLayouts[rootId]) return
        const updated = app.cloneSwarmLayout(rootId)
        if (kind === "cross") {
            updated.colWeights = []
            updated.rowWeights = []
            updated.rowColWeights = []
            updated.colRowWeights = []
            updated.gridAxis = "auto"
            app.commitSwarmLayout(rootId, updated)
            return
        }
        const isRowCol = (kind === "rowCol")
        const matrixKey = isRowCol ? "rowColWeights" : "colRowWeights"
        const sharedKey = isRowCol ? "colWeights" : "rowWeights"
        const expectedAxis = isRowCol ? "rows" : "cols"
        if (updated.gridAxis === expectedAxis && updated[matrixKey] && trackIndex >= 0 && trackIndex < updated[matrixKey].length) {
            updated[matrixKey][trackIndex] = app.normalizedTrackWeights([], Math.max(1, count))
            app.commitSwarmLayout(rootId, updated)
            return
        }
        updated[sharedKey] = []
        app.commitSwarmLayout(rootId, updated)
    }
    function resetSwarmAxis(rootId, axisKey) {
        if (!rootId || !app.swarmLayouts[rootId]) return
        const updated = app.cloneSwarmLayout(rootId)
        if (axisKey === "mainRatio") updated.mainRatio = 0.55
        else updated[axisKey] = []
        app.commitSwarmLayout(rootId, updated)
    }
    function resetSwarmLayout(rootId) {
        if (!rootId || !app.swarmLayouts[rootId]) return
        const next = Object.assign({}, app.swarmLayouts)
        delete next[rootId]
        app.swarmLayouts = next
        app.scheduleGuiLayoutSave()
    }
    function finishSwarmGridPlan(tiles, handles) {
        const handleMap = ({})
        const handleIds = []
        for (let i = 0; i < handles.length; ++i) {
            handleMap[handles[i].id] = handles[i]
            handleIds.push(handles[i].id)
        }
        return { tiles: tiles, handles: handles, handleMap: handleMap, handleIds: handleIds }
    }
    function makeLinearPlan(horizontalCols, n, totalW, totalH, gap, layout) {
        const tiles = []
        const handles = []
        const raw = horizontalCols ? layout.colWeights : layout.rowWeights
        const m = app.trackMetrics(raw, n, horizontalCols ? totalW : totalH, gap)
        for (let i = 0; i < n; ++i) {
            tiles.push(horizontalCols
                ? { x: m.positions[i], y: 0, w: m.sizes[i], h: totalH }
                : { x: 0, y: m.positions[i], w: totalW, h: m.sizes[i] })
        }
        for (let h = 0; h < n - 1; ++h) {
            const cut = m.positions[h] + m.sizes[h]
            handles.push({
                id: (horizontalCols ? "swarmColHandle-" : "swarmRowHandle-") + h,
                kind: horizontalCols ? "col" : "row",
                horizontal: horizontalCols,
                trackIndex: -1,
                index: h,
                totalCount: n,
                x: horizontalCols ? cut : 0,
                y: horizontalCols ? 0 : cut,
                w: horizontalCols ? gap : totalW,
                h: horizontalCols ? totalH : gap,
                avail: m.avail,
                minPx: horizontalCols ? 60 : 40,
                weights: m.weights,
                seedAllWeights: []
            })
        }
        return app.finishSwarmGridPlan(tiles, handles)
    }
    function makeThreeGridPlan(totalW, totalH, gap, layout) {
        const colM = app.trackMetrics(layout.colWeights, 2, totalW, gap)
        const rowM = app.trackMetrics(layout.rowWeights, 2, totalH, gap)
        const tiles = [
            { x: colM.positions[0], y: 0, w: colM.sizes[0], h: totalH },
            { x: colM.positions[1], y: rowM.positions[0], w: colM.sizes[1], h: rowM.sizes[0] },
            { x: colM.positions[1], y: rowM.positions[1], w: colM.sizes[1], h: rowM.sizes[1] }
        ]
        const handles = [
            {
                id: "swarmColHandle-0", kind: "col", horizontal: true, trackIndex: -1,
                index: 0, totalCount: 2, x: colM.positions[0] + colM.sizes[0], y: 0,
                w: gap, h: totalH, avail: colM.avail, minPx: 60, weights: colM.weights, seedAllWeights: []
            },
            {
                id: "swarmRowHandle-0", kind: "row", horizontal: false, trackIndex: -1,
                index: 0, totalCount: 2, x: colM.positions[1], y: rowM.positions[0] + rowM.sizes[0],
                w: colM.sizes[1], h: gap, avail: rowM.avail, minPx: 40, weights: rowM.weights, seedAllWeights: []
            }
        ]
        return app.finishSwarmGridPlan(tiles, handles)
    }
    function buildFullGridPlan(n, totalW, totalH, gap, layout) {
        const numCols = n <= 4 ? 2 : (n <= 9 ? 3 : Math.ceil(Math.sqrt(n)))
        const numRows = Math.ceil(n / numCols)
        const complete = (n === numCols * numRows)
        const rawAxis = layout.gridAxis || "auto"
        const axis = !complete ? "rows" : ((rawAxis === "rows" || rawAxis === "cols") ? rawAxis : "auto")
        const tiles = new Array(n)
        const handles = []

        if (axis === "auto") {
            const colM = app.trackMetrics(layout.colWeights, numCols, totalW, gap)
            const rowM = app.trackMetrics(layout.rowWeights, numRows, totalH, gap)
            const seedRows = []
            const seedCols = []
            for (let sr = 0; sr < numRows; ++sr) seedRows.push(colM.weights.slice())
            for (let sc = 0; sc < numCols; ++sc) seedCols.push(rowM.weights.slice())
            for (let r = 0; r < numRows; ++r) {
                for (let c = 0; c < numCols; ++c) {
                    tiles[r * numCols + c] = { x: colM.positions[c], y: rowM.positions[r], w: colM.sizes[c], h: rowM.sizes[r] }
                }
                for (let c2 = 0; c2 < numCols - 1; ++c2) {
                    handles.push({
                        id: "swarmGridColHandle-" + r + "-" + c2, kind: "rowCol", horizontal: true, trackIndex: r,
                        index: c2, totalCount: numCols, x: colM.positions[c2] + colM.sizes[c2], y: rowM.positions[r],
                        w: gap, h: rowM.sizes[r], avail: colM.avail, minPx: 60, weights: colM.weights, seedAllWeights: seedRows
                    })
                }
            }
            for (let colIdx = 0; colIdx < numCols; ++colIdx) {
                for (let rowIdx = 0; rowIdx < numRows - 1; ++rowIdx) {
                    handles.push({
                        id: "swarmGridRowHandle-" + colIdx + "-" + rowIdx, kind: "colRow", horizontal: false, trackIndex: colIdx,
                        index: rowIdx, totalCount: numRows, x: colM.positions[colIdx], y: rowM.positions[rowIdx] + rowM.sizes[rowIdx],
                        w: colM.sizes[colIdx], h: gap, avail: rowM.avail, minPx: 40, weights: rowM.weights, seedAllWeights: seedCols
                    })
                }
            }
            for (let cr = 0; cr < numRows - 1; ++cr) {
                for (let cc = 0; cc < numCols - 1; ++cc) {
                    handles.push({
                        id: "swarmGridCrossHandle-" + cc + "-" + cr, kind: "cross", horizontal: false,
                        colIndex: cc, rowIndex: cr, colCount: numCols, rowCount: numRows,
                        x: colM.positions[cc] + colM.sizes[cc] - 2, y: rowM.positions[cr] + rowM.sizes[cr] - 2,
                        w: gap + 4, h: gap + 4, colAvail: colM.avail, rowAvail: rowM.avail,
                        colWeights: colM.weights, rowWeights: rowM.weights
                    })
                }
            }
            return app.finishSwarmGridPlan(tiles, handles)
        }

        if (axis === "rows") {
            const rowM = app.trackMetrics(layout.rowWeights, numRows, totalH, gap)
            const rowCounts = []
            const rowMatrices = []
            let cursor = 0
            for (let r = 0; r < numRows; ++r) {
                const cnt = Math.min(numCols, n - cursor)
                rowCounts.push(cnt)
                const rawRowW = (layout.rowColWeights && r < layout.rowColWeights.length && layout.rowColWeights[r].length === cnt)
                    ? layout.rowColWeights[r]
                    : (cnt === numCols ? layout.colWeights : [])
                rowMatrices.push(app.trackMetrics(rawRowW, cnt, totalW, gap))
                cursor += cnt
            }
            const seedAllRows = rowMatrices.map(function(m) { return m.weights.slice() })
            let tileIdx = 0
            for (let r2 = 0; r2 < numRows; ++r2) {
                const rcM = rowMatrices[r2]
                const cnt2 = rowCounts[r2]
                for (let c = 0; c < cnt2; ++c) {
                    tiles[tileIdx++] = { x: rcM.positions[c], y: rowM.positions[r2], w: rcM.sizes[c], h: rowM.sizes[r2] }
                }
                for (let c2 = 0; c2 < cnt2 - 1; ++c2) {
                    handles.push({
                        id: "swarmGridColHandle-" + r2 + "-" + c2, kind: "rowCol", horizontal: true, trackIndex: r2,
                        index: c2, totalCount: cnt2, x: rcM.positions[c2] + rcM.sizes[c2], y: rowM.positions[r2],
                        w: gap, h: rowM.sizes[r2], avail: rcM.avail, minPx: 60, weights: rcM.weights, seedAllWeights: seedAllRows
                    })
                }
            }
            for (let rh = 0; rh < numRows - 1; ++rh) {
                handles.push({
                    id: "swarmRowHandle-" + rh, kind: "row", horizontal: false, trackIndex: -1,
                    index: rh, totalCount: numRows, x: 0, y: rowM.positions[rh] + rowM.sizes[rh],
                    w: totalW, h: gap, avail: rowM.avail, minPx: 40, weights: rowM.weights, seedAllWeights: []
                })
            }
            return app.finishSwarmGridPlan(tiles, handles)
        }

        const colM = app.trackMetrics(layout.colWeights, numCols, totalW, gap)
        const colMatrices = []
        for (let c = 0; c < numCols; ++c) {
            const rawColH = (layout.colRowWeights && c < layout.colRowWeights.length && layout.colRowWeights[c].length === numRows)
                ? layout.colRowWeights[c]
                : layout.rowWeights
            colMatrices.push(app.trackMetrics(rawColH, numRows, totalH, gap))
        }
        const seedAllCols = colMatrices.map(function(m) { return m.weights.slice() })
        for (let c2 = 0; c2 < numCols; ++c2) {
            const crM = colMatrices[c2]
            for (let r = 0; r < numRows; ++r) {
                tiles[r * numCols + c2] = { x: colM.positions[c2], y: crM.positions[r], w: colM.sizes[c2], h: crM.sizes[r] }
            }
            for (let r2 = 0; r2 < numRows - 1; ++r2) {
                handles.push({
                    id: "swarmGridRowHandle-" + c2 + "-" + r2, kind: "colRow", horizontal: false, trackIndex: c2,
                    index: r2, totalCount: numRows, x: colM.positions[c2], y: crM.positions[r2] + crM.sizes[r2],
                    w: colM.sizes[c2], h: gap, avail: crM.avail, minPx: 40, weights: crM.weights, seedAllWeights: seedAllCols
                })
            }
        }
        for (let ch = 0; ch < numCols - 1; ++ch) {
            handles.push({
                id: "swarmColHandle-" + ch, kind: "col", horizontal: true, trackIndex: -1,
                index: ch, totalCount: numCols, x: colM.positions[ch] + colM.sizes[ch], y: 0,
                w: gap, h: totalH, avail: colM.avail, minPx: 60, weights: colM.weights, seedAllWeights: []
            })
        }
        return app.finishSwarmGridPlan(tiles, handles)
    }
    function computeSwarmGridPlan(mode, tileTotal, totalW, totalH, gap, layout) {
        const n = Math.max(0, tileTotal)
        if (n <= 0 || totalW <= 0 || totalH <= 0) return app.finishSwarmGridPlan([], [])
        if (n === 1) return app.finishSwarmGridPlan([{ x: 0, y: 0, w: totalW, h: totalH }], [])
        if (mode === "columns") return app.makeLinearPlan(true, n, totalW, totalH, gap, layout)
        if (mode === "rows") return app.makeLinearPlan(false, n, totalW, totalH, gap, layout)
        if (n === 2) return app.makeLinearPlan(true, 2, totalW, totalH, gap, layout)
        if (n === 3) return app.makeThreeGridPlan(totalW, totalH, gap, layout)
        return app.buildFullGridPlan(n, totalW, totalH, gap, layout)
    }
    function dashboardGroupsFor(items) {
        const list = items || []
        const groups = []
        const byWs = ({})
        for (let i = 0; i < list.length; ++i) {
            const item = list[i]
            const wsId = item.workspaceID || "default"
            let g = byWs[wsId]
            if (!g) {
                g = {
                    workspaceID: wsId,
                    workspaceName: item.workspaceName || wsId,
                    workspaceTint: item.workspaceTint || "",
                    workspaceFlagged: !!item.workspaceFlagged,
                    shells: 0,
                    panels: 0,
                    items: []
                }
                byWs[wsId] = g
                groups.push(g)
            }
            if (item.parentID) g.panels += 1
            else g.shells += 1
            g.items.push(item)
        }
        return groups
    }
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
    function hasOpenDialog() {
        return controller.dialogs.length > 0 || prompt.opened ||
               aboutDialog.opened || workspaceDialog.opened ||
               renameDialog.opened || closeUnreadDialog.opened ||
               toolbarOverflowMenu.opened || workspacesHeaderMenu.opened ||
               workspaceMenu.opened || swarmLayoutMenu.opened ||
               sessionMenu.opened || sessionSwarmLayoutMenu.opened ||
               moveWorkspaceMenu.opened || externalPeerMenu.opened
    }
    function requestTerminalFocus(item) {
        if (app.dashboardVisible || app.hasOpenDialog()) return false
        if (item && typeof item.forceActiveFocus === "function") {
            item.forceActiveFocus()
            return true
        }
        return false
    }
    function focusTerminal() {
        if (app.dashboardVisible || app.hasOpenDialog()) {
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
        if (mode && mode !== "solo") app.lastMultiPanelSwarmMode = mode
        app.scheduleGuiLayoutSave()
        Qt.callLater(app.focusTerminal)
    }
    function promoteSwarmTile(rootId, sessionId) {
        if (!rootId || !sessionId) return
        const next = Object.assign({}, app.swarmLeads)
        next[rootId] = sessionId
        app.swarmLeads = next
        app.scheduleGuiLayoutSave()
    }
    function setTileHidden(sessionId, hidden) {
        if (!sessionId) return
        const next = Object.assign({}, app.swarmHidden)
        if (hidden) next[sessionId] = true
        else delete next[sessionId]
        app.swarmHidden = next
        app.scheduleGuiLayoutSave()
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
        app.scheduleGuiLayoutSave()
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
    function syncIdListModel(model, ids, roleName) {
        if (!model) return
        const key = roleName || "tileId"
        const target = ids || []
        for (let i = model.count - 1; i >= 0; --i) {
            if (target.indexOf(model.get(i)[key]) < 0) model.remove(i, 1)
        }
        for (let j = 0; j < target.length; ++j) {
            const wantId = target[j]
            let found = -1
            for (let k = j; k < model.count; ++k) {
                if (model.get(k)[key] === wantId) { found = k; break }
            }
            if (found < 0) {
                const obj = {}
                obj[key] = wantId
                model.insert(j, obj)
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
            app.setSwarmMode(root.id, app.lastMultiPanelSwarmMode || "main-stack")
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
    function sessionById(sessionId) {
        if (!sessionId) return null
        const spaces = controller.workspaces || []
        for (let wi = 0; wi < spaces.length; ++wi) {
            const sessions = spaces[wi].sessions || []
            for (let ri = 0; ri < sessions.length; ++ri) {
                const s = sessions[ri]
                if (!s) continue
                if (s.id === sessionId) return s
                const comps = s.companions || []
                for (let ci = 0; ci < comps.length; ++ci) {
                    if (comps[ci] && comps[ci].id === sessionId) return comps[ci]
                }
            }
        }
        return null
    }
    function closureUnreadCount(sessionObj) {
        if (!sessionObj) return 0
        let total = controller.sessionUnreadCount(sessionObj)
        const comps = sessionObj.companions || []
        for (let i = 0; i < comps.length; ++i) {
            total += controller.sessionUnreadCount(comps[i] || ({}))
        }
        return total
    }
    function requestCloseSession(sessionObj, fallbackId) {
        const targetId = (sessionObj && sessionObj.id) ? sessionObj.id : (fallbackId || "")
        if (!targetId) return
        const resolved = (sessionObj && sessionObj.id) ? sessionObj : app.sessionById(targetId)
        const unread = app.closureUnreadCount(resolved)
        if (unread > 0) {
            closeUnreadDialog.openFor(targetId, (resolved && resolved.name) ? resolved.name : "session", unread)
            return
        }
        controller.command("session.close", {}, targetId)
    }
    function externalPeerAgentChip(peer) {
        if (!peer || app.titleMode === "name-only") return ""
        const agent = peer.agent
        if (!agent) return ""
        if (agent.role) return String(agent.role)
        if (agent.harness && agent.model) return String(agent.harness) + "·" + String(agent.model)
        return String(agent.harness || agent.model || "")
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
        sessionMenu.isNameLocked = !!session.nameLocked
        sessionMenu.popup(sourceItem, x, y)
    }
    Connections {
        target: controller
        function onWindowClosedRequested() {
            app.persistGuiLayout(true)
        }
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
            if (!app.swarmsHydrated && controller.workspaces && controller.workspaces.length > 0) {
                app.hydrateSwarmsFromSaved()
            } else if (app.swarmsHydrated) {
                app.pruneStaleUiMaps()
            }
        }
    }
    Shortcut { sequence: "Ctrl+J"; onActivated: controller.command("session.scratch", {mode: "toggle"}) }
    Shortcut { sequence: app.quickHotkey; onActivated: controller.toggleQuick() }
    Shortcut { sequence: "Ctrl+Shift+B"; onActivated: app.toggleSidebar() }
    Shortcut { sequence: "Ctrl+Shift+T"; onActivated: controller.command("session.new", {}) }
    Shortcut { sequence: "Ctrl+Shift+P"; onActivated: if (controller.selectedSession.id) app.addSwarmPanel() }
    Shortcut { sequence: "Ctrl+Shift+D"; onActivated: controller.command("session.split", {mode: "toggle", axis: "vertical"}) }
    Shortcut { sequence: "Ctrl+Shift+E"; onActivated: controller.command("session.split", {mode: "toggle", axis: "horizontal"}) }
    Shortcut { sequence: "Ctrl+Shift+O"; onActivated: controller.command("session.focus", {pane: "other"}) }
    Shortcut { sequence: "Ctrl+Shift+M"; onActivated: app.setDashboardVisible(!app.dashboardVisible) }
    Shortcut { sequence: "Ctrl++"; onActivated: controller.command("font.inc", {}) }
    Shortcut { sequence: "Ctrl+="; onActivated: controller.command("font.inc", {}) }
    Shortcut { sequence: "Ctrl+-"; onActivated: controller.command("font.dec", {}) }
    Shortcut { sequence: "Ctrl+0"; onActivated: controller.command("font.reset", {}) }
    Shortcut { sequence: "Ctrl+Shift+Q"; onActivated: { app.persistGuiLayout(true); controller.quit() } }
    header: ToolBar {
        id: mainToolbar
        readonly property bool compact: app.width < 940
        background: Rectangle { color: app.chromeColor; border.color: app.borderColor }
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: mainToolbar.compact ? 6 : 10
            anchors.rightMargin: mainToolbar.compact ? 6 : 10
            spacing: mainToolbar.compact ? 4 : 10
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
            Label { textFormat: Text.PlainText; text: (controller.selectedSession && controller.selectedSession.name) ? controller.selectedSession.name : "Terminal"; color: app.isLight ? "#334155" : "#c5cfdd"; elide: Text.ElideRight; Layout.fillWidth: true; Layout.minimumWidth: 36 }
            ToolButton { objectName: "newWindowButton"; visible: !mainToolbar.compact; text: "Window +"; onClicked: controller.command("window.new", {}) }
            ToolButton { visible: !mainToolbar.compact; text: "Split ↔"; enabled: !!controller.selectedSession.id; onClicked: controller.command("session.split", {mode: "on", axis: "vertical"}) }
            ToolButton { visible: !mainToolbar.compact; text: "Split ↕"; enabled: !!controller.selectedSession.id; onClicked: controller.command("session.split", {mode: "on", axis: "horizontal"}) }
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
            ToolButton { visible: !mainToolbar.compact; text: "Scratch"; checkable: true; checked: !!controller.selectedSession.scratch; onClicked: controller.command("session.scratch", {mode: "toggle"}) }
            ToolButton { visible: !mainToolbar.compact; text: "Quick"; onClicked: controller.toggleQuick() }
            ToolButton { objectName: "dashboardButton"; text: "Dashboard"; checkable: true; checked: app.dashboardVisible; onClicked: app.setDashboardVisible(!app.dashboardVisible) }
            ToolButton {
                id: toolbarOverflowButton
                objectName: "toolbarOverflowButton"
                visible: mainToolbar.compact
                text: "⋯"
                ToolTip.visible: hovered
                ToolTip.text: "More actions"
                onClicked: toolbarOverflowMenu.popup(toolbarOverflowButton, 0, toolbarOverflowButton.height)
                Menu {
                    id: toolbarOverflowMenu
                    MenuItem { text: "Window +"; onTriggered: controller.command("window.new", {}) }
                    MenuItem { text: "Split ↔"; enabled: !!controller.selectedSession.id; onTriggered: controller.command("session.split", {mode: "on", axis: "vertical"}) }
                    MenuItem { text: "Split ↕"; enabled: !!controller.selectedSession.id; onTriggered: controller.command("session.split", {mode: "on", axis: "horizontal"}) }
                    MenuItem { text: "Scratch"; checkable: true; checked: !!controller.selectedSession.scratch; onTriggered: controller.command("session.scratch", {mode: "toggle"}) }
                    MenuItem { text: "Quick"; onTriggered: controller.toggleQuick() }
                }
            }
            ToolButton { objectName: "quitButton"; text: "Quit"; onClicked: { app.persistGuiLayout(true); controller.quit() } }
        }
    }
    Item {
        id: mainSplit
        objectName: "mainSplit"
        anchors.fill: parent
        Rectangle {
            id: sidebarPanel
            objectName: "sidebarPanel"
            visible: app.sidebarVisible
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.left: parent.left
            width: Math.min(app.sidebarPreferredWidth, Math.max(180, Math.round(mainSplit.width * 0.55)))
            color: app.sidebarColor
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
                                            textFormat: Text.PlainText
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
                                            readonly property bool isExited: controller.isSessionExited(modelData)
                                            objectName: "sessionEntry-" + modelData.id
                                            width: parent.width; highlighted: modelData.active
                                            leftPadding: (modelData.tint && modelData.tint.length > 0) ? 14 : 10
                                            rightPadding: controller.sessionUnreadCount(modelData) > 0 ? 34 : 10
                                            text: (modelData.flagged ? "⚑ " : "") + (isExited ? "○" : app.statusGlyph(modelData)) + "   " + modelData.name + (isExited ? " (exited)" : "")
                                            palette.text: isExited ? app.mutedColor : app.statusColor(modelData)
                                            onClicked: app.selectSession(modelData.id)
                                            ToolTip.visible: hovered; ToolTip.text: app.sessionTooltip(modelData)
                                            Rectangle {
                                                visible: !!(modelData.tint && modelData.tint.length > 0)
                                                anchors { left: parent.left; top: parent.top; bottom: parent.bottom; leftMargin: 4; topMargin: 4; bottomMargin: 4 }
                                                width: 3; radius: 1.5
                                                color: (modelData.tint && modelData.tint.length > 0) ? modelData.tint : "transparent"
                                            }
                                            Rectangle {
                                                id: sessionUnreadBadge
                                                objectName: "sidebarUnread-" + modelData.id
                                                readonly property int unreadCount: controller.sessionUnreadCount(modelData)
                                                visible: unreadCount > 0
                                                opacity: 1.0
                                                anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter }
                                                height: 16; width: Math.max(18, sessionUnreadText.implicitWidth + 8); radius: 8
                                                color: app.brandColor
                                                Label {
                                                    id: sessionUnreadText
                                                    anchors.centerIn: parent
                                                    textFormat: Text.PlainText
                                                    text: controller.formatUnreadBadge(sessionUnreadBadge.unreadCount)
                                                    font.pixelSize: 10; font.bold: true
                                                    color: app.isLight ? "#ffffff" : "#0b121b"
                                                }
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
                                                readonly property bool isExited: controller.isSessionExited(modelData)
                                                objectName: "sessionEntry-" + modelData.id
                                                x: 17; width: parent.width - 17; highlighted: modelData.active
                                                leftPadding: (modelData.tint && modelData.tint.length > 0) ? 14 : 10
                                                rightPadding: controller.sessionUnreadCount(modelData) > 0 ? 34 : 10
                                                text: (modelData.flagged ? "⚑ " : "") + (isExited ? "○" : app.statusGlyph(modelData)) + "   " + modelData.name + (isExited ? " (exited)" : "")
                                                palette.text: isExited ? app.mutedColor : app.statusColor(modelData)
                                                onClicked: app.selectSession(modelData.id)
                                                ToolTip.visible: hovered; ToolTip.text: app.sessionTooltip(modelData)
                                                Rectangle {
                                                    visible: !!(modelData.tint && modelData.tint.length > 0)
                                                    anchors { left: parent.left; top: parent.top; bottom: parent.bottom; leftMargin: 4; topMargin: 4; bottomMargin: 4 }
                                                    width: 3; radius: 1.5
                                                    color: (modelData.tint && modelData.tint.length > 0) ? modelData.tint : "transparent"
                                                }
                                                Rectangle {
                                                    id: companionUnreadBadge
                                                    objectName: "sidebarUnread-" + modelData.id
                                                    readonly property int unreadCount: controller.sessionUnreadCount(modelData)
                                                    visible: unreadCount > 0
                                                    opacity: 1.0
                                                    anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter }
                                                    height: 16; width: Math.max(18, companionUnreadText.implicitWidth + 8); radius: 8
                                                    color: app.brandColor
                                                    Label {
                                                        id: companionUnreadText
                                                        anchors.centerIn: parent
                                                        textFormat: Text.PlainText
                                                        text: controller.formatUnreadBadge(companionUnreadBadge.unreadCount)
                                                        font.pixelSize: 10; font.bold: true
                                                        color: app.isLight ? "#ffffff" : "#0b121b"
                                                    }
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
                        Column {
                            id: externalPeersSection
                            objectName: "externalPeersSection"
                            width: parent.width
                            spacing: 4
                            visible: (controller.externalPeers || []).length > 0
                            Rectangle { width: parent.width; height: 1; color: app.borderColor }
                            Label {
                                text: "EXTERNAL"
                                font.pixelSize: 11
                                font.letterSpacing: 1.2
                                color: app.mutedColor
                                topPadding: 4
                            }
                            Repeater {
                                model: controller.externalPeers || []
                                delegate: Rectangle {
                                    id: externalPeerRow
                                    required property var modelData
                                    readonly property int peerUnread: Number(modelData.unreadMessages || 0)
                                    readonly property string peerChip: app.externalPeerAgentChip(modelData)
                                    objectName: "externalPeerEntry-" + (modelData.id || "")
                                    width: parent.width
                                    height: 30
                                    radius: 4
                                    color: extPeerMouse.containsMouse ? app.cardHoverColor : "transparent"
                                    border.color: app.borderColor
                                    border.width: 1
                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.leftMargin: 8; anchors.rightMargin: 8
                                        spacing: 6
                                        Label {
                                            textFormat: Text.PlainText
                                            text: "⇄"
                                            font.pixelSize: 12
                                            color: app.brandColor
                                        }
                                        Rectangle {
                                            height: 15
                                            implicitWidth: extTagLabel.implicitWidth + 6
                                            radius: 3
                                            color: app.isLight ? "#dbeafe" : "#1f324d"
                                            Label {
                                                id: extTagLabel
                                                anchors.centerIn: parent
                                                textFormat: Text.PlainText
                                                text: "EXT"
                                                font.pixelSize: 9
                                                font.bold: true
                                                color: app.isLight ? "#1d4ed8" : "#93c5fd"
                                            }
                                        }
                                        Label {
                                            textFormat: Text.PlainText
                                            text: modelData.name || modelData.id || "external"
                                            font.pixelSize: 12
                                            color: app.textColor
                                            elide: Text.ElideRight
                                            Layout.fillWidth: true
                                        }
                                        Label {
                                            visible: externalPeerRow.peerChip.length > 0 && externalPeerRow.width >= 200
                                            textFormat: Text.PlainText
                                            text: externalPeerRow.peerChip
                                            font.pixelSize: 10
                                            color: app.mutedColor
                                            elide: Text.ElideRight
                                            Layout.maximumWidth: 72
                                        }
                                        Rectangle {
                                            objectName: "externalUnread-" + (modelData.id || "")
                                            visible: externalPeerRow.peerUnread > 0
                                            height: 16
                                            implicitWidth: Math.max(18, extUnreadLabel.implicitWidth + 8)
                                            radius: 8
                                            color: app.brandColor
                                            Label {
                                                id: extUnreadLabel
                                                anchors.centerIn: parent
                                                textFormat: Text.PlainText
                                                text: controller.formatUnreadBadge(externalPeerRow.peerUnread)
                                                font.pixelSize: 10
                                                font.bold: true
                                                color: app.isLight ? "#ffffff" : "#0b121b"
                                            }
                                        }
                                    }
                                    ToolTip.visible: extPeerMouse.containsMouse
                                    ToolTip.text: (modelData.name || "external") + " (" + (modelData.id || "") + ") — connected" + (externalPeerRow.peerUnread > 0 ? (" · " + externalPeerRow.peerUnread + " unread") : "")
                                    MouseArea {
                                        id: extPeerMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        acceptedButtons: Qt.RightButton
                                        onClicked: function(mouse) {
                                            externalPeerMenu.peerId = modelData.id || ""
                                            externalPeerMenu.peerName = modelData.name || modelData.id || "external"
                                            externalPeerMenu.popup(externalPeerRow, mouse.x, mouse.y)
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
                Button { text: "+ Companion"; Layout.fillWidth: true; enabled: !!controller.selectedSession.id; onClicked: controller.command("session.companion.new", {name: "companion"}) }
                Button { text: controller.selectedSession.parentID ? "Close panel" : "Close session"; Layout.fillWidth: true; enabled: !!controller.selectedSession.id; onClicked: app.requestCloseSession(controller.selectedSession, controller.selectedSession.id) }
                Label { text: controller.connected ? "● Connected" : "○ Reconnecting…"; color: controller.connected ? app.brandColor : (app.isLight ? "#b45309" : "#f5b861"); font.pixelSize: 11 }
            }
        }
        MouseArea {
            id: sidebarSplitHandle
            objectName: "sidebarSplitHandle"
            visible: app.sidebarVisible
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.left: sidebarPanel.right
            width: 5
            z: 5
            hoverEnabled: true
            preventStealing: true
            acceptedButtons: Qt.LeftButton
            cursorShape: Qt.SplitHCursor
            property real startX: 0
            property real startWidth: 246
            property bool dragging: false
            Rectangle {
                anchors.centerIn: parent
                width: (sidebarSplitHandle.dragging || sidebarSplitHandle.containsMouse) ? 4 : 1
                height: parent.height
                color: sidebarSplitHandle.dragging ? "#69d5ad" : (sidebarSplitHandle.containsMouse ? "#8fe2c4" : app.borderColor)
            }
            onPressed: mouse => {
                startX = sidebarSplitHandle.mapToItem(mainSplit, mouse.x, mouse.y).x
                startWidth = sidebarPanel.width
                dragging = true
                mouse.accepted = true
            }
            onPositionChanged: mouse => {
                if (!pressed || !dragging) return
                const curX = sidebarSplitHandle.mapToItem(mainSplit, mouse.x, mouse.y).x
                const maxW = Math.max(260, Math.round(mainSplit.width * 0.55))
                app.sidebarPreferredWidth = Math.max(180, Math.min(maxW, Math.round(startWidth + (curX - startX))))
            }
            onReleased: { dragging = false; Qt.callLater(app.focusTerminal) }
            onCanceled: dragging = false
            onDoubleClicked: { app.sidebarPreferredWidth = 246; Qt.callLater(app.focusTerminal) }
        }
        Item {
            id: mainStage
            objectName: "mainStage"
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.left: app.sidebarVisible ? sidebarSplitHandle.right : mainSplit.left
            anchors.right: parent.right
            Component {
                id: swarmTileComponent
                Rectangle {
                    id: tileCard
                    readonly property var tileSession: parent ? (parent.tileSession || ({})) : ({})
                    readonly property int tileIndex: parent ? parent.tileIndex : 0
                    readonly property int tileTotal: parent ? parent.tileTotal : 0
                    readonly property string rootId: parent ? parent.rootId : ""
                    readonly property bool tileActive: !!tileSession.active || (controller.selectedSession.id === tileSession.id)
                    readonly property bool tileExited: controller.isSessionExited(tileSession)
                    objectName: "swarmTile-" + (tileSession.id || "")
                    color: tileExited ? (app.isLight ? "#eef2f6" : "#131922") : app.cardColor
                    border.color: tileActive ? app.brandColor : (tileExited ? (app.isLight ? "#a3b1c2" : "#384457") : app.borderColor)
                    border.width: tileActive ? 2 : 1
                    radius: 4
                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 4
                        spacing: 4
                        RowLayout {
                            id: tileBar
                            readonly property string chipText: controller.agentChipText(tileSession, app.titleMode)
                            readonly property int unreadCount: controller.sessionUnreadCount(tileSession)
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
                                textFormat: Text.PlainText
                                text: (tileSession.flagged ? "⚑ " : "") + (tileCard.tileExited ? "○" : app.statusGlyph(tileSession)) + " " + (tileSession.name || "panel")
                                color: tileCard.tileExited ? app.mutedColor : app.statusColor(tileSession)
                                opacity: tileCard.tileExited ? 0.72 : 1.0
                                font.pixelSize: 12
                                font.bold: tileActive
                                elide: Text.ElideRight
                                Layout.minimumWidth: 40
                                Layout.fillWidth: true
                            }
                            Rectangle {
                                id: tileExitedBadge
                                objectName: "tileExitedBadge-" + (tileSession.id || "")
                                visible: tileCard.tileExited
                                height: 16
                                implicitWidth: tileExitedLabel.implicitWidth + 8
                                radius: 3
                                color: "transparent"
                                border.color: app.mutedColor
                                border.width: 1
                                Label {
                                    id: tileExitedLabel
                                    anchors.centerIn: parent
                                    textFormat: Text.PlainText
                                    text: "EXITED"
                                    font.pixelSize: 9
                                    font.bold: true
                                    color: app.mutedColor
                                }
                            }
                            Rectangle {
                                id: tileAgentChip
                                objectName: "tileAgentChip-" + (tileSession.id || "")
                                visible: !tileCard.tileExited && tileBar.chipText.length > 0 && tileBar.width >= 260
                                height: 18
                                Layout.maximumWidth: Math.max(60, Math.round(tileBar.width * 0.28))
                                implicitWidth: Math.min(Layout.maximumWidth, tileAgentChipLabel.implicitWidth + 10)
                                radius: 4
                                color: app.isLight ? "#e6ecf4" : "#222d3d"
                                border.color: app.borderColor
                                border.width: 1
                                Label {
                                    id: tileAgentChipLabel
                                    anchors.fill: parent
                                    anchors.leftMargin: 5; anchors.rightMargin: 5
                                    verticalAlignment: Text.AlignVCenter
                                    textFormat: Text.PlainText
                                    text: tileBar.chipText
                                    font.pixelSize: 10
                                    color: app.mutedColor
                                    elide: Text.ElideRight
                                }
                            }
                            Rectangle {
                                id: tileUnreadBadge
                                objectName: "tileUnread-" + (tileSession.id || "")
                                visible: tileBar.unreadCount > 0
                                height: 16
                                implicitWidth: Math.max(18, tileUnreadLabel.implicitWidth + 8)
                                radius: 8
                                color: app.brandColor
                                Label {
                                    id: tileUnreadLabel
                                    anchors.centerIn: parent
                                    textFormat: Text.PlainText
                                    text: controller.formatUnreadBadge(tileBar.unreadCount)
                                    font.pixelSize: 10
                                    font.bold: true
                                    color: app.isLight ? "#ffffff" : "#0b121b"
                                }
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
                                onClicked: app.requestCloseSession(tileSession, tileSession.id)
                            }
                        }
                        SessionView {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            opacity: tileCard.tileExited ? 0.65 : 1.0
                            session: tileCard.tileSession
                            isActiveTile: tileCard.tileActive
                            overlayOwner: app
                        }
                    }
                }
            }
            Loader {
                id: mainSessionLoader
                anchors.fill: parent; anchors.margins: 8
                active: !app.dashboardVisible && !app.swarmActive
                sourceComponent: SessionView { session: controller.selectedSession; overlayOwner: app }
            }
            Loader {
                id: swarmViewLoader
                objectName: "swarmView"
                anchors.fill: parent; anchors.margins: 8
                active: app.swarmActive
                sourceComponent: Item {
                    id: swarmContainer
                    anchors.fill: parent
                    readonly property int gap: 6
                    readonly property string rootId: app.currentRootSession.id || ""
                    readonly property var currentLayout: app.swarmLayoutFor(rootId, app.swarmLayouts)
                    ListModel { id: swarmStackModel }
                    ListModel { id: swarmGridModel }
                    function syncModels() {
                        const tiles = app.currentSwarmTiles || []
                        const allIds = tiles.map(function(t) { return t.id })
                        const stackIds = allIds.length > 1 ? allIds.slice(1) : []
                        app.syncIdListModel(swarmStackModel, stackIds)
                        app.syncIdListModel(swarmGridModel, allIds)
                    }
                    function handleColor(hovered, dragging) {
                        return dragging ? "#69d5ad" : (hovered ? "#8fe2c4" : app.borderColor)
                    }
                    function startSplitDrag(item, mouse, horizontal, axis, index, count, availPx, minPx, mainRatio, weights) {
                        const pt = item.mapToItem(swarmContainer, mouse.x, mouse.y)
                        return {
                            start: horizontal ? pt.x : pt.y,
                            horizontal: horizontal,
                            axis: axis,
                            index: index,
                            count: count,
                            availPx: availPx,
                            minPx: minPx,
                            mainRatio: mainRatio,
                            weights: (weights || []).slice()
                        }
                    }
                    function updateSplitDrag(dragState, item, mouse) {
                        if (!dragState) return
                        const pt = item.mapToItem(swarmContainer, mouse.x, mouse.y)
                        const delta = (dragState.horizontal ? pt.x : pt.y) - dragState.start
                        if (dragState.axis === "mainRatio") {
                            app.setSwarmMainRatio(swarmContainer.rootId, dragState.mainRatio + delta / Math.max(1, dragState.availPx))
                        } else {
                            app.resizeSwarmTrackPair(swarmContainer.rootId, dragState.axis, dragState.index, dragState.count, dragState.weights, delta, dragState.availPx, dragState.minPx)
                        }
                    }
                    Component.onCompleted: syncModels()
                    Connections {
                        target: app
                        function onCurrentSwarmTilesChanged() { swarmContainer.syncModels() }
                    }
                    Loader {
                        anchors.fill: parent
                        active: app.currentSwarmMode === "main-stack"
                        sourceComponent: Item {
                            id: mainStackPane
                            anchors.fill: parent
                            readonly property int totalW: Math.max(0, width)
                            readonly property int totalH: Math.max(0, height)
                            readonly property int availW: Math.max(0, totalW - swarmContainer.gap)
                            readonly property int minMainW: Math.min(Math.floor(availW * 0.45), 120)
                            readonly property int mainW: availW <= 0 ? 0 : Math.max(minMainW, Math.min(availW - minMainW, Math.round(availW * (swarmContainer.currentLayout.mainRatio || 0.55))))
                            readonly property int stackX: mainW + swarmContainer.gap
                            readonly property int stackW: Math.max(0, availW - mainW)
                            readonly property int stackCount: swarmStackModel.count
                            readonly property var stackMetrics: app.trackMetrics(swarmContainer.currentLayout.stackWeights, Math.max(1, stackCount), totalH, swarmContainer.gap)
                            Loader {
                                x: 0; y: 0
                                width: mainStackPane.mainW
                                height: mainStackPane.totalH
                                readonly property var tileSession: app.currentSwarmTiles.length > 0 ? app.currentSwarmTiles[0] : ({})
                                readonly property int tileIndex: 0
                                readonly property int tileTotal: app.currentSwarmTiles.length
                                readonly property string rootId: swarmContainer.rootId
                                sourceComponent: app.currentSwarmTiles.length > 0 ? swarmTileComponent : null
                            }
                            MouseArea {
                                id: mainSplitHandle
                                objectName: "swarmMainHandle"
                                property var dragState: null
                                visible: mainStackPane.stackCount > 0 && mainStackPane.availW > 0
                                x: mainStackPane.mainW
                                y: 0
                                width: swarmContainer.gap
                                height: mainStackPane.totalH
                                z: 6
                                hoverEnabled: true
                                preventStealing: true
                                acceptedButtons: Qt.LeftButton
                                cursorShape: Qt.SplitHCursor
                                Rectangle {
                                    anchors.centerIn: parent
                                    width: (mainSplitHandle.pressed || mainSplitHandle.containsMouse) ? 4 : 2
                                    height: Math.max(0, parent.height - 4)
                                    radius: 1
                                    color: swarmContainer.handleColor(mainSplitHandle.containsMouse, mainSplitHandle.pressed)
                                }
                                onPressed: mouse => {
                                    dragState = swarmContainer.startSplitDrag(mainSplitHandle, mouse, true, "mainRatio", 0, 2, mainStackPane.availW, mainStackPane.minMainW, swarmContainer.currentLayout.mainRatio || 0.55, null)
                                    mouse.accepted = true
                                }
                                onPositionChanged: mouse => {
                                    if (pressed && dragState) swarmContainer.updateSplitDrag(dragState, mainSplitHandle, mouse)
                                }
                                onReleased: { dragState = null; Qt.callLater(app.focusTerminal) }
                                onCanceled: dragState = null
                                onDoubleClicked: app.resetSwarmAxis(swarmContainer.rootId, "mainRatio")
                            }
                            Repeater {
                                model: swarmStackModel
                                delegate: Loader {
                                    required property string tileId
                                    required property int index
                                    visible: index >= 0 && index < mainStackPane.stackMetrics.sizes.length
                                    x: mainStackPane.stackX
                                    y: (index >= 0 && index < mainStackPane.stackMetrics.positions.length) ? mainStackPane.stackMetrics.positions[index] : 0
                                    width: mainStackPane.stackW
                                    height: (index >= 0 && index < mainStackPane.stackMetrics.sizes.length) ? mainStackPane.stackMetrics.sizes[index] : 0
                                    readonly property var tileSession: app.swarmSessionById(tileId, app.currentRootSession)
                                    readonly property int tileIndex: index + 1
                                    readonly property int tileTotal: app.currentSwarmTiles.length
                                    readonly property string rootId: swarmContainer.rootId
                                    sourceComponent: (tileSession && tileSession.id) ? swarmTileComponent : null
                                }
                            }
                            Repeater {
                                model: Math.max(0, mainStackPane.stackCount - 1)
                                delegate: MouseArea {
                                    id: stackHandle
                                    required property int index
                                    property var dragState: null
                                    objectName: "swarmStackHandle-" + index
                                    x: mainStackPane.stackX
                                    y: (index >= 0 && index < mainStackPane.stackMetrics.positions.length && index < mainStackPane.stackMetrics.sizes.length) ? (mainStackPane.stackMetrics.positions[index] + mainStackPane.stackMetrics.sizes[index]) : 0
                                    width: mainStackPane.stackW
                                    height: swarmContainer.gap
                                    z: 6
                                    hoverEnabled: true
                                    preventStealing: true
                                    acceptedButtons: Qt.LeftButton
                                    cursorShape: Qt.SplitVCursor
                                    Rectangle {
                                        anchors.centerIn: parent
                                        width: Math.max(0, parent.width - 4)
                                        height: (stackHandle.pressed || stackHandle.containsMouse) ? 4 : 2
                                        radius: 1
                                        color: swarmContainer.handleColor(stackHandle.containsMouse, stackHandle.pressed)
                                    }
                                    onPressed: mouse => {
                                        dragState = swarmContainer.startSplitDrag(stackHandle, mouse, false, "stackWeights", stackHandle.index, mainStackPane.stackCount, mainStackPane.stackMetrics.avail, 40, 0.55, mainStackPane.stackMetrics.weights)
                                        mouse.accepted = true
                                    }
                                    onPositionChanged: mouse => {
                                        if (pressed && dragState) swarmContainer.updateSplitDrag(dragState, stackHandle, mouse)
                                    }
                                    onReleased: { dragState = null; Qt.callLater(app.focusTerminal) }
                                    onCanceled: dragState = null
                                    onDoubleClicked: app.resetSwarmAxis(swarmContainer.rootId, "stackWeights")
                                }
                            }
                        }
                    }
                    Loader {
                        anchors.fill: parent
                        active: app.currentSwarmMode !== "main-stack"
                        sourceComponent: Item {
                            id: swarmGridPane
                            anchors.fill: parent
                            readonly property int totalW: Math.max(0, width)
                            readonly property int totalH: Math.max(0, height)
                            readonly property int tileTotal: app.currentSwarmTiles.length
                            readonly property var layoutPlan: app.computeSwarmGridPlan(app.currentSwarmMode, tileTotal, totalW, totalH, swarmContainer.gap, swarmContainer.currentLayout)
                            property string activeDragHandleId: ""
                            ListModel { id: swarmHandlesModel }
                            function syncHandles() {
                                const ids = layoutPlan ? (layoutPlan.handleIds || []) : []
                                app.syncIdListModel(swarmHandlesModel, ids, "handleId")
                            }
                            Component.onCompleted: syncHandles()
                            onLayoutPlanChanged: {
                                if (!activeDragHandleId) syncHandles()
                            }
                            Repeater {
                                model: swarmGridModel
                                delegate: Loader {
                                    required property string tileId
                                    required property int index
                                    readonly property var tileRect: (index >= 0 && swarmGridPane.layoutPlan && index < swarmGridPane.layoutPlan.tiles.length) ? swarmGridPane.layoutPlan.tiles[index] : null
                                    visible: !!tileRect
                                    x: tileRect ? tileRect.x : 0
                                    y: tileRect ? tileRect.y : 0
                                    width: tileRect ? tileRect.w : 0
                                    height: tileRect ? tileRect.h : 0
                                    readonly property var tileSession: app.swarmSessionById(tileId, app.currentRootSession)
                                    readonly property int tileIndex: index
                                    readonly property int tileTotal: swarmGridPane.tileTotal
                                    readonly property string rootId: swarmContainer.rootId
                                    sourceComponent: (tileSession && tileSession.id) ? swarmTileComponent : null
                                }
                            }
                            Repeater {
                                model: swarmHandlesModel
                                delegate: MouseArea {
                                    id: gridHandle
                                    required property string handleId
                                    readonly property var handleSpec: (handleId && swarmGridPane.layoutPlan && swarmGridPane.layoutPlan.handleMap) ? swarmGridPane.layoutPlan.handleMap[handleId] : null
                                    property var dragState: null
                                    objectName: handleId
                                    visible: !!handleSpec && swarmGridPane.totalW > 0 && swarmGridPane.totalH > 0
                                    x: handleSpec ? handleSpec.x : 0
                                    y: handleSpec ? handleSpec.y : 0
                                    width: handleSpec ? handleSpec.w : 0
                                    height: handleSpec ? handleSpec.h : 0
                                    z: (handleSpec && handleSpec.kind === "cross") ? 8 : 6
                                    hoverEnabled: true
                                    preventStealing: true
                                    acceptedButtons: Qt.LeftButton
                                    cursorShape: !handleSpec ? Qt.ArrowCursor : (handleSpec.kind === "cross" ? Qt.SizeAllCursor : (handleSpec.horizontal ? Qt.SplitHCursor : Qt.SplitVCursor))
                                    Rectangle {
                                        anchors.centerIn: parent
                                        readonly property bool activeVisual: gridHandle.pressed || gridHandle.containsMouse
                                        readonly property bool isCross: !!(gridHandle.handleSpec && gridHandle.handleSpec.kind === "cross")
                                        readonly property bool isVert: !!(gridHandle.handleSpec && gridHandle.handleSpec.horizontal)
                                        width: isCross ? (activeVisual ? 8 : 4) : (isVert ? (activeVisual ? 4 : 2) : Math.max(0, parent.width - 4))
                                        height: isCross ? (activeVisual ? 8 : 4) : (isVert ? Math.max(0, parent.height - 4) : (activeVisual ? 4 : 2))
                                        radius: isCross ? 2 : 1
                                        color: swarmContainer.handleColor(gridHandle.containsMouse, gridHandle.pressed)
                                    }
                                    onPressed: mouse => {
                                        if (!handleSpec) return
                                        const pt = gridHandle.mapToItem(swarmContainer, mouse.x, mouse.y)
                                        swarmGridPane.activeDragHandleId = handleId
                                        dragState = {
                                            startX: pt.x,
                                            startY: pt.y,
                                            spec: {
                                                kind: handleSpec.kind,
                                                horizontal: !!handleSpec.horizontal,
                                                trackIndex: handleSpec.trackIndex !== undefined ? handleSpec.trackIndex : -1,
                                                index: handleSpec.index !== undefined ? handleSpec.index : -1,
                                                totalCount: handleSpec.totalCount !== undefined ? handleSpec.totalCount : 0,
                                                avail: handleSpec.avail !== undefined ? handleSpec.avail : 1,
                                                minPx: handleSpec.minPx !== undefined ? handleSpec.minPx : 40,
                                                weights: (handleSpec.weights || []).slice(),
                                                seedAllWeights: app.cloneMatrix(handleSpec.seedAllWeights),
                                                colIndex: handleSpec.colIndex !== undefined ? handleSpec.colIndex : -1,
                                                rowIndex: handleSpec.rowIndex !== undefined ? handleSpec.rowIndex : -1,
                                                colCount: handleSpec.colCount !== undefined ? handleSpec.colCount : 0,
                                                rowCount: handleSpec.rowCount !== undefined ? handleSpec.rowCount : 0,
                                                colAvail: handleSpec.colAvail !== undefined ? handleSpec.colAvail : 1,
                                                rowAvail: handleSpec.rowAvail !== undefined ? handleSpec.rowAvail : 1,
                                                colWeights: (handleSpec.colWeights || []).slice(),
                                                rowWeights: (handleSpec.rowWeights || []).slice()
                                            }
                                        }
                                        mouse.accepted = true
                                    }
                                    onPositionChanged: mouse => {
                                        if (!pressed || !dragState) return
                                        const pt = gridHandle.mapToItem(swarmContainer, mouse.x, mouse.y)
                                        const dx = pt.x - dragState.startX
                                        const dy = pt.y - dragState.startY
                                        const s = dragState.spec
                                        if (s.kind === "cross") {
                                            app.resizeSwarmCross(swarmContainer.rootId, s.colIndex, s.rowIndex, s.colCount, s.rowCount, s.colWeights, s.rowWeights, dx, dy, s.colAvail, s.rowAvail)
                                        } else if (s.kind === "rowCol" || s.kind === "colRow") {
                                            app.resizeSwarmGridTrack(swarmContainer.rootId, s.kind, s.trackIndex, s.index, s.totalCount, s.seedAllWeights, s.weights, s.horizontal ? dx : dy, s.avail, s.minPx)
                                        } else {
                                            const axisKey = (s.kind === "col") ? "colWeights" : "rowWeights"
                                            app.resizeSwarmTrackPair(swarmContainer.rootId, axisKey, s.index, s.totalCount, s.weights, s.horizontal ? dx : dy, s.avail, s.minPx)
                                        }
                                    }
                                    onReleased: {
                                        dragState = null
                                        swarmGridPane.activeDragHandleId = ""
                                        Qt.callLater(swarmGridPane.syncHandles)
                                        Qt.callLater(app.focusTerminal)
                                    }
                                    onCanceled: {
                                        dragState = null
                                        swarmGridPane.activeDragHandleId = ""
                                        Qt.callLater(swarmGridPane.syncHandles)
                                    }
                                    onDoubleClicked: {
                                        if (!handleSpec) return
                                        if (handleSpec.kind === "cross" || handleSpec.kind === "rowCol" || handleSpec.kind === "colRow") {
                                            app.resetSwarmGridTrack(swarmContainer.rootId, handleSpec.kind, handleSpec.trackIndex !== undefined ? handleSpec.trackIndex : -1, handleSpec.totalCount !== undefined ? handleSpec.totalCount : 0)
                                        } else {
                                            app.resetSwarmAxis(swarmContainer.rootId, handleSpec.kind === "col" ? "colWeights" : "rowWeights")
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
            Loader {
                id: dashboardViewLoader
                objectName: "dashboardView"
                anchors.fill: parent; anchors.margins: 10
                active: app.dashboardVisible
                sourceComponent: Item {
                    id: dashboardRoot
                    readonly property var workspaceGroups: app.dashboardGroupsFor(controller.dashboard)
                    function workspaceGroupById(wsId) {
                        const groups = dashboardRoot.workspaceGroups || []
                        for (let i = 0; i < groups.length; ++i) {
                            if (groups[i] && groups[i].workspaceID === wsId) return groups[i]
                        }
                        return ({ workspaceID: wsId || "", workspaceName: wsId || "", workspaceTint: "", workspaceFlagged: false, shells: 0, panels: 0, items: [] })
                    }
                    ListModel { id: dashboardWorkspaceModel }
                    onWorkspaceGroupsChanged: app.syncIdListModel(dashboardWorkspaceModel, (workspaceGroups || []).map(g => g.workspaceID), "workspaceID")
                    Component.onCompleted: app.syncIdListModel(dashboardWorkspaceModel, (workspaceGroups || []).map(g => g.workspaceID), "workspaceID")
                    ScrollView {
                        id: dashboardScroll
                        objectName: "dashboardScroll"
                        anchors.fill: parent
                        clip: true
                        contentWidth: availableWidth
                        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                        ColumnLayout {
                            width: dashboardScroll.availableWidth
                            spacing: 16
                            Repeater {
                                model: dashboardWorkspaceModel
                                delegate: ColumnLayout {
                                    id: wsSection
                                    required property string workspaceID
                                    readonly property var wsGroup: dashboardRoot.workspaceGroupById(workspaceID)
                                    function itemById(targetId) {
                                        const list = wsSection.wsGroup.items || []
                                        for (let i = 0; i < list.length; ++i) {
                                            if (list[i] && list[i].id === targetId) return list[i]
                                        }
                                        return ({ id: targetId || "", name: "", workspaceID: wsSection.workspaceID, workspaceName: wsSection.wsGroup.workspaceName, workspaceTint: "", status: "idle", active: false, flagged: false, surfaces: [], overlays: [], companions: [] })
                                    }
                                    ListModel { id: wsItemsModel }
                                    onWsGroupChanged: app.syncIdListModel(wsItemsModel, (wsGroup.items || []).map(x => x.id), "itemId")
                                    Component.onCompleted: app.syncIdListModel(wsItemsModel, (wsGroup.items || []).map(x => x.id), "itemId")
                                    readonly property int cardCols: wsGroup.items.length <= 1 ? 1 : (wsGroup.items.length <= 4 ? 2 : (wsGroup.items.length <= 9 ? 3 : 4))
                                    readonly property int rowCount: Math.max(1, Math.ceil(wsGroup.items.length / Math.max(1, cardCols)))
                                    readonly property int singleWsHeight: Math.max(190, Math.floor((Math.max(240, dashboardScroll.height - 46) - (rowCount - 1) * 10) / rowCount))
                                    readonly property int multiWsHeight: Math.max(190, Math.min(280, Math.floor(Math.max(400, dashboardScroll.height - 96) / Math.min(2, Math.max(1, dashboardRoot.workspaceGroups.length)))))
                                    readonly property int tileHeight: dashboardRoot.workspaceGroups.length <= 1 ? singleWsHeight : multiWsHeight
                                    Layout.fillWidth: true
                                    spacing: 8
                                    RowLayout {
                                        objectName: "dashboardWorkspace-" + wsSection.wsGroup.workspaceID
                                        Layout.fillWidth: true
                                        spacing: 8
                                        Rectangle {
                                            visible: !!(wsSection.wsGroup.workspaceTint && wsSection.wsGroup.workspaceTint.length > 0)
                                            width: 4
                                            Layout.preferredHeight: 16
                                            radius: 2
                                            color: (wsSection.wsGroup.workspaceTint && wsSection.wsGroup.workspaceTint.length > 0) ? wsSection.wsGroup.workspaceTint : "transparent"
                                        }
                                        Label {
                                            objectName: "dashboardWorkspaceTitle-" + wsSection.wsGroup.workspaceID
                                            textFormat: Text.PlainText
                                            text: (wsSection.wsGroup.workspaceFlagged ? "⚑ " : "") + wsSection.wsGroup.workspaceName
                                            font.bold: true
                                            font.pixelSize: 13
                                            color: app.textColor
                                        }
                                        Label {
                                            text: (wsSection.wsGroup.shells === 1 ? "1 shell" : wsSection.wsGroup.shells + " shells") + (wsSection.wsGroup.panels > 0 ? " · " + (wsSection.wsGroup.panels === 1 ? "1 panel" : wsSection.wsGroup.panels + " panels") : "")
                                            font.pixelSize: 11
                                            color: app.mutedColor
                                        }
                                        Rectangle {
                                            Layout.fillWidth: true
                                            Layout.preferredHeight: 1
                                            color: (wsSection.wsGroup.workspaceTint && wsSection.wsGroup.workspaceTint.length > 0) ? wsSection.wsGroup.workspaceTint : app.borderColor
                                            opacity: (wsSection.wsGroup.workspaceTint && wsSection.wsGroup.workspaceTint.length > 0) ? 0.45 : 1.0
                                        }
                                    }
                                    GridLayout {
                                        Layout.fillWidth: true
                                        columns: wsSection.cardCols
                                        rowSpacing: 10
                                        columnSpacing: 10
                                        Repeater {
                                            model: wsItemsModel
                                            delegate: Rectangle {
                                                id: dashTile
                                                required property string itemId
                                                readonly property var modelData: wsSection.itemById(itemId)
                                                readonly property bool isPanel: !!modelData.parentID
                                                objectName: "dashboardTile-" + modelData.id
                                                Layout.fillWidth: true
                                                Layout.minimumWidth: 0
                                                Layout.preferredWidth: 0
                                                Layout.preferredHeight: wsSection.tileHeight
                                                color: tileMouse.containsMouse ? app.cardHoverColor : app.cardColor
                                                border.color: modelData.active ? app.brandColor : (tileMouse.containsMouse ? "#5b799e" : app.borderColor)
                                                border.width: modelData.active ? 2 : 1
                                                radius: 5
                                                Rectangle {
                                                    visible: !!(dashTile.modelData.workspaceTint && dashTile.modelData.workspaceTint.length > 0)
                                                    anchors.top: parent.top
                                                    anchors.bottom: parent.bottom
                                                    anchors.left: parent.left
                                                    anchors.topMargin: dashTile.border.width
                                                    anchors.bottomMargin: dashTile.border.width
                                                    anchors.leftMargin: dashTile.border.width
                                                    width: 3
                                                    radius: 2
                                                    color: (dashTile.modelData.workspaceTint && dashTile.modelData.workspaceTint.length > 0) ? dashTile.modelData.workspaceTint : "transparent"
                                                    z: 2
                                                }
                                                RowLayout {
                                                    id: tileHeader
                                                    anchors.top: parent.top; anchors.left: parent.left; anchors.right: parent.right
                                                    anchors.topMargin: 5; anchors.leftMargin: 10; anchors.rightMargin: 5; spacing: 6
                                                    z: 2
                                                    Label {
                                                        textFormat: Text.PlainText
                                                        text: (dashTile.modelData.flagged ? "⚑ " : "") + app.statusGlyph(dashTile.modelData) + " " + dashTile.modelData.name
                                                        color: app.statusColor(dashTile.modelData)
                                                        elide: Text.ElideRight
                                                        Layout.minimumWidth: 32
                                                        Layout.fillWidth: true
                                                    }
                                                    Rectangle {
                                                        objectName: "dashboardKindBadge-" + dashTile.modelData.id
                                                        radius: 3
                                                        color: dashTile.isPanel ? (app.isLight ? "#e8f0fe" : "#1f3049") : (app.isLight ? "#e6f6ef" : "#18332b")
                                                        border.color: dashTile.isPanel ? (app.isLight ? "#93c5fd" : "#4b79b8") : (app.isLight ? "#6ee7b7" : "#3a8f6f")
                                                        border.width: 1
                                                        implicitWidth: Math.min(kindLabel.implicitWidth, 90) + 10
                                                        implicitHeight: 18
                                                        Label {
                                                            id: kindLabel
                                                            objectName: "dashboardKindText-" + dashTile.modelData.id
                                                            textFormat: Text.PlainText
                                                            anchors.left: parent.left
                                                            anchors.right: parent.right
                                                            anchors.leftMargin: 5
                                                            anchors.rightMargin: 5
                                                            anchors.verticalCenter: parent.verticalCenter
                                                            text: dashTile.isPanel ? ("PANEL" + (dashTile.modelData.parentName ? " · " + dashTile.modelData.parentName : "")) : "SHELL"
                                                            font.pixelSize: 9
                                                            font.bold: true
                                                            elide: Text.ElideRight
                                                            color: dashTile.isPanel ? (app.isLight ? "#1d4ed8" : "#8ab8ff") : (app.isLight ? "#0f766e" : "#6ed6b0")
                                                        }
                                                    }
                                                    Label {
                                                        visible: !!dashTile.modelData.active
                                                        text: "ACTIVE"
                                                        font.pixelSize: 10
                                                        font.bold: true
                                                        color: app.brandColor
                                                    }
                                                    ToolButton {
                                                        objectName: "dashboardClose-" + dashTile.modelData.id
                                                        text: "×"
                                                        font.pixelSize: 14
                                                        focusPolicy: Qt.NoFocus
                                                        padding: 2
                                                        implicitWidth: 24
                                                        implicitHeight: 24
                                                        palette.buttonText: hovered ? "#ff8b8b" : app.mutedColor
                                                        ToolTip.visible: hovered
                                                        ToolTip.text: dashTile.isPanel ? "Close panel" : "Close session"
                                                        onClicked: app.requestCloseSession(dashTile.modelData, dashTile.modelData.id)
                                                    }
                                                }
                                                SessionView {
                                                    anchors.top: tileHeader.bottom; anchors.bottom: parent.bottom
                                                    anchors.left: parent.left; anchors.right: parent.right; anchors.margins: 5
                                                    session: dashTile.modelData; viewOnly: true; overlayOwner: app; z: 0
                                                }
                                                MouseArea {
                                                    id: tileMouse
                                                    objectName: "dashboardSelect-" + dashTile.modelData.id
                                                    anchors.fill: parent
                                                    z: 1
                                                    hoverEnabled: true
                                                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                                                    cursorShape: Qt.PointingHandCursor
                                                    onClicked: function(mouse) {
                                                        if (mouse.button === Qt.RightButton) {
                                                            app.openSessionMenu(dashTile.modelData, dashTile.modelData.workspaceID || "", tileMouse, mouse.x, mouse.y)
                                                        } else {
                                                            app.selectSession(dashTile.modelData.id)
                                                        }
                                                    }
                                                }
                                            }
                                        }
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
        textFormat: Text.PlainText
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
            objectName: "layoutMenuResetSizes"
            text: "Reset panel sizes"
            enabled: app.hasCustomSwarmLayout(app.currentRootSession.id, app.swarmLayouts)
            onTriggered: app.resetSwarmLayout(app.currentRootSession.id)
        }
        MenuItem {
            objectName: "layoutMenuUnhideAll"
            text: "Show hidden panels"
            enabled: app.hasHiddenCompanions(app.currentRootSession, app.swarmHidden)
            onTriggered: app.unhideAllTiles(app.currentRootSession)
        }
        MenuSeparator {}
        MenuItem {
            objectName: "layoutMenuTitleMode"
            text: app.titleMode === "name-only" ? "Title chips: Name only (switch to Smart)" : "Title chips: Smart (switch to Name only)"
            onTriggered: app.titleMode = (app.titleMode === "name-only" ? "smart" : "name-only")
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
        property bool isNameLocked: false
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
                if (app.swarmModeFor(rId, app.swarmModes) === "solo") app.setSwarmMode(rId, app.lastMultiPanelSwarmMode || "main-stack")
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
                if (app.swarmModeFor(rId, app.swarmModes) === "solo") app.setSwarmMode(rId, app.lastMultiPanelSwarmMode || "main-stack")
                controller.command("session.select", {}, sessionMenu.sessionId)
            }
        }
        Menu {
            id: sessionSwarmLayoutMenu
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
            text: sessionMenu.isNameLocked ? "Rename… (locked)" : "Rename…"
            onTriggered: renameDialog.openFor("session.rename", sessionMenu.sessionId, "Rename session", sessionMenu.sessionName)
        }
        MenuItem {
            objectName: "sessionMenuUnlockName"
            text: "Unlock name"
            visible: sessionMenu.isNameLocked
            height: visible ? implicitHeight : 0
            onTriggered: controller.command("session.rename", {name: sessionMenu.sessionName, source: "gui", lock: false}, sessionMenu.sessionId)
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
            onTriggered: app.requestCloseSession(null, sessionMenu.sessionId)
        }
    }
    Menu {
        id: externalPeerMenu
        objectName: "externalPeerMenu"
        property string peerId: ""
        property string peerName: ""
        MenuItem {
            objectName: "externalPeerDisconnect"
            text: "Disconnect external peer"
            onTriggered: if (externalPeerMenu.peerId) controller.command("peer", {action: "leave", peerID: externalPeerMenu.peerId})
        }
    }
    Dialog {
        id: closeUnreadDialog
        objectName: "closeUnreadDialog"
        anchors.centerIn: parent
        modal: true
        title: "Unread inbox messages"
        property string targetId: ""
        property string sessionName: ""
        property int unreadCount: 0
        function openFor(targetId, sessionName, unreadCount) {
            closeUnreadDialog.targetId = targetId
            closeUnreadDialog.sessionName = sessionName
            closeUnreadDialog.unreadCount = unreadCount
            closeUnreadDialog.open()
        }
        standardButtons: Dialog.Cancel
        footer: DialogButtonBox {
            Button {
                text: "Cancel"
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
            Button {
                objectName: "closeUnreadConfirmButton"
                text: "Discard & Close"
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
        }
        Label {
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            width: 340
            text: "\"" + closeUnreadDialog.sessionName + "\" has " + closeUnreadDialog.unreadCount +
                  " unread inbox message(s). Close anyway and discard unread messages?"
        }
        onAccepted: {
            if (closeUnreadDialog.targetId) {
                controller.command("session.close", {guardUnread: true, force: true}, closeUnreadDialog.targetId)
            }
        }
        onClosed: Qt.callLater(app.focusTerminal)
    }
    Dialog {
        id: workspaceDialog; anchors.centerIn: parent; title: "New workspace"; modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: Qt.callLater(function() { workspaceName.forceActiveFocus() })
        onClosed: Qt.callLater(app.focusTerminal)
        TextField { id: workspaceName; placeholderText: "Workspace name"; focus: true; onAccepted: workspaceDialog.accept() }
        onAccepted: { const clean = workspaceName.text.replace(/[\x00-\x1f\x7f]+/g, " ").trim(); if (clean) controller.command("workspace.new", {name: clean}); workspaceName.clear() }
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
            const clean = renameInput.text.replace(/[\x00-\x1f\x7f]+/g, " ").trim()
            if (clean && renameDialog.commandName && renameDialog.targetId) {
                const payload = renameDialog.commandName === "session.rename"
                    ? {name: clean, source: "gui"}
                    : {name: clean}
                controller.command(renameDialog.commandName, payload, renameDialog.targetId)
            }
        }
        onClosed: Qt.callLater(app.focusTerminal)
    }
    Dialog {
        id: aboutDialog
        objectName: "aboutDialog"
        anchors.centerIn: parent
        width: Math.min(480, app.width - 60)
        title: "About Shellstead"
        modal: true
        focus: true
        standardButtons: Dialog.Ok
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        onOpened: Qt.callLater(function() { aboutDialog.forceActiveFocus() })
        onClosed: Qt.callLater(app.focusTerminal)
        contentItem: ColumnLayout {
            spacing: 12
            RowLayout {
                spacing: 12
                Image {
                    source: "qrc:/packaging/linux/io.github.vladush.Shellstead.svg"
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
                    Label { textFormat: Text.PlainText; text: controller.windowName || "shellstead"; color: app.textColor; font.pixelSize: 12; elide: Text.ElideRight; Layout.fillWidth: true }
                    Label { text: "Active"; color: app.mutedColor; font.pixelSize: 12 }
                    Label { textFormat: Text.PlainText; text: app.workspaceSummary(); color: app.textColor; font.pixelSize: 12; wrapMode: Text.Wrap; Layout.fillWidth: true }
                    Label { text: "Platform"; color: app.mutedColor; font.pixelSize: 12 }
                    Label { textFormat: Text.PlainText; text: Qt.platform.pluginName || Qt.platform.os; color: app.textColor; font.pixelSize: 12; Layout.fillWidth: true }
                    Label { text: "Renderer"; color: app.mutedColor; font.pixelSize: 12 }
                    Label { text: "Ghostty VT · Qt Quick QRhi"; color: app.textColor; font.pixelSize: 12; Layout.fillWidth: true }
                    Label { text: "WebEngine"; color: app.mutedColor; font.pixelSize: 12 }
                    Label {
                        objectName: "aboutWebEngineLabel"
                        textFormat: Text.PlainText
                        text: controller.webengineStatus
                        color: controller.webengineAvailable
                            ? (controller.webengineVersionMismatch ? (app.isLight ? "#b45309" : "#f5b861") : app.textColor)
                            : (controller.webengineFailed ? (app.isLight ? "#b45309" : "#f5b861") : app.mutedColor)
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                        Layout.fillWidth: true
                    }
                }
            }
            Label {
                objectName: "aboutAuthorLabel"
                text: "© 2026 Vladimir Orlinski · MIT License"
                font.pixelSize: 12
                color: app.mutedColor
                Layout.fillWidth: true
            }
        }
    }
    Dialog {
        id: prompt; objectName: "remotePrompt"; anchors.centerIn: parent; width: Math.min(620, app.width - 60); modal: true
        focus: true
        contentHeight: Math.min(prompt.job && prompt.job.kind === "pick" ? 380 : 160, Math.max(140, app.height - 100))
        closePolicy: Popup.CloseOnEscape
        property var job: controller.dialogs.length ? controller.dialogs[0] : null
        property var config: job ? job.args : ({})
        property string shownJob: ""
        property int selectedIndex: 0
        readonly property var filteredItems: {
            if (!prompt.job || prompt.job.kind !== "pick") return []
            const items = prompt.config.items || []
            const needle = query.text.toLowerCase()
            const out = []
            for (let k = 0; k < items.length; ++k) {
                const item = items[k]
                if (!item) continue
                const hay = (item.label ? String(item.label) : "").toLowerCase()
                let j = 0
                for (let i = 0; i < hay.length && j < needle.length; ++i) if (hay[i] === needle[j]) ++j
                if (j === needle.length) out.push(item)
            }
            return out
        }
        title: job && job.kind === "pick" ? (config.prompt || "Choose an item") : (config.title || "Question")
        onJobChanged: {
            if (job && job.id !== shownJob) {
                shownJob = job.id; selectedIndex = 0; query.text = job.args.query || ""; input.text = job.args.value || ""; open()
                if (job.kind === "pick") query.forceActiveFocus(); else if (job.args.input) input.forceActiveFocus(); else prompt.forceActiveFocus()
            } else if (!job) {
                // This branch also runs when nothing was shown: the binding of job
                // is evaluated again on every state change. Only a prompt that was
                // shown gives the focus back.
                const wasShown = shownJob !== ""
                shownJob = ""; selectedIndex = 0; close()
                // After Escape the dialog is closed already, so close() gives no
                // second onClosed. The refocus there ran while the job was still in
                // controller.dialogs and was refused; this one runs after it is gone.
                if (wasShown) Qt.callLater(app.focusTerminal)
            }
        }
        onRejected: if (job) controller.answer(job.id, "", "", true)
        onClosed: Qt.callLater(app.focusTerminal)
        contentItem: ColumnLayout {
            id: promptLayout
            spacing: 14
            Label { visible: !!prompt.config.message; textFormat: Text.PlainText; text: prompt.config.message || ""; wrapMode: Text.Wrap; Layout.fillWidth: true }
            TextField {
                id: query; objectName: "remoteQuery"; visible: prompt.job && prompt.job.kind === "pick"; placeholderText: "Filter choices…"; Layout.fillWidth: true
                onTextChanged: prompt.selectedIndex = 0
                Keys.onUpPressed: event => {
                    if (prompt.filteredItems.length > 0) prompt.selectedIndex = Math.max(0, prompt.selectedIndex - 1)
                    event.accepted = true
                }
                Keys.onDownPressed: event => {
                    if (prompt.filteredItems.length > 0) prompt.selectedIndex = Math.min(prompt.filteredItems.length - 1, prompt.selectedIndex + 1)
                    event.accepted = true
                }
                Keys.onReturnPressed: event => {
                    if (prompt.filteredItems.length > 0 && prompt.selectedIndex >= 0 && prompt.selectedIndex < prompt.filteredItems.length) {
                        controller.answer(prompt.job.id, prompt.filteredItems[prompt.selectedIndex].id, "")
                        event.accepted = true
                    } else if (prompt.config.allowCustom && query.text.length > 0) {
                        controller.answer(prompt.job.id, "", query.text)
                        event.accepted = true
                    }
                }
                Keys.onEnterPressed: event => {
                    if (prompt.filteredItems.length > 0 && prompt.selectedIndex >= 0 && prompt.selectedIndex < prompt.filteredItems.length) {
                        controller.answer(prompt.job.id, prompt.filteredItems[prompt.selectedIndex].id, "")
                        event.accepted = true
                    } else if (prompt.config.allowCustom && query.text.length > 0) {
                        controller.answer(prompt.job.id, "", query.text)
                        event.accepted = true
                    }
                }
            }
            ListView {
                id: pickList
                objectName: "pickList"
                visible: prompt.job && prompt.job.kind === "pick"
                clip: true
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: prompt.width - 40
                Layout.preferredHeight: visible ? Math.min(300, Math.max(120, app.height - 190)) : 0
                implicitWidth: prompt.width - 40
                implicitHeight: visible ? Math.min(300, Math.max(120, app.height - 190)) : 0
                model: prompt.filteredItems
                currentIndex: prompt.selectedIndex
                highlightMoveDuration: 0
                ScrollBar.vertical: ScrollBar {}
                onCurrentIndexChanged: if (currentIndex >= 0 && currentIndex < count) positionViewAtIndex(currentIndex, ListView.Contain)
                onCountChanged: if (prompt.selectedIndex >= 0 && prompt.selectedIndex < count) positionViewAtIndex(prompt.selectedIndex, ListView.Contain)
                delegate: ItemDelegate {
                    required property var modelData
                    required property int index
                    width: pickList.width
                    objectName: "pick-" + (modelData && modelData.id ? modelData.id : "")
                    highlighted: index === prompt.selectedIndex
                    text: (modelData && modelData.label ? String(modelData.label) : "") +
                          (modelData && modelData.subtitle ? "  ·  " + String(modelData.subtitle) : "")
                    onClicked: if (prompt.job && modelData) controller.answer(prompt.job.id, modelData.id, "")
                }
            }
            ScrollView {
                visible: !!prompt.config.input; Layout.fillWidth: true; Layout.preferredHeight: prompt.config.input === "multiline" ? 140 : 55
                implicitHeight: visible ? (prompt.config.input === "multiline" ? 140 : 55) : 0
                TextArea {
                    id: input; objectName: "remoteInput"; placeholderText: prompt.config.placeholder || ""; wrapMode: TextEdit.Wrap
                    Keys.onPressed: event => {
                        if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && !(event.modifiers & Qt.ShiftModifier) && prompt.config.input !== "multiline") {
                            const buttons = prompt.config.buttons || []
                            if (prompt.job && prompt.job.kind === "ask" && buttons.length > 0) {
                                controller.answer(prompt.job.id, buttons[0].id, input.text)
                                event.accepted = true
                            }
                        }
                    }
                }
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
    QuickVisor {
        id: quickWindow
        isLight: app.isLight
        bgColor: app.bgColor
        chromeColor: app.chromeColor
        borderColor: app.borderColor
        brandColor: app.brandColor
        mutedColor: app.mutedColor
        onOpenMainWindowRequested: controller.requestWindowActivation()
    }
}
