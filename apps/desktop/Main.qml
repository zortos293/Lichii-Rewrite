pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts

Window {
    id: window
    width: 1100
    height: 700
    minimumWidth: 740
    minimumHeight: 500
    visible: true
    color: "#17171c"
    title: Application.name

    property url folder
    property string fault: ""
    property string phase: "idle"
    property string status: ""
    property string problem: ""
    property var recorded: ({})
    property var games: []
    property string scanError: ""
    property bool scanning: false
    property bool closePending: false
    readonly property bool busy: phase !== "idle"
    readonly property bool compact: width < 940 || height < 620
    readonly property int gap: compact ? 16 : 28
    readonly property var game: library.model[library.currentIndex] ?? null

    function launch() {
        if (!game || busy || preferences.visible)
            return
        phase = "starting"
        problem = ""
        status = "Starting test…"
        recorded = ({})
        desktop.start(game.path, fault)
        fault = ""
    }

    function stop() {
        if (!busy || phase === "stopping")
            return
        phase = "stopping"
        status = "Stopping test…"
        desktop.stop()
    }

    function browse() {
        if (scanning)
            return
        scanning = true
        games = []
        problem = ""
        status = ""
        search.clear()
        desktop.scan(folder)
    }

    onClosing: close => {
        if (busy || preferences.saving) {
            close.accepted = false
            closePending = true
            stop()
        }
    }
    Component.onCompleted: browse()

    Desktop {
        id: desktop
        onScanned: (games, error) => {
            window.scanning = false
            window.scanError = error
            window.games = games
            library.currentIndex = games.length ? 0 : -1
            if (!preferences.visible)
                library.forceActiveFocus()
        }
        onRunning: {
            if (window.phase === "starting") {
                window.phase = "running"
                window.status = "Test running  ·  Synthetic frames"
            }
        }
        onFinished: (error, recorded) => {
            window.phase = "idle"
            window.problem = error
            window.recorded = recorded
            const count = Object.keys(recorded).length
            window.status = count ? `Stopped  ·  ${count} override${count === 1 ? "" : "s"} recorded` : "Test stopped"
            if (window.closePending && !preferences.saving)
                window.close()
            else if (!preferences.visible)
                library.forceActiveFocus()
        }
    }

    FolderDialog {
        id: picker
        title: "Choose a folder of synthetic .bin files"
        onAccepted: {
            window.folder = selectedFolder
            window.browse()
        }
    }

    Shortcut {
        sequence: "Ctrl+F"
        onActivated: {
            if (preferences.visible)
                preferences.find()
            else if (!window.busy)
                search.forceActiveFocus()
        }
    }
    Shortcut {
        sequence: "Ctrl+,"
        enabled: !preferences.saving
        onActivated: preferences.open("", "")
    }
    Shortcut {
        sequence: "Escape"
        onActivated: {
            if (preferences.visible)
                preferences.leave()
            else if (window.busy)
                window.stop()
            else {
                search.clear()
                library.forceActiveFocus()
            }
        }
    }
    Shortcut {
        sequence: "Ctrl+O"
        enabled: !preferences.visible && !window.busy && !window.scanning
        onActivated: picker.open()
    }
    Shortcut {
        sequence: "F5"
        enabled: !preferences.visible && !window.busy
        onActivated: window.browse()
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: window.gap
        spacing: window.gap

        RowLayout {
            spacing: 12
            Rectangle {
                implicitWidth: 28
                implicitHeight: 28
                radius: 14
                color: "#ff907f"
                Rectangle {
                    x: 14
                    y: -5
                    width: 16
                    height: 8
                    radius: 4
                    rotation: -28
                    color: "#a6e8c5"
                }
            }
            Text {
                objectName: "version"
                Layout.fillWidth: true
                text: `${Application.name} ${Application.version}`
                elide: Text.ElideRight
                color: "#f7f5f8"
                font.pixelSize: 19
                font.weight: Font.Bold
            }
            Text {
                text: "Fake core   /   No game emulation"
                color: "#c5c2ce"
                font.pixelSize: 14
            }
            ActionButton {
                objectName: "globalSettings"
                text: preferences.visible ? "Back to library" : "Settings"
                enabled: !preferences.saving
                onClicked: preferences.visible ? preferences.leave() : preferences.open("", "")
            }
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 1
            color: "#33333c"
        }

        Preferences {
            id: preferences
            objectName: "preferences"
            visible: false
            backend: desktop
            gap: window.gap
            Layout.fillWidth: true
            Layout.fillHeight: true
            onSavingChanged: {
                if (window.closePending && !saving) {
                    if (error)
                        window.closePending = false
                    else if (!window.busy)
                        window.close()
                }
            }
            onVisibleChanged: {
                if (!visible)
                    library.forceActiveFocus()
            }
        }

        RowLayout {
            visible: !preferences.visible
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: window.gap

            ColumnLayout {
                Layout.fillWidth: false
                Layout.preferredWidth: Math.round(window.width * 0.32)
                Layout.minimumWidth: 262
                Layout.fillHeight: true
                spacing: 14
                RowLayout {
                    Text {
                        text: "Library"
                        color: "#f7f5f8"
                        font.pixelSize: 24
                        font.weight: Font.Bold
                    }
                    Text {
                        text: library.count
                        elide: Text.ElideRight
                        color: "#aaa8b9"
                        font.pixelSize: 16
                        Layout.fillWidth: true
                    }
                    ActionButton {
                        text: "Open folder"
                        enabled: !window.busy && !window.scanning
                        onClicked: picker.open()
                    }
                }
                SearchBox {
                    id: search
                    objectName: "search"
                    enabled: !window.busy
                    Layout.fillWidth: true
                    placeholderText: "Search library     Ctrl+F"
                    onTextChanged: library.currentIndex = 0
                    Keys.onDownPressed: library.forceActiveFocus()
                    onAccepted: window.launch()
                }
                ListView {
                    id: library
                    objectName: "library"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 6
                    clip: true
                    activeFocusOnTab: true
                    enabled: !window.busy
                    keyNavigationEnabled: !window.busy
                    model: window.games.filter(item => item.name.toLowerCase().includes(search.text.toLowerCase()))
                    Keys.onReturnPressed: window.launch()
                    Keys.onEnterPressed: window.launch()
                    onCurrentIndexChanged: {
                        if (!window.busy) {
                            window.status = ""
                            window.problem = ""
                        }
                    }
                    ScrollBar.vertical: ScrollBar {}
                    delegate: Rectangle {
                        id: row
                        required property var modelData
                        required property int index
                        readonly property bool selected: ListView.isCurrentItem
                        width: library.width - 10
                        height: window.compact ? 58 : 66
                        radius: 10
                        color: selected ? "#412b32" : mouse.containsMouse ? "#24242b" : "transparent"
                        border.color: selected && library.activeFocus ? "#ff907f" : "transparent"
                        RowLayout {
                            anchors.fill: parent
                            anchors.margins: 10
                            spacing: 12
                            Landscape {
                                variation: row.modelData.art
                                Layout.preferredWidth: parent.height
                                Layout.fillHeight: true
                            }
                            Text {
                                Layout.fillWidth: true
                                text: row.modelData.name
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                color: row.selected ? "#ffb4a6" : "#f2f1f4"
                                font.pixelSize: 15
                                font.weight: Font.DemiBold
                            }
                        }
                        MouseArea {
                            id: mouse
                            anchors.fill: parent
                            hoverEnabled: true
                            onClicked: {
                                library.currentIndex = row.index
                                library.forceActiveFocus()
                            }
                            onDoubleClicked: window.launch()
                        }
                    }
                }
            }

            Rectangle {
                objectName: "detail"
                Layout.fillWidth: true
                Layout.fillHeight: true
                color: "#212128"
                radius: 16
                Text {
                    visible: !window.game
                    anchors.centerIn: parent
                    width: parent.width - 40
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    color: "#ccc9d6"
                    font.pixelSize: 17
                    text: window.scanning ? "Reading folder…" : window.scanError || (window.games.length ? "No matching files" : "Choose a folder with synthetic .bin files.")
                }
                ColumnLayout {
                    visible: !!window.game
                    anchors.fill: parent
                    anchors.margins: window.gap
                    spacing: window.compact ? 9 : 14
                    Landscape {
                        variation: window.game?.art ?? 0
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                    }
                    Text {
                        text: "TEST FILE    /    BIN    /    " + (window.game?.size ?? "")
                        font.pixelSize: 12
                        font.letterSpacing: 1.5
                        font.weight: Font.DemiBold
                        color: "#ffab9c"
                    }
                    Text {
                        Layout.fillWidth: true
                        text: window.game?.name ?? ""
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                        font.pixelSize: window.compact ? 28 : 38
                        font.weight: Font.Bold
                        color: "#faf8fb"
                    }
                    Text {
                        Layout.fillWidth: true
                        text: window.game?.path ?? ""
                        textFormat: Text.PlainText
                        elide: Text.ElideMiddle
                        color: "#aaa9ba"
                        font.pixelSize: 14
                    }
                    Text {
                        Layout.fillWidth: true
                        text: window.problem || window.status || "Ready to test"
                        textFormat: Text.PlainText
                        wrapMode: Text.WrapAnywhere
                        color: window.problem ? "#ffab9c" : "#a6e8c5"
                        font.pixelSize: 15
                    }
                    RowLayout {
                        spacing: 12
                        ActionButton {
                            objectName: "launch"
                            primary: true
                            text: window.busy ? "Stop test" : window.problem ? "Try again" : "Start test"
                            enabled: window.phase !== "stopping"
                            Layout.fillWidth: true
                            implicitHeight: 46
                            onClicked: window.busy ? window.stop() : window.launch()
                        }
                        ActionButton {
                            objectName: "gameSettings"
                            text: "Game settings"
                            implicitHeight: 46
                            onClicked: preferences.open(window.game.path, window.game.name)
                        }
                    }
                }
            }
        }
    }
}
