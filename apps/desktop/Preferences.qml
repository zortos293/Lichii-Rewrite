pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

RowLayout {
    id: panel
    required property Desktop backend
    required property bool fake
    required property int gap
    property bool saving: false
    property string path
    property string title
    property string error
    property string feedback
    property var rows: []
    readonly property var setting: list.model[list.currentIndex] ?? null
    readonly property bool perGame: path !== ""
    spacing: gap

    function find() {
        filter.forceActiveFocus()
        filter.selectAll()
    }

    function open(file, name) {
        path = file
        title = name
        rows = []
        filter.clear()
        error = ""
        feedback = ""
        visible = true
        saving = true
        backend.configure(path, "", "", false)
        find()
    }

    function leave() {
        if (!saving)
            visible = false
    }

    function save(reset) {
        if (!setting || saving)
            return
        saving = true
        backend.configure(path, setting.key, choice.visible ? choice.currentText : input.text, reset)
    }

    Connections {
        target: panel.backend
        function onConfigured(rows, error) {
            const index = list.currentIndex
            const saved = panel.rows.length > 0
            if (!error) {
                panel.rows = rows
                list.currentIndex = Math.max(0, index)
                if (saved)
                    panel.feedback = "Saved"
            }
            panel.error = error
            panel.saving = false
        }
    }

    onSettingChanged: {
        feedback = ""
        error = ""
        input.text = setting?.value ?? ""
    }

    ColumnLayout {
        Layout.fillWidth: false
        Layout.preferredWidth: Math.max(280, panel.width * 0.39)
        Layout.fillHeight: true
        spacing: 12
        Text {
            text: panel.perGame ? "Game settings" : "Global settings"
            font.pixelSize: 24
            font.weight: Font.Bold
            color: "#f7f5f8"
        }
        Text {
            Layout.fillWidth: true
            text: panel.perGame ? panel.title : "Defaults for all games"
            textFormat: Text.PlainText
            elide: Text.ElideRight
            font.pixelSize: 15
            color: "#ffab9c"
        }
        SearchBox {
            id: filter
            objectName: "settingsFilter"
            Layout.fillWidth: true
            placeholderText: "Find a setting or group"
            onTextChanged: list.currentIndex = 0
            Keys.onDownPressed: list.forceActiveFocus()
            onAccepted: choice.visible ? choice.forceActiveFocus() : input.forceActiveFocus()
        }
        ListView {
            id: list
            objectName: "settingsList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            activeFocusOnTab: true
            clip: true
            spacing: 3
            model: panel.rows.filter(row => (row.key + " " + row.name).includes(filter.text.toLowerCase()))
            Keys.onReturnPressed: choice.visible ? choice.forceActiveFocus() : input.forceActiveFocus()
            ScrollBar.vertical: ScrollBar {}
            delegate: Rectangle {
                id: row
                required property var modelData
                required property int index
                width: list.width - 12
                height: 54
                radius: 8
                color: ListView.isCurrentItem ? "#412b32" : pointer.containsMouse ? "#24242b" : "transparent"
                border.color: ListView.isCurrentItem && list.activeFocus ? "#ff907f" : "transparent"
                Column {
                    x: 12
                    width: parent.width - 24
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 2
                    Text {
                        text: row.modelData.group.toUpperCase() + (row.modelData.resettable ? "    /    CUSTOM" : "")
                        font.pixelSize: 11
                        font.letterSpacing: 1.2
                        color: "#ffab9c"
                    }
                    Text {
                        text: row.modelData.name.charAt(0).toUpperCase() + row.modelData.name.slice(1)
                        width: parent.width
                        elide: Text.ElideRight
                        font.pixelSize: 15
                        color: "#f7f5f8"
                    }
                }
                MouseArea {
                    id: pointer
                    anchors.fill: parent
                    hoverEnabled: true
                    onClicked: {
                        list.currentIndex = row.index
                        list.forceActiveFocus()
                    }
                }
            }
        }
    }

    Rectangle {
        color: "#212128"
        radius: 16
        Layout.fillWidth: true
        Layout.fillHeight: true
        Text {
            visible: !panel.setting
            anchors.centerIn: parent
            text: panel.error || (panel.saving ? "Loading…" : "No matching settings")
            width: parent.width - 40
            horizontalAlignment: Text.AlignHCenter
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
            color: "#ccc9d6"
            font.pixelSize: 16
        }
        ColumnLayout {
            visible: !!panel.setting
            anchors.fill: parent
            anchors.margins: panel.gap
            spacing: panel.height < 440 ? 8 : 16
            Text {
                Layout.fillWidth: true
                text: panel.setting?.key ?? ""
                font.pixelSize: panel.width < 900 ? 19 : 24
                font.weight: Font.Bold
                wrapMode: Text.WrapAnywhere
                color: "#f7f5f8"
            }
            Text {
                Layout.fillWidth: true
                text: (panel.setting?.source ?? "") + "   /   " + (panel.fake ? "Recorded only"
                    : panel.setting?.supported ? "Next launch" : "Saved only")
                color: "#ffab9c"
                font.pixelSize: 15
            }
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 1
                color: "#41414c"
            }
            Text {
                Layout.fillWidth: true
                text: "Default: " + (panel.setting?.initial || "Empty") + (panel.setting?.range ? "    /    " + panel.setting.range : "")
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: "#ccc9d6"
                font.pixelSize: 14
            }
            ComboBox {
                id: choice
                objectName: "choice"
                Layout.fillWidth: true
                implicitHeight: 42
                visible: count > 0
                model: panel.setting?.choices ?? []
                currentValue: panel.setting?.value ?? ""
                font.pixelSize: 15
                palette.button: "#30303a"
                palette.buttonText: "#f7f5f8"
                palette.text: "#f7f5f8"
                palette.windowText: "#f7f5f8"
                palette.base: "#24242b"
                palette.window: "#24242b"
                palette.highlight: "#904c56"
                indicator: Text {
                    x: choice.width - width - 16
                    anchors.verticalCenter: parent.verticalCenter
                    text: "⌄"
                    color: "#f7f5f8"
                    font.pixelSize: 20
                }
                background: Rectangle {
                    color: "#30303a"
                    radius: 9
                    border.color: choice.activeFocus ? "#ff907f" : "#41414c"
                }
                onActivated: panel.feedback = ""
            }
            SearchBox {
                id: input
                objectName: "value"
                Layout.fillWidth: true
                visible: !choice.visible
                selectByMouse: true
                onTextEdited: panel.feedback = ""
                onAccepted: panel.save(false)
            }
            RowLayout {
                ActionButton {
                    objectName: "save"
                    primary: true
                    enabled: !panel.saving
                    text: panel.perGame ? "Save override" : "Save"
                    onClicked: panel.save(false)
                }
                ActionButton {
                    objectName: "reset"
                    enabled: !panel.saving && !!panel.setting?.resettable
                    text: panel.perGame ? "Use global" : "Reset"
                    onClicked: panel.save(true)
                }
            }
            Text {
                Layout.fillWidth: true
                text: panel.error || panel.feedback
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: panel.error ? "#ffab9c" : "#a6e8c5"
                font.pixelSize: 14
            }
            Item { Layout.fillHeight: true }
            Text {
                Layout.fillWidth: true
                text: panel.fake ? "The fake core only records overrides when you start a test."
                    : !panel.setting?.supported ? "Homebrew does not use this setting yet."
                    : panel.setting.key === "audio.engine" ? "Use Auto or SDL3 for output. Null and Cubeb are silent."
                    : panel.setting.key === "audio.sound" ? "Surround uses stereo output."
                    : "Changes take effect next time you start homebrew."
                wrapMode: Text.Wrap
                font.pixelSize: 14
                color: "#aaa9ba"
            }
        }
    }
}
