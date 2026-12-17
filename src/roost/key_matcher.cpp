#include "roost/key_matcher.hpp"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QQuickWindow>
#include <QtLogging>

#include <array>

#include "qml_api/terminal_item.hpp"
#include "terminal/physical_keys.hpp"
#include "terminal/qt_key_mapping.hpp"

namespace roost {

namespace {

const QString PANEL_SLOT = QStringLiteral("panelSlot");
// The shell area of the window (ShellArea.qml) is a place of the keymap that is
// no slot of the layout: tests and the layout count the slots by their name.
const QString SHELL_PANEL = QStringLiteral("shellPanel");
// The content of the settings window (SettingsWindow.qml): the place of the
// key of its search, `when` settings.window.
const QString SETTINGS_PANEL = QStringLiteral("settingsPanel");
// The class of the item that Popup and Dialog live in (Qt Quick Templates);
// the class is private, so it is found by name.
const char* const OVERLAY_CLASS = "QQuickOverlay";
// The class of a ComboBox (Qt Quick Templates), found by name for the same
// reason: Up and Down choose in it.
const char* const COMBO_BOX_CLASS = "QQuickComboBox";
// The class of a button: Enter presses the one that has the keyboard.
const char* const ABSTRACT_BUTTON_CLASS = "QQuickAbstractButton";
// The property of a window whose own Shortcuts are read before the table (the
// window of the settings: Cmd+W closes it).
const char* const SHORTCUTS_FIRST = "shortcutsFirst";

struct NamedKey {
    int Qt;
    const char* Name;
};

// The keys of the table that are not one character, by the canonical name of
// ParseKeyChord. Return and the keypad Enter are both Enter.
constexpr std::array NAMED_KEYS = {
    NamedKey{Qt::Key_Left, "Left"},
    NamedKey{Qt::Key_Right, "Right"},
    NamedKey{Qt::Key_Up, "Up"},
    NamedKey{Qt::Key_Down, "Down"},
    NamedKey{Qt::Key_Home, "Home"},
    NamedKey{Qt::Key_End, "End"},
    NamedKey{Qt::Key_PageUp, "PageUp"},
    NamedKey{Qt::Key_PageDown, "PageDown"},
    NamedKey{Qt::Key_Insert, "Insert"},
    NamedKey{Qt::Key_Delete, "Delete"},
    NamedKey{Qt::Key_Backspace, "Backspace"},
    NamedKey{Qt::Key_Return, "Enter"},
    NamedKey{Qt::Key_Enter, "Enter"},
    NamedKey{Qt::Key_Tab, "Tab"},
    NamedKey{Qt::Key_Space, "Space"},
    NamedKey{Qt::Key_Escape, "Escape"},
};

constexpr int LAST_FUNCTION_KEY = 24;
// Qt::Key values from here are named keys; below are the Unicode characters.
constexpr int FIRST_SPECIAL_KEY = 0x01000000;

// The key part of a chord for a Qt key, or null for a key the table has no
// name for.
QString NameOf(int qtKey, bool& shiftFromBacktab) {
    if (qtKey == Qt::Key_Backtab) {
        // Shift+Tab: Qt reports the key as Backtab.
        shiftFromBacktab = true;
        return QStringLiteral("Tab");
    }
    if (qtKey >= Qt::Key_F1 && qtKey <= Qt::Key_F1 + LAST_FUNCTION_KEY - 1) {
        return QStringLiteral("F%1").arg(qtKey - Qt::Key_F1 + 1);
    }
    for (const NamedKey& named : NAMED_KEYS) {
        if (named.Qt == qtKey) {
            return QString::fromLatin1(named.Name);
        }
    }
    if (qtKey > Qt::Key_Space && qtKey < FIRST_SPECIAL_KEY) {
        const char32_t code = static_cast<char32_t>(qtKey);
        if (QChar::isPrint(code)) {
            return QString::fromUcs4(&code, 1).toUpper();
        }
    }
    return {};
}

}  // namespace

KeyMatcher::KeyMatcher(api::KeymapService& keymap,
                       api::CommandService& commands, QObject* parent)
    : QObject(parent), Keymap_(keymap), Commands_(commands) {
    if (QCoreApplication* const app = QCoreApplication::instance()) {
        app->installEventFilter(this);
    }
    if (QGuiApplication* const gui = qGuiApp) {
        // A key pressed in one focus span is not released in the next, and an
        // input method that is cancelled by moving the focus says nothing.
        connect(gui, &QGuiApplication::focusWindowChanged, this,
                [this] { Held_.clear(); });
        connect(gui, &QGuiApplication::focusObjectChanged, this,
                [this] { Composing_ = false; });
    }
}

KeyMatcher::~KeyMatcher() {
    if (QCoreApplication* const app = QCoreApplication::instance()) {
        app->removeEventFilter(this);
    }
}

void KeyMatcher::ObserveLayoutOf(const QKeyEvent& event) {
    const ENativeKeyCodes codes = QtKeyOptions::ForThisPlatform().NativeKeys;
    ObserveLayout(event.key(), event.modifiers(),
                  PhysicalKey(codes, NativeKeyCode(event, codes)));
}

std::optional<KeyChord> KeyMatcher::ChordOf(const QKeyEvent& event) {
    const ENativeKeyCodes codes = QtKeyOptions::ForThisPlatform().NativeKeys;
    const EKey physical = PhysicalKey(codes, NativeKeyCode(event, codes));
    const Qt::KeyboardModifiers modifiers = event.modifiers();
    const int qtKey =
        BindingKey(event.key(), modifiers, physical, NonLatinLayout());
    bool shiftFromBacktab = false;
    QString name = NameOf(qtKey, shiftFromBacktab);
    if (name.isEmpty()) {
        return std::nullopt;
    }
    KeyChord chord;
    chord.Key = std::move(name);
    chord.Shift = modifiers.testFlag(Qt::ShiftModifier) || shiftFromBacktab;
    chord.Alt = modifiers.testFlag(Qt::AltModifier);
    if (HostPlatform() == EPlatform::Mac) {
        // Qt swaps the two on macOS: its Control is Command, its Meta is the
        // Control key.
        chord.Cmd = modifiers.testFlag(Qt::ControlModifier);
        chord.Ctrl = modifiers.testFlag(Qt::MetaModifier);
    } else {
        if (modifiers.testFlag(Qt::MetaModifier)) {
            return std::nullopt;
        }
        chord.Ctrl = modifiers.testFlag(Qt::ControlModifier);
    }
    return MatchForm(std::move(chord));
}

QString KeyMatcher::PanelTypeOf(const QQuickItem* focus) {
    for (const QQuickItem* item = focus; item != nullptr;
         item = item->parentItem()) {
        if (item->objectName() == PANEL_SLOT ||
            item->objectName() == SHELL_PANEL ||
            item->objectName() == SETTINGS_PANEL) {
            // A slot says what it shows: a chat in place of the terminal has
            // the type of the chat, so the keys of the terminal do not act.
            const QString shown = item->property("shownType").toString();
            return shown.isEmpty() ? item->property("panelType").toString()
                                   : shown;
        }
    }
    return {};
}

bool KeyMatcher::InOverlay(const QQuickItem* focus) {
    for (const QQuickItem* item = focus; item != nullptr;
         item = item->parentItem()) {
        if (item->inherits(OVERLAY_CLASS)) {
            return true;
        }
    }
    return false;
}

bool KeyMatcher::EditsText(const KeyChord& chord, const QQuickItem* focus) {
    // Backspace and Delete with Cmd alone (erase to the line start) or Alt
    // alone (erase a word) are the field's own; with Ctrl, or Cmd with Alt,
    // or Shift they are chords of the table, as everywhere. The terminal is
    // not a field: it has its own commands on these chords.
    const bool eraser = chord.Key == QStringLiteral("Backspace") ||
                        chord.Key == QStringLiteral("Delete");
    return eraser && !chord.Shift && !chord.Ctrl && !(chord.Cmd && chord.Alt) &&
           focus != nullptr &&
           qobject_cast<const TerminalItem*>(focus) == nullptr &&
           focus->flags().testFlag(QQuickItem::ItemAcceptsInputMethod);
}

bool KeyMatcher::TakesText(const QQuickItem* focus) {
    return focus != nullptr &&
           (qobject_cast<const TerminalItem*>(focus) != nullptr ||
            focus->flags().testFlag(QQuickItem::ItemAcceptsInputMethod) ||
            focus->inherits(COMBO_BOX_CLASS));
}

bool KeyMatcher::eventFilter(QObject* watched, QEvent* event) {
    switch (event->type()) {
        case QEvent::InputMethod:
            Composing_ = !static_cast<const QInputMethodEvent&>(*event)
                              .preeditString()
                              .isEmpty();
            return false;
        case QEvent::KeyPress:
            ObserveLayoutOf(static_cast<const QKeyEvent&>(*event));
            return OnPress(watched, static_cast<const QKeyEvent&>(*event));
        case QEvent::ShortcutOverride:
            return OnShortcutOverride(watched, static_cast<QKeyEvent&>(*event));
        case QEvent::KeyRelease:
            // The release of a key that was caught goes nowhere. Only the
            // window's copy of the event is looked at: the filter sees one
            // event for each receiver it is delivered to.
            return qobject_cast<QQuickWindow*>(watched) != nullptr &&
                   Held_.remove(static_cast<const QKeyEvent&>(*event).key());
        default:
            return false;
    }
}

const api::KeyBinding* KeyMatcher::Usable(
    const api::KeyBinding* binding) const {
    // A command of the built-in `shell` plugin has no backend: with no handler
    // in the window the request would only come back as -32003, and the key
    // is not ours (a terminal copies on its own, IsCopyShortcut).
    if (binding != nullptr && binding->Source == QStringLiteral("shell") &&
        !Commands_.HasLocal(binding->Command)) {
        return nullptr;
    }
    return binding;
}

const api::KeyBinding* KeyMatcher::BindingOf(const QQuickWindow* window,
                                             const QKeyEvent& event) const {
    if (window == nullptr || Composing_ || !Keymap_.IsLoaded()) {
        return nullptr;
    }
    const std::optional<KeyChord> chord = ChordOf(event);
    if (!chord) {
        return nullptr;
    }
    const QQuickItem* const focus = window->activeFocusItem();
    if (InOverlay(focus)) {
        return nullptr;
    }
    if ((IsBareKey(*chord) && TakesText(focus)) || EditsText(*chord, focus)) {
        return nullptr;
    }
    // A button that has the keyboard is pressed by Enter, the key is not the
    // table's then.
    if (IsBareKey(*chord) && chord->Key == QStringLiteral("Enter") &&
        focus != nullptr && focus->inherits(ABSTRACT_BUTTON_CLASS)) {
        return nullptr;
    }
    const QString panel = PanelTypeOf(focus);
    const api::KeyBinding* binding =
        panel.isEmpty() ? nullptr : Usable(Keymap_.Find(*chord, panel));
    if (binding == nullptr) {
        binding = Usable(Keymap_.Find(*chord, QString()));
    }
    return binding;
}

bool KeyMatcher::OnPress(QObject* watched, const QKeyEvent& event) {
    const api::KeyBinding* const binding =
        BindingOf(qobject_cast<QQuickWindow*>(watched), event);
    if (binding == nullptr) {
        return false;
    }
    Held_.insert(event.key());
    if (event.isAutoRepeat() && !binding->Repeat) {
        return true;
    }
    // A failure is told to the window (the strip), not only to the log.
    Commands_.RunByPerson(binding->Command, binding->Args);
    return true;
}

bool KeyMatcher::OnShortcutOverride(QObject* watched, QKeyEvent& event) {
    // The event goes to the focus object: the item with the active focus, or
    // the window.
    const QQuickWindow* window = qobject_cast<QQuickWindow*>(watched);
    if (window == nullptr) {
        const auto* const item = qobject_cast<QQuickItem*>(watched);
        window = item != nullptr ? item->window() : nullptr;
    }
    if (window == nullptr || window->property(SHORTCUTS_FIRST).toBool() ||
        BindingOf(window, event) == nullptr) {
        return false;
    }
    // Accepted: no Shortcut and no menu item takes the key; it comes as a
    // KeyPress, which runs the command.
    event.accept();
    return true;
}

}  // namespace roost
