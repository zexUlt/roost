#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVariantMap>

#include <optional>
#include <vector>

namespace roost {

// The layout of the window (design.md §6, "Раскладка"): one document
// `{version, root}`, a tree of splits, tab stacks and panel leaves. This file
// is the model only: parsing with validation, writing and the default tree.
// No QML and no plugins loaded: the panel types and their ports are an input.

// The ports of a panel type, name -> type string ("SessionRef"), as
// PluginLoader::PanelInfo has them.
struct LayoutPanelPorts {
    QVariantMap Inputs;
    QVariantMap Outputs;
    // The panel shows data of the session beside its terminal and is not the
    // terminal itself (the key `companion` of the panel in the manifest).
    bool Companion = false;
};

// The panel types that can be created, by id ("sessions.list").
using LayoutKnownPanels = QMap<QString, LayoutPanelPorts>;

// The size of a split child along the split: pixels or the rest.
struct LayoutSize {
    // 0 when Fill.
    int Pixels = 0;
    bool Fill = true;

    static LayoutSize Px(int pixels) {
        return {.Pixels = pixels, .Fill = false};
    }
    static LayoutSize Rest() { return {}; }

    bool operator==(const LayoutSize&) const = default;
};

// An input of a leaf fed by the output of another leaf.
struct LayoutLink {
    // The instance id of the source leaf and its output.
    QString From;
    QString Output;
    // Why the link is off; empty for a link that works. Never written: the
    // document keeps the link as it was, so a panel that comes back brings its
    // link back.
    QString Problem;

    bool operator==(const LayoutLink&) const = default;
};

enum class ELayoutNodeKind { Split, Tabs, Leaf };

struct LayoutNode {
    ELayoutNodeKind Kind = ELayoutNodeKind::Leaf;

    // Split: true for "h" (children side by side), false for "v" (stacked).
    bool Horizontal = true;
    // Split and Tabs.
    std::vector<LayoutNode> Children;
    // Split: one per child.
    std::vector<LayoutSize> Sizes;
    // Tabs: the index of the shown child.
    int Active = 0;

    // Leaf: the id of this panel in the window, the panel type, the links by
    // input name.
    QString Instance;
    QString Panel;
    QMap<QString, LayoutLink> Links;
    // Leaf: what the panel keeps in the document, an object; the plugin gives
    // it meaning (terminal.shell: `{cwd}`, the directory of its shell). Empty
    // is not written.
    QJsonObject State;
    // Leaf: why there is no panel (an unknown type); empty otherwise. Never
    // written.
    QString Error;

    bool operator==(const LayoutNode&) const = default;
};

struct Layout {
    LayoutNode Root;
    // The lists of sessions (the panels of the types ListPanelTypes names) are
    // collapsed: kept as panels, not shown. A state of the window, not of a
    // node. Stored as an optional `listsHidden: true` of the document.
    bool ListsHidden = false;

    bool operator==(const Layout&) const = default;
};

struct LayoutParseResult {
    // Always usable: the tree of the document with what is wrong repaired or
    // switched off, or the default tree.
    Layout Tree;
    // What was wrong, one line each, with the path of the node.
    QStringList Problems;
    // False when the document has a version this roost does not know: the tree
    // is the default one and the stored document must not be overwritten.
    bool Writable = true;
};

// The version this roost reads and writes.
inline constexpr int LAYOUT_VERSION = 1;

// The layout of the shell before M6: the list on the left (320 pixels), the
// terminal on the right, the `selected` of the list into the `session` of the
// terminal.
Layout DefaultLayout();

// The types of `order` that are a list of sessions: those with the output
// `selected` of type SessionRef. The one rule for the default layout, the
// readiness check and the keyboard command that goes to the list.
QStringList ListPanelTypes(const QStringList& order,
                           const LayoutKnownPanels& known);

struct DefaultLayoutResult {
    Layout Tree;
    // One line each: what was not placed.
    QStringList Problems;
};

// The default layout for the panels there are, `order` being the types in
// load order of their plugins. The list is the first type with the output
// `selected` of type SessionRef, the terminal the first other type with one
// input of type SessionRef, and the link goes from the one to the other, by
// their types and not by their ids. Where there is none, the type of
// DefaultLayout() stays: its slot shows why it has no panel. Several of a
// kind: the first is placed, a problem names the others.
DefaultLayoutResult DefaultLayoutFor(const QStringList& order,
                                     const LayoutKnownPanels& known);

// Reads a stored document. Never fails as a whole: see LayoutParseResult.
// `known` decides which leaves are stubs and which links work. `fallback` is
// the tree of a document that cannot be used.
LayoutParseResult ParseLayout(const QJsonValue& document,
                              const LayoutKnownPanels& known,
                              const Layout& fallback = DefaultLayout());

// The document `{version, root}` of a tree.
QJsonObject LayoutToJson(const Layout& layout);

// The state of the bottom area (design.md §6), the optional top-level key
// `bottomPanel: {open, panel, height}` of the layout document. It is not a
// part of `Layout`: the layout edits and their undo do not touch it, and it is
// written by its own patch (roost::BottomPanels).
struct BottomPanelState {
    // The area was open, on `Panel` (the full id).
    bool Open = false;
    QString Panel;
    // The height the user dragged the area to; none until a drag.
    std::optional<double> Height;
    // What was wrong, one line each; the parts that were wrong are as if
    // missing.
    QStringList Problems;
    // False when the document has a version this roost does not know: the
    // state is none and the stored document must not be written.
    bool Writable = true;
};

// Reads the key of a stored document. Never fails: no document, no key or a
// key of another type is a closed area at the default height; a field of
// another type is as missing, with a line in `Problems`. An open area with no
// usable panel is closed.
BottomPanelState ParseBottomPanel(const QJsonValue& document);

// Whether the document holds nothing but the state of the bottom area (what
// a window writes before its first layout edit): it is no layout, and not a
// broken one.
bool HasOnlyBottomPanel(const QJsonObject& document);

}  // namespace roost
