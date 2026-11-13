import QtQuick
import QtWebEngine

WebEngineView {
    objectName: "webOverlay"
    property string format: ""
    property string content: ""
    function refresh() {
        if (format === "html") loadHtml(content)
        else if (format === "url") url = content
    }
    onFormatChanged: refresh()
    onContentChanged: refresh()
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
