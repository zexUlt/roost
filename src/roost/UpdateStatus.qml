import QtQuick
import QtQuick.Controls
import Roost.Api

// What the update says (design.md §17): the strip of the window and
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
    // The error of the install is heard when it appears; the offer and the
    // progress are not (a share every percent would talk over the reader).
    onTextChanged: shown => {
        if (shown !== "" && shown === Roost.updates.installError) {
            Accessible.announce(shown, Accessible.Assertive);
        }
    }
    wrapMode: Text.Wrap
    maximumLineCount: 4
    elide: Text.ElideRight
}
