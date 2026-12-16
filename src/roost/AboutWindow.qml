import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// "About roost": the icon, the name, the version, the licence and the project
// page, and Copy for the version lines. One top-level window, made once by
// Main.qml and shown again by open(); closing it only hides it. The look is the
// one of the settings window (design.md §18): no mockup.
ApplicationWindow {
    id: root

    // Whether "Project page" opens the browser. A test turns it off; linkOpened
    // follows either way.
    property bool opensUrls: true
    // The page of the project.
    readonly property url projectPage: "https://github.com/zexUlt/roost"
    // The C++ side; a test reads it.
    readonly property alias info: info
    // What the last action did, under the buttons: Copy changes nothing in the
    // window, so the result is said in words (docs/design/19-ux.md,
    // "Сообщения"). It goes after `noticeMs`.
    property string notice: ""
    property int noticeMs: 3000
    // The one size of the window. Wide enough for the row of buttons at any
    // window font; the lines wrap.
    readonly property real fixedWidth: Math.max(360, buttons.implicitWidth + 2 * Roost.theme.panelPadding)
    readonly property real fixedHeight: content.implicitHeight + 2 * Roost.theme.panelPadding

    // The user pressed the button of the project page.
    signal linkOpened(url page)

    function openProjectPage() {
        root.linkOpened(root.projectPage);
        if (root.opensUrls) {
            Qt.openUrlExternally(root.projectPage);
        }
    }

    function copyVersion() {
        info.copyVersion();
        root.notice = "Copied";
        noticeTimer.restart();
    }

    // Shows the window, or raises the one that is shown.
    function open() {
        const shown = visible;
        show();
        if (shown) {
            raise();
        }
        requestActivate();
    }

    objectName: "aboutWindow"
    title: "About roost"
    // On macOS: a title and a close button, no minimize, zoom or full-screen
    // button. With Qt.CustomizeWindowHint and no Qt.WindowFullscreenButtonHint
    // Qt gives the window the collection behaviour FullScreenAuxiliary instead
    // of FullScreenPrimary (QCocoaWindow::setWindowFlags in qtbase), so while
    // the main window is full screen this one opens over it and not as a space
    // of its own. Linux keeps the flags of a plain window.
    flags: Qt.platform.os === "osx" ? (Qt.Window | Qt.CustomizeWindowHint | Qt.WindowTitleHint | Qt.WindowCloseButtonHint) : Qt.Window
    width: root.fixedWidth
    height: root.fixedHeight
    // The window has one size: it is not resized by hand.
    minimumWidth: root.fixedWidth
    maximumWidth: root.fixedWidth
    minimumHeight: root.fixedHeight
    maximumHeight: root.fixedHeight
    visible: false
    // A window of its own, not a sheet of the main one.
    transientParent: null
    color: Roost.theme.canvas
    font: Roost.theme.uiFont

    palette {
        window: Roost.theme.windowBackground
        windowText: Roost.theme.windowText
        base: Roost.theme.inputBackground
        text: Roost.theme.windowText
        button: Roost.theme.controlBackground
        buttonText: Roost.theme.windowText
        highlight: Roost.theme.selection
        highlightedText: Roost.theme.textStrong
        placeholderText: Roost.theme.textMuted
        accent: Roost.theme.accent
        toolTipBase: Roost.theme.surface
        toolTipText: Roost.theme.text
        mid: Roost.theme.textMuted
        dark: Roost.theme.textSecondary
    }

    // Read by KeyMatcher: the Shortcut of this window (Cmd+W) is tried before
    // the table, so the matcher does not take the shortcut override of a key
    // here.
    readonly property bool shortcutsFirst: true

    // Cmd+W (Ctrl+W on Linux) closes the window.
    Shortcut {
        context: Qt.WindowShortcut
        sequences: [StandardKey.Close]
        onActivated: root.close()
    }

    AboutInfo {
        id: info
    }

    Timer {
        id: noticeTimer

        interval: root.noticeMs
        onTriggered: root.notice = ""
    }

    // A window that is shown again starts without the last notice, and with
    // the keyboard on the first button, with its ring (design.md §19, "Фокус").
    onVisibleChanged: {
        if (visible) {
            pageButton.forceActiveFocus(Qt.TabFocusReason);
        } else {
            noticeTimer.stop();
            root.notice = "";
        }
    }

    ColumnLayout {
        id: content

        // Escape closes the window, from a button that has the focus (the key
        // goes on to its parent). Not a Shortcut: the window of the shell has
        // none but the two that stand in for the table (design.md §16).
        Keys.onEscapePressed: root.close()
        anchors.fill: parent
        anchors.margins: Roost.theme.panelPadding
        spacing: Roost.theme.space

        Image {
            objectName: "aboutIcon"
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: 96
            Layout.preferredHeight: 96
            source: "qrc:/roost/icons/128.png"
            fillMode: Image.PreserveAspectFit
            mipmap: true
        }

        Label {
            objectName: "aboutName"
            Layout.alignment: Qt.AlignHCenter
            text: "roost"
            font: Roost.theme.titleFont
            color: Roost.theme.textStrong
        }

        Label {
            objectName: "aboutVersion"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            text: info.version
            color: Roost.theme.text
        }

        Label {
            objectName: "aboutLibraries"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            text: "libghostty-vt " + info.ghosttyVt + ", Qt " + info.qtVersion
            font: Roost.theme.smallFont
            color: Roost.theme.textMuted
        }

        Label {
            objectName: "aboutLicense"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            Layout.topMargin: Roost.theme.space
            text: "Apache-2.0"
            color: Roost.theme.textSecondary
        }

        // The address in words; the button below opens it, so the keyboard
        // reaches it as any other button.
        Label {
            objectName: "aboutLink"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WrapAnywhere
            text: String(root.projectPage)
            color: Roost.theme.textSecondary
        }

        RowLayout {
            id: buttons

            Layout.alignment: Qt.AlignHCenter
            Layout.topMargin: 12
            spacing: Roost.theme.space

            FormButton {
                id: pageButton

                objectName: "aboutPageButton"
                text: "Project page"
                onClicked: root.openProjectPage()
            }

            FormButton {
                objectName: "aboutCopyButton"
                text: "Copy"
                onClicked: root.copyVersion()
            }

            FormButton {
                objectName: "aboutCloseButton"
                text: "Close"
                onClicked: root.close()
            }
        }

        // Always there, so that the window does not change its height when
        // the notice comes and goes.
        Label {
            objectName: "aboutNotice"
            Layout.alignment: Qt.AlignHCenter
            text: root.notice
            font: Roost.theme.metaFont
            color: Roost.theme.textSecondary
            Accessible.role: Accessible.StatusBar
            Accessible.name: text
            onTextChanged: shown => {
                if (shown !== "") {
                    Accessible.announce(shown, Accessible.Polite);
                }
            }
        }
    }
}
