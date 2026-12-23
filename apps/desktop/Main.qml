import QtQuick

Window {
    width: 1280
    height: 720
    visible: true
    color: "#17171c"
    title: Application.name

    Text {
        objectName: "version"
        anchors.centerIn: parent
        color: "white"
        font.pixelSize: 24
        text: `${Application.name} ${Application.version}`
    }
}
