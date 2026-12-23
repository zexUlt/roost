pragma Singleton
import QtQuick
import Roost.Api

// The unsent drafts of the chats, by draftKey of ChatPanel. One per window, so
// that they outlive the panels. The text and the answer on a card are also in
// the document of the plugin, `drafts`, so that they outlive the window; the
// pasted pictures are kept in memory only (up to 10 MiB, and every write of a
// document is told to all as a whole). The bug report leaves `drafts` out.
// A draft is not removed when the row of its session goes: a listing may miss
// a session once. The limit of drafts is what bounds the document.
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
    // key -> true while a send of it is not answered.
    property var sending: ({})
    // key -> `at` of the drafts of the document, as far as this window knows.
    property var storedAt: ({})
    // The document was read on this connection: what is still unknown of a
    // draft is empty.
    property bool documentKnown: false
    // The most drafts that the document keeps, and the longest text or card of
    // one that it does: all of them must fit in a frame of 16 MiB.
    readonly property int maxDrafts: 50
    readonly property int maxStoredLength: 32 * 1024

    // The draft of `key` changed; `source` made the change and has it already.
    signal changed(string key, var source)
    // A send of `key` was answered; `error` is null when the message went.
    signal sendFinished(string key, var error)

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

    function setSending(key, on) {
        const next = Object.assign({}, sending);
        if (on) {
            next[key] = true;
        } else {
            delete next[key];
        }
        sending = next;
    }

    // Sends from here: the answer of a command of a panel that is gone is
    // dropped, and a sent message must leave the draft in any case.
    function send(ref, key, args, sentText, sentImages) {
        setSending(key, true);
        Roost.commands.run(ref.agent + ".chat.send", args, error => {
            setSending(key, false);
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
            sendFinished(key, error ?? null);
        });
    }

    function touch(key) {
        unsaved[key] = true;
        // Not restarted: typing without a pause is written too.
        writer.start();
    }

    // The patch of a draft in the document; null removes it. A field that is
    // not known yet is left out, so that the stored one stays.
    function stored(draft) {
        // shortcut: a longer text or card lives as long as the window; a
        // document per session would be needed to keep it, when someone misses
        // it.
        const fits = value => value.length <= maxStoredLength ? value : "";
        const text = draft.text !== undefined ? fits(draft.text) : documentKnown ? "" : undefined;
        let card = draft.card !== undefined || !documentKnown ? draft.card : null;
        if (card) {
            card = fits(JSON.stringify(card)) || null;
        }
        if (text === "" && card === null) {
            return null;
        }
        const patch = {
            "at": Date.now()
        };
        if (text !== undefined) {
            patch.text = text;
        }
        if (card !== undefined) {
            patch.card = card;
        }
        return patch;
    }

    function flush() {
        writer.stop();
        if (Roost.store === null || !Roost.connected) {
            return;
        }
        const keys = Object.keys(unsaved);
        const patch = {};
        for (const key of keys) {
            patch[key] = stored(entries[key]);
            if (patch[key] === null) {
                delete storedAt[key];
            } else {
                storedAt[key] = patch[key].at;
            }
        }
        // The oldest over the limit leave the document.
        for (const key of Object.keys(storedAt).sort((a, b) => storedAt[b] - storedAt[a]).slice(maxDrafts)) {
            patch[key] = null;
            delete storedAt[key];
        }
        if (Object.keys(patch).length === 0) {
            return;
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
        documentKnown = false;
        if (Roost.store === null || !Roost.connected) {
            return;
        }
        Roost.store.get("chat", (error, result) => {
            if (error) {
                return;
            }
            const saved = result?.document?.drafts ?? {};
            const keys = Object.keys(saved).sort((a, b) => (saved[b].at ?? 0) - (saved[a].at ?? 0));
            keys.forEach((key, place) => {
                storedAt[key] = Math.max(storedAt[key] ?? 0, saved[key].at ?? 0);
                if (place >= maxDrafts) {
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
            documentKnown = true;
            flush();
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

    Component.onCompleted: read()
}
