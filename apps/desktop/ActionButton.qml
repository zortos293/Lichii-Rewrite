import QtQuick
import QtQuick.Controls.Basic

Button {
    id: control
    property bool primary: false

    leftPadding: 16
    rightPadding: 16
    implicitHeight: 40
    opacity: enabled ? 1 : 0.48
    font.pixelSize: 14
    font.weight: Font.DemiBold
    contentItem: Text {
        text: control.text
        textFormat: Text.PlainText
        font: control.font
        color: control.primary ? "#2a1217" : "#f7f5f8"
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }
    background: Rectangle {
        radius: 9
        color: control.primary ? (control.hovered ? "#ffab9c" : "#ff907f") : (control.hovered ? "#40404c" : "#30303a")
        border.color: control.visualFocus ? "#ffffff" : "transparent"
        border.width: 2
        opacity: control.down ? 0.7 : 1
    }
}
