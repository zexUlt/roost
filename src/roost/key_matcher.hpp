#pragma once

#include <QEvent>
#include <QKeyEvent>
#include <QObject>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QString>

#include <optional>

#include "api/command_service.hpp"
#include "api/keymap_service.hpp"
#include "core/key_chord.hpp"

namespace roost {

// Matches the key presses of the window against the keymap table and runs the
// command of the entry (design.md §16). An application event filter, so a
// pressed key is looked up before the terminal or a field of text sees it:
// the key that is caught is taken from them. GUI thread only.
//
// A press is looked up as the pair (key, `when`) with `when` the type of the
// panel that has the focus, then as (key, no `when`). The panel is found from
// the item with the active focus: the nearest ancestor PanelSlot (the item
// with the objectName "panelSlot", as the shell finds them) names its
// `panelType`. Focus outside any slot, a dialog for one, has no `when`.
//
// Not matched at all:
//   - while an input method composes (a QInputMethodEvent with a preedit
//     string was the last one seen, no one with an empty string since);
//   - while the focus is in a Popup or a Dialog (the keys are the dialog's);
//   - before the table is loaded;
//   - a key whose command the built-in `shell` plugin declares (no backend)
//     when the window has no handler for it: the key falls through to the
//     item (the terminal copies on its own) instead of ending in -32003;
//   - a key without Cmd, Ctrl or Alt other than F1 to F24 while the focus is
//     in the terminal, in an item that takes text (it has the flag
//     ItemAcceptsInputMethod) or in a ComboBox (Up and Down choose in it):
//     such a key is the item's own there;
//   - Backspace or Delete with Cmd alone or Alt alone while the focus is in a
//     field of text (not the terminal): the chords that erase to the start of
//     the line and a word stay with the field, whatever the table binds to
//     them (Cmd+Backspace is the archive key of the list on macOS);
//   - the repeat of a key that was caught, which is eaten without running the
//     command again unless the binding has `repeat` (a held cursor key), and
//     the release of a caught key, which is eaten so that
//     the terminal does not see a release without a press.
//
// The shortcut override of a key that would be taken (QEvent::ShortcutOverride,
// which Qt sends before the key press to the object with the focus) is
// accepted: a Shortcut of the window and the key equivalent of a native menu
// item (Cocoa runs it itself, and the item "Settings…" has ⌘, from the system)
// stand aside, and the press that follows reaches the matcher; accepting runs
// nothing. Cocoa's override has no native codes: the chord is made from the
// Qt key and modifiers. A window with the property `shortcutsFirst` true (the
// settings window, whose Cmd+W is a Shortcut) is left out: its Shortcuts win.
//
// On macOS the menu bar shows the keys of the table as key equivalents, and
// Cocoa asks the focus object with an override of its own before it runs such
// an item, straight, without the window (qcocoansmenu.mm,
// menuHasKeyEquivalent:). That override is accepted for every key of the table,
// whatever the panel type, the focus or `shortcutsFirst`: the item does not
// run, Cocoa sends the press to the key window, and the press goes the way
// above (Qt's own override at the window, then the key press), so a dialog
// keeps its keys, a Shortcut of the settings window still wins, and a held key
// repeats by the table.
//
// The command goes through CommandService::RunByPerson, as a click in the
// palette does; a refusal reaches the window's strip through the service's
// `Failed` (design.md §19, "Сообщения"), and the log keeps a debug line.
class KeyMatcher : public QObject {
    Q_OBJECT

public:
    // Installs the filter on the application; both services must outlive it.
    KeyMatcher(api::KeymapService& keymap, api::CommandService& commands,
               QObject* parent = nullptr);
    ~KeyMatcher() override;

    KeyMatcher(const KeyMatcher&) = delete;
    KeyMatcher& operator=(const KeyMatcher&) = delete;

    // The chord of a key press in MatchForm, as the table has it: the
    // key by BindingKey (a letter by the layout if it is Latin, else by the
    // position on the US layout), the modifiers named by the physical keys
    // (Ctrl is the Control key; Qt's Control is Command on macOS). Nothing for
    // a modifier alone, a key without a name in the table, or, on Linux, a key
    // with Super held: the desktop owns it.
    // The layout is the one NonLatinLayout() judges: the press that is seen
    // by the filter has been ObserveLayout-ed before.
    static std::optional<KeyChord> ChordOf(const QKeyEvent& event);

    // Feeds the press to ObserveLayout with its physical key.
    static void ObserveLayoutOf(const QKeyEvent& event);

    // The type of the panel that has the focus: the `panelType` of the nearest
    // PanelSlot above `focus`; empty with no slot above it or no focus.
    static QString PanelTypeOf(const QQuickItem* focus);

    // Whether `focus` is inside the window's overlay: in a Popup or a Dialog,
    // whose items live there.
    static bool InOverlay(const QQuickItem* focus);

    // Whether the focus takes the keys without a modifier: the terminal, an
    // item that has an input method (a TextInput, a TextEdit), or a ComboBox
    // (its choice moves with Up and Down).
    static bool TakesText(const QQuickItem* focus);

    // Whether the chord is one that a field of text at `focus` edits with
    // (Backspace or Delete with Cmd alone or Alt alone; the bare ones are
    // IsBareKey's); false for the terminal and for no focus.
    static bool EditsText(const KeyChord& chord, const QQuickItem* focus);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    // `binding` unless it is an entry of the plugin `shell` whose command has
    // no handler in the window; null for null.
    const api::KeyBinding* Usable(const api::KeyBinding* binding) const;
    // The entry of the table that a press takes, null if the press is not
    // taken (the conditions of the list above); the one decision of OnPress
    // and of the shortcut override.
    const api::KeyBinding* BindingOf(const QQuickWindow* window,
                                     const QKeyEvent& event) const;
    bool OnPress(QObject* watched, const QKeyEvent& event);
    bool OnShortcutOverride(QObject* watched, QKeyEvent& event);
    // Whether the chord of the press is a key of the table on macOS, in any
    // panel type: the override of Cocoa's menu is accepted then.
    bool HeldForTheTable(const QKeyEvent& event) const;

    api::KeymapService& Keymap_;
    api::CommandService& Commands_;
    // An input method has a preedit string on now; reset when the focus object
    // changes.
    bool Composing_ = false;
    // The Qt keys of the caught presses that have not been released yet, in
    // the focus span of the window that caught them: cleared when the focus
    // window changes.
    QSet<int> Held_;
    // The last override that the window got, so that its copy at the focus
    // item is known for Qt's own (only compared, never read: it may be gone);
    // cleared by the next key press or release.
    const QEvent* WindowOverride_ = nullptr;
};

}  // namespace roost
