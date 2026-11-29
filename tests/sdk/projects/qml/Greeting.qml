import QtQuick

Item {
    // Where this file was read from: the module's resources (QTP0001).
    readonly property url origin: Qt.resolvedUrl("Greeting.qml")
    readonly property string text: "hello from the module"
}
