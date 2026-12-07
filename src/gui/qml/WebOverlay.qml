import QtQuick
import QtWebEngine

WebEngineView {
    objectName: "webOverlay"
    property string format: ""
    property string content: ""
    property bool refreshQueued: false
    property bool allowInitialHtmlLoad: false
    profile: WebEngineProfile {
        offTheRecord: true
        httpCacheType: WebEngineProfile.MemoryHttpCache
        persistentCookiesPolicy: WebEngineProfile.NoPersistentCookies
    }
    function isHttpUrl(value) {
        const lower = (value || "").trim().toLowerCase()
        return lower.startsWith("http://") || lower.startsWith("https://")
    }
    function scheduleRefresh() {
        if (refreshQueued) return
        refreshQueued = true
        Qt.callLater(refresh)
    }
    function refresh() {
        refreshQueued = false
        if (format === "html") {
            allowInitialHtmlLoad = true
            loadHtml(content)
        } else if (format === "url") {
            allowInitialHtmlLoad = false
            url = isHttpUrl(content) ? content.trim() : "about:blank"
        } else {
            allowInitialHtmlLoad = false
            url = "about:blank"
        }
    }
    onFormatChanged: scheduleRefresh()
    onContentChanged: scheduleRefresh()
    settings.localContentCanAccessFileUrls: false
    settings.localContentCanAccessRemoteUrls: false
    settings.javascriptCanAccessClipboard: false
    settings.javascriptCanOpenWindows: false
    onNewWindowRequested: function(request) { }
    onFileDialogRequested: function(request) { request.reject() }
    onPermissionRequested: function(permission) { permission.deny() }
    onNavigationRequested: function(request) {
        const lower = request.url.toString().toLowerCase()
        if (format === "url") {
            if (!isHttpUrl(lower)) request.action = WebEngineNavigationRequest.IgnoreRequest
            return
        }
        if (format === "html") {
            if (allowInitialHtmlLoad && (lower === "about:blank" || lower.startsWith("data:text/html"))) {
                if (request.isMainFrame) allowInitialHtmlLoad = false
                return
            }
            request.action = WebEngineNavigationRequest.IgnoreRequest
            return
        }
        if (lower !== "about:blank") request.action = WebEngineNavigationRequest.IgnoreRequest
    }
}
