import QtQuick
import Roost.Api

// The pull requests of the sessions from every source: the plugins whose
// manifest has `contributes.pullsSource: true` (the plugin `pulls` is one),
// each with a store document {"pulls": {"<agent>/<id>": [<pull>, ...]},
// "problem": "..."}. `map` is the merge: the lists under one key are
// concatenated, in the order of plugins.list. `problem` is the non-empty
// `problem` lines of the documents, one line each. A source that is disabled
// or unloaded is not in plugins.list and drops out at the next listing. Shared
// by the sessions list (the mark), the terminal and the chat (the button and the popup).
Item {
    id: root

    visible: false

    property var map: ({})
    property string problem: ""
    // The ids of the sources and their documents, {id: document}.
    property var sources: []
    property var documents: ({})

    function merge() {
        const merged = {};
        const problems = [];
        for (const id of sources) {
            const document = documents[id];
            if (!document) {
                continue;
            }
            for (const [key, list] of Object.entries(document.pulls ?? {})) {
                if (!Array.isArray(list)) {
                    continue;
                }
                const have = merged[key] ?? [];
                for (const pull of list) {
                    if (pull?.url && have.some(other => other?.url === pull.url)) {
                        continue;
                    }
                    have.push(pull);
                }
                merged[key] = have;
            }
            if (document.problem) {
                problems.push(String(document.problem));
            }
        }
        map = merged;
        problem = problems.join("\n");
    }

    function put(id, document) {
        const known = documents;
        known[id] = document;
        documents = known;
        merge();
    }

    function read() {
        Roost.call("plugins.list", {}, (error, result) => {
            const ids = error ? [] : (result.plugins ?? []).filter(plugin => plugin.contributes?.pullsSource === true).map(plugin => plugin.id);
            root.sources = ids;
            root.documents = {};
            root.merge();
            for (const id of ids) {
                Roost.store.get(id, (getError, got) => {
                    if (!getError && root.sources.includes(id)) {
                        root.put(id, got.document);
                    }
                });
            }
        });
    }

    Component.onCompleted: {
        if (Roost.connected) {
            read();
        }
    }

    Connections {
        target: Roost

        function onConnectedChanged() {
            if (Roost.connected) {
                root.read();
            }
        }
        function onPluginsChanged() {
            root.read();
        }
    }

    Connections {
        target: Roost.store

        function onChanged(plugin, document) {
            if (root.sources.includes(plugin)) {
                root.put(plugin, document);
            }
        }
    }
}
