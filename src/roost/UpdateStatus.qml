import QtQuick
import QtQuick.Controls
import Roost.Api

// What the update says (docs/design/17-updates.md): the strip of the window and
// the row of the Updates page show this one text, so that the two never
// disagree. The cases, in order: the install is installing, the download of an
// install runs (with its share), the install failed (its error), else the
// offer. The colour is `attention`, `error` for a failure.
Label {
    // The text is the error of the install: the same order of the cases.
    readonly property bool failed: Roost.updates.installState !== "installing" && !Roost.updates.installBusy && Roost.updates.installError !== ""

    text: {
        const updates = Roost.updates;
        if (updates.installState === "installing")
            return "Installing roost v" + updates.installVersion + "...";
        if (updates.installBusy)
            return "Downloading roost v" + updates.installVersion + ": " + Math.round(updates.downloadProgress * 100) + "%";
        if (updates.installError !== "")
            return updates.installError;
        return "roost v" + updates.newest + " is out";
    }
    color: failed ? Roost.theme.error : Roost.theme.attention
    wrapMode: Text.Wrap
    maximumLineCount: 4
    elide: Text.ElideRight
}
