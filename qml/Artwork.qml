import QtQuick
import QtQuick.Effects

Item {
    id: root
    property real radius: 8
    property string source: ""
    readonly property bool software: GraphicsInfo.api === GraphicsInfo.Software
    readonly property string displayedSource: software ? (fallback.item?.displayedSource || "") : front ? front.requestedSource : ""
    property Image front: null
    property bool initialized: false
    function isImageLoaded(url) { if (software) return !!fallback.item && fallback.item.isImageLoaded(sizedUrl(url)); return !!front && front.requestedSource === url && front.status === Image.Ready }
    function isImageLoading(url) { if (software) return !!fallback.item && fallback.item.isImageLoading(sizedUrl(url)); return [first, second].some(i => i.requestedSource === url && i.status === Image.Loading) }
    function sizedUrl(url) {
        const pixels = Math.ceil(Math.max(width, height) * Screen.devicePixelRatio)
        const size = pixels <= 100 ? "large" : pixels <= 300 ? "t300x300" : "t500x500"
        return url.replace(/-(large|t300x300|t500x500)\./, "-" + size + ".")
    }
    function requestSource() {
        if (!initialized || software) return
        if (!source) {
            front = null; first.source = ""; second.source = ""
            first.requestedSource = ""; second.requestedSource = ""
            return
        }
        if (front && front.requestedSource === source && String(front.source) === sizedUrl(source)) return
        const next = front === first ? second : first
        next.requestedSource = source
        next.source = sizedUrl(source)
        accept(next)
    }
    function accept(image) {
        if (image.requestedSource !== source || image.status !== Image.Ready) return
        const previous = front
        front = image
        if (previous && previous !== image) { previous.source = ""; previous.requestedSource = "" }
    }
    onSourceChanged: requestSource()
    // Bucket changes alter the download size; resizing within a bucket only
    // changes the bounded decoded texture, with no polling timer or Canvas upload.
    readonly property string desiredUrl: sizedUrl(source)
    onDesiredUrlChanged: requestSource()
    Component.onCompleted: { initialized = true; requestSource() }
    Rectangle { anchors.fill: parent; radius: root.radius; color: "#e9e7e9" }
    Item {
        anchors.fill: parent
        visible: !root.software
        layer.enabled: root.radius > 0 && GraphicsInfo.api !== GraphicsInfo.Software
        layer.effect: MultiEffect { maskEnabled: true; maskSource: mask }
        Image {
            id: first
            property string requestedSource: ""
            anchors.fill: parent; asynchronous: true; visible: root.front === first
            sourceSize.width: Math.max(1, Math.ceil(width * Screen.devicePixelRatio))
            sourceSize.height: Math.max(1, Math.ceil(height * Screen.devicePixelRatio))
            fillMode: Image.PreserveAspectCrop
            onStatusChanged: root.accept(first)
        }
        Image {
            id: second
            property string requestedSource: ""
            anchors.fill: parent; asynchronous: true; visible: root.front === second
            sourceSize.width: Math.max(1, Math.ceil(width * Screen.devicePixelRatio))
            sourceSize.height: Math.max(1, Math.ceil(height * Screen.devicePixelRatio))
            fillMode: Image.PreserveAspectCrop
            onStatusChanged: root.accept(second)
        }
    }
    Item {
        id: mask; anchors.fill: parent; visible: false; layer.enabled: true
        Rectangle { anchors.fill: parent; radius: root.radius; color: "white" }
    }
    // Qt's software scene graph cannot render effect masks. Preserve rounded
    // artwork there; adaptive CDN sizing still bounds the decoded image.
    Loader {
        id: fallback
        anchors.fill: parent
        active: root.software
        sourceComponent: Component {
            Canvas {
                    property real radius: root.radius
                    onRadiusChanged: requestPaint()
                    onHeightChanged: requestPaint()
                    property string source: root.desiredUrl
                    property string displayedSource: ""
                    property var requestedSources: []
                    function requestSource(url) {
                        if (!available || !url || requestedSources.indexOf(url) !== -1) return
                        requestedSources = requestedSources.concat([url])
                        loadImage(url)
                        imageLoadPoll.start()
                    }
                    function releaseUnusedSources() {
                        const keep = [source, displayedSource]
                        const remaining = []
                        for (const url of requestedSources) {
                            if (keep.indexOf(url) !== -1 || isImageLoading(url)) {
                                remaining.push(url)
                            } else {
                                if (isImageLoaded(url)) unloadImage(url)
                            }
                        }
                        requestedSources = remaining
                    }
                    onSourceChanged: {
                        if (source) {
                            if (isImageLoaded(source)) displayedSource = source
                            else requestSource(source)
                        } else {
                            displayedSource = ""
                        }
                        releaseUnusedSources()
                        requestPaint()
                    }
                    onAvailableChanged: if (available && source && !isImageLoaded(source)) requestSource(source)
                    onImageLoaded: {
                        if (source && isImageLoaded(source)) displayedSource = source
                        releaseUnusedSources()
                        requestPaint()
                    }
                    onWidthChanged: requestPaint()
                    Timer {
                        id: imageLoadPoll
                        interval: 50
                        repeat: true
                        running: false
                        onTriggered: {
                            if (source && isImageLoaded(source)) displayedSource = source
                            releaseUnusedSources()
                            if (!source || !isImageLoading(source)) stop()
                            requestPaint()
                        }
                    }
                    Component.onDestruction: {
                        for (const url of requestedSources)
                            if (isImageLoaded(url)) unloadImage(url)
                    }
                    onPaint: {
                        const c = getContext("2d"); c.reset(); c.beginPath()
                        const r = Math.min(radius, width / 2, height / 2)
                        c.moveTo(r,0); c.lineTo(width-r,0); c.quadraticCurveTo(width,0,width,r)
                        c.lineTo(width,height-r); c.quadraticCurveTo(width,height,width-r,height)
                        c.lineTo(r,height); c.quadraticCurveTo(0,height,0,height-r)
                        c.lineTo(0,r); c.quadraticCurveTo(0,0,r,0); c.closePath(); c.clip()
                        c.fillStyle = "#e9e7e9"; c.fillRect(0,0,width,height)
                        if (displayedSource && isImageLoaded(displayedSource)) c.drawImage(displayedSource,0,0,width,height)
                    }
            }
        }
    }
}
