pragma Singleton
import QtQuick
import Roost.Api

// The unsent drafts of the chats, by draftKey of ChatPanel. One per window, so
// that they outlive the panels. The text and the answer on a card are also in
// the document of the plugin, `drafts`, so that they outlive the window; the
// pasted pictures are kept in memory only (up to 10 MiB, and every write of a
// document is told to all as a whole).
//
// What this window has of a draft wins over the document: an answer of the
// store that comes after the person began to type changes nothing of it.
QtObject {
    id: drafts

    // key -> {text?, images?, card?}; a field that is undefined is not known
    // yet and may come from the document.
    property var entries: ({})
    // The keys with a change that the document does not have.
    property var unsaved: ({})
    property int sends: 0
    // The most drafts that are kept, and the longest text of one that is.
    readonly property int maxDrafts: 50
    readonly property int maxStoredLength: 256 * 1024

    // The draft of `key` changed; `source` made the change and has it already.
    signal changed(string key, var source)
    // The send `token` was answered; `error` is null when the message went.
    signal sendFinished(int token, var error)

    function entry(key) {
        if (entries[key] === undefined) {
            entries[key] = {};
        }
        return entries[key];
    }

    function text(key) {
        return entries[key]?.text ?? "";
    }

    function images(key) {
        return entries[key]?.images ?? [];
    }

    function card(key) {
        return entries[key]?.card ?? null;
    }

    function setText(key, value, source) {
        entry(key).text = value;
        touch(key);
        changed(key, source);
    }

    function setImages(key, value) {
        entry(key).images = value;
        changed(key, null);
    }

    function setCard(key, value) {
        entry(key).card = value;
        touch(key);
    }

    // The draft of a session that is gone.
    function forget(key) {
        entries[key] = {
            "text": "",
            "images": [],
            "card": null
        };
        touch(key);
        changed(key, null);
        flush();
    }

    // Sends from here: the answer of a command of a panel that is gone is
    // dropped, and a sent message must leave the draft in any case.
    function send(ref, key, args, sentText, sentImages) {
        const token = ++sends;
        Roost.commands.run(ref.agent + ".chat.send", args, error => {
            if (!error) {
                // What went, unless it was changed since.
                const draft = entry(key);
                draft.images = images(key).filter(image => sentImages.indexOf(image) < 0);
                if (draft.text === sentText) {
                    draft.text = "";
                    touch(key);
                }
                changed(key, null);
                flush();
            }
            sendFinished(token, error ?? null);
        });
        return token;
    }

    function touch(key) {
        unsaved[key] = true;
        // Not restarted: typing without a pause is written too.
        writer.start();
    }

    // What the document keeps of a draft; null removes it.
    function stored(draft) {
        // shortcut: a longer text lives as long as the window; a document per
        // session would be needed to keep it, when someone misses it.
        const text = (draft.text ?? "").length <= maxStoredLength ? draft.text ?? "" : "";
        if (text === "" && !draft.card) {
            return null;
        }
        return {
            "text": text,
            "card": draft.card ? JSON.stringify(draft.card) : null,
            "at": Date.now()
        };
    }

    function flush() {
        writer.stop();
        const keys = Object.keys(unsaved);
        if (keys.length === 0 || Roost.store === null || !Roost.connected) {
            return;
        }
        const patch = {};
        for (const key of keys) {
            patch[key] = stored(entries[key]);
        }
        unsaved = {};
        Roost.store.patch("chat", {
            "drafts": patch
        }, error => {
            if (error) {
                console.warn("chat: the drafts were not saved:", error.message);
                for (const key of keys) {
                    unsaved[key] = true;
                }
            }
        });
    }

    function read() {
        if (Roost.store === null || !Roost.connected) {
            return;
        }
        Roost.store.get("chat", (error, result) => {
            const saved = error ? null : result?.document?.drafts;
            if (!saved) {
                return;
            }
            // Sessions deleted while no window was up leave their drafts
            // behind: the oldest go.
            const keys = Object.keys(saved).sort((a, b) => (saved[b].at ?? 0) - (saved[a].at ?? 0));
            keys.forEach((key, place) => {
                if (place >= maxDrafts) {
                    if (entries[key] === undefined) {
                        forget(key);
                    }
                    return;
                }
                const draft = entry(key);
                if (draft.text === undefined) {
                    draft.text = String(saved[key].text ?? "");
                }
                if (draft.card === undefined && saved[key].card) {
                    try {
                        draft.card = JSON.parse(saved[key].card);
                    } catch (parseError) {
                        draft.card = null;
                    }
                }
                changed(key, null);
            });
        });
    }

    property Timer writer: Timer {
        interval: 500
        onTriggered: drafts.flush()
    }

    property Connections connection: Connections {
        target: Roost

        function onConnectedChanged() {
            drafts.read();
            drafts.flush();
        }
    }

    property Connections sessions: Connections {
        target: Roost.sessions

        // A row goes when its session is gone; a list anew is a reset.
        function onRowsAboutToBeRemoved(parent, first, last) {
            for (let row = first; row <= last; ++row) {
                const at = Roost.sessions.index(row, 0);
                const key = String(Roost.sessions.data(at, Qt.UserRole)) + "\n" + String(Roost.sessions.data(at, Qt.UserRole + 1));
                if (drafts.entries[key] !== undefined) {
                    drafts.forget(key);
                }
            }
        }
    }

    Component.onCompleted: read()
}
