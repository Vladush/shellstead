import QtQuick
import QtWebEngine

WebEngineView {
    objectName: "webOverlay"
    property string format: ""
    property string content: ""
    property bool refreshQueued: false
    function scheduleRefresh() {
        if (refreshQueued) return
        refreshQueued = true
        Qt.callLater(refresh)
    }
    function refresh() {
        refreshQueued = false
        if (format === "html") loadHtml(content)
        else if (format === "url") url = content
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
        if (request.url.toString().startsWith("file:")) request.action = WebEngineNavigationRequest.IgnoreRequest
    }
}
