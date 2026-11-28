import QtQuick
import NativeQml.Fixture

Item {
    property alias count: counter.count
    property alias stateAddress: counter.stateAddress
    property alias greeting: greeting.text
    property alias greetingOrigin: greeting.origin

    Counter {
        id: counter
    }

    Greeting {
        id: greeting
    }
}
