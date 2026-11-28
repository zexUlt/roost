import QtQuick
import NativeQml.Fixture

Item {
    property alias count: counter.count
    property alias stateAddress: counter.stateAddress

    Counter {
        id: counter
    }
}
