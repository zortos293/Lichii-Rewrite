import QtQuick
import QtQuick.Controls.Basic

TextField {
    id: field
    implicitHeight: 42
    leftPadding: 14
    rightPadding: 14
    font.pixelSize: 15
    color: "#f7f5f8"
    selectionColor: "#904c56"
    placeholderTextColor: "#a7a6b5"
    selectByMouse: true
    background: Rectangle {
        radius: 9
        color: "#1e1e25"
        border.color: field.activeFocus ? "#ff907f" : "#41414c"
    }
}
