#include "roost/native_menu_bar.hpp"

#include <QChar>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QHash>
#include <QKeySequence>
#include <QTranslator>

#include <array>
#include <cstdint>

using namespace Qt::StringLiterals;

namespace roost {

namespace native_menu {

namespace {

// NSEventModifierFlags (NSEvent.h of AppKit), as numbers: the file is C++.
constexpr quint64 MASK_SHIFT = 1ULL << 17U;
constexpr quint64 MASK_CONTROL = 1ULL << 18U;
constexpr quint64 MASK_OPTION = 1ULL << 19U;
constexpr quint64 MASK_COMMAND = 1ULL << 20U;
constexpr quint64 MASK_NUMERIC_PAD = 1ULL << 21U;

// The characters of AppKit for the named keys (NSEvent.h, NSText.h), as
// QAppleKeyMapper::toCocoaKey gives them to a key equivalent. Return is the
// carriage return and Backspace the backspace character there. Delete (the
// forward delete) is not here: Qt gives it the delete character
// (QCocoaMenuItem::sync, so that the menu shows the glyph), which AppKit
// matches with the Backspace key, so it has no key equivalent of its own.
char16_t CocoaKeyOf(int key) {
    constexpr char16_t firstFunctionKey = 0xF704;
    constexpr int lastFunctionKey = 35;
    if (key >= Qt::Key_F1 && key < Qt::Key_F1 + lastFunctionKey) {
        return static_cast<char16_t>(firstFunctionKey + (key - Qt::Key_F1));
    }
    static const QHash<int, char16_t> NAMED{
        {Qt::Key_Return, 0x0D},     {Qt::Key_Enter, 0x03},
        {Qt::Key_Backspace, 0x08},  {Qt::Key_Tab, 0x09},
        {Qt::Key_Backtab, 0x19},    {Qt::Key_Escape, 0x1B},
        {Qt::Key_Up, 0xF700},       {Qt::Key_Down, 0xF701},
        {Qt::Key_Left, 0xF702},     {Qt::Key_Right, 0xF703},
        {Qt::Key_Insert, 0xF727},   {Qt::Key_Home, 0xF729},
        {Qt::Key_End, 0xF72B},      {Qt::Key_PageUp, 0xF72C},
        {Qt::Key_PageDown, 0xF72D},
    };
    return NAMED.value(key, 0);
}

// How Qt's text heuristic matches a text (detectMenuRole in
// qcocoamenuitem.mm): the start, the end or the whole of it, in any case.
enum class EMatch : std::uint8_t { Start, End, Whole };

struct RoleWord {
    EMatch Match;
    QLatin1StringView Word;
};

// The words of the heuristic of Qt 6.12 (detectMenuRole, roleMap), without the
// translations of Qt: roost loads none. About at the start or the end;
// Config, Preference, Options, Setting, Setup, Quit and Exit at the start;
// Cut, Copy, Paste and Select All as the whole text.
constexpr std::array ROLE_WORDS = {
    RoleWord{EMatch::Start, "About"_L1},
    RoleWord{EMatch::End, "About"_L1},
    RoleWord{EMatch::Start, "Config"_L1},
    RoleWord{EMatch::Start, "Preference"_L1},
    RoleWord{EMatch::Start, "Options"_L1},
    RoleWord{EMatch::Start, "Setting"_L1},
    RoleWord{EMatch::Start, "Setup"_L1},
    RoleWord{EMatch::Start, "Quit"_L1},
    RoleWord{EMatch::Start, "Exit"_L1},
    RoleWord{EMatch::Whole, "Cut"_L1},
    RoleWord{EMatch::Whole, "Copy"_L1},
    RoleWord{EMatch::Whole, "Paste"_L1},
    RoleWord{EMatch::Whole, "Select All"_L1},
};

// Whether the heuristic gives the text of an item a role. It reads the whole
// text, the key after the tab too, without the mnemonic marks.
bool TakesARole(QString text) {
    text.remove(u'&');
    for (const RoleWord& word : ROLE_WORDS) {
        const bool matched =
            word.Match == EMatch::Start
                ? text.startsWith(word.Word, Qt::CaseInsensitive)
            : word.Match == EMatch::End
                ? text.endsWith(word.Word, Qt::CaseInsensitive)
                : text.compare(word.Word, Qt::CaseInsensitive) == 0;
        if (matched) {
            return true;
        }
    }
    return false;
}

}  // namespace

QString WithoutRole(const QString& text) {
    // MUTATION: the text as it is.
    if (!TakesARole(text) || !text.isNull()) {
        return text;
    }
    // U+2060 WORD JOINER: no width and no glyph, not a space (Qt trims
    // nothing, QPlatformTheme::removeMnemonics keeps it). Before the text the
    // heuristic sees no word at the start nor the whole; before the tab (the
    // end of the title, which is all the item shows) no word at the end.
    constexpr QChar joiner(0x2060);
    const qsizetype tab = text.indexOf(u'\t');
    const QString title = tab < 0 ? text : text.first(tab);
    const QString key = tab < 0 ? QString() : text.sliced(tab);
    return joiner + title + joiner + key;
}

std::optional<KeyEquivalent> KeyEquivalentOf(const QString& column) {
    const QKeySequence sequence(column, QKeySequence::NativeText);
    if (sequence.count() != 1 || sequence[0].key() == Qt::Key_unknown) {
        return std::nullopt;
    }
    const int key = sequence[0].key();
    char16_t cocoa = CocoaKeyOf(key);
    if (cocoa == 0) {
        if (key > QChar::LastValidCodePoint ||
            QChar::requiresSurrogates(static_cast<char32_t>(key))) {
            return std::nullopt;
        }
        cocoa =
            static_cast<char16_t>(QChar::toLower(static_cast<char32_t>(key)));
    }
    // Qt's Control is Command on macOS, its Meta the Control key
    // (QAppleKeyMapper::toCocoaModifiers).
    const Qt::KeyboardModifiers modifiers = sequence[0].keyboardModifiers();
    quint64 mask = 0;
    mask |= modifiers.testFlag(Qt::ShiftModifier) ? MASK_SHIFT : 0;
    mask |= modifiers.testFlag(Qt::ControlModifier) ? MASK_COMMAND : 0;
    mask |= modifiers.testFlag(Qt::MetaModifier) ? MASK_CONTROL : 0;
    mask |= modifiers.testFlag(Qt::AltModifier) ? MASK_OPTION : 0;
    mask |= modifiers.testFlag(Qt::KeypadModifier) ? MASK_NUMERIC_PAD : 0;
    return KeyEquivalent{.Key = QString(QChar(cocoa)), .Modifiers = mask};
}

namespace {

// The translation of Qt's title of its Preferences item (UseSettingsTitle);
// nothing else. Empty for Qt (isEmpty), so that installing it sends no
// LanguageChange.
class SettingsTitle final : public QTranslator {
public:
    using QTranslator::QTranslator;

    QString translate(const char* context, const char* sourceText,
                      const char* /*disambiguation*/,
                      int /*n*/) const override {
        if (qstrcmp(context, "MAC_APPLICATION_MENU") == 0 &&
            qstrcmp(sourceText, "Preferences...") == 0) {
            return u"Settings…"_s;
        }
        return {};
    }
};

}  // namespace

void UseSettingsTitle() {
    const QString name = u"roost.settingsTitle"_s;
    QCoreApplication* const app = QCoreApplication::instance();
    if (app == nullptr || app->findChild<QTranslator*>(
                              name, Qt::FindDirectChildrenOnly) != nullptr) {
        return;
    }
    auto* const translator = new SettingsTitle(app);
    translator->setObjectName(name);
    QCoreApplication::installTranslator(translator);
}

}  // namespace native_menu

NativeMenuBar::NativeMenuBar(QObject* parent) : QObject(parent) {
    if (IsCocoa()) {
        native_menu::HideFullScreenItem();
        native_menu::UseSettingsTitle();
        native_menu::KeepAccessibleTitles();
    }
}

bool NativeMenuBar::IsCocoa() {
    return QGuiApplication::platformName() == QStringLiteral("cocoa");
}

QString NativeMenuBar::withoutRole(const QString& text) {
    return native_menu::WithoutRole(text);
}

void NativeMenuBar::adoptWindowsMenu(const QString& title) const {
    if (IsCocoa()) {
        native_menu::AdoptWindowsMenu(title);
    }
}

void NativeMenuBar::bringAllToFront() const {
    if (IsCocoa()) {
        native_menu::BringAllToFront();
    }
}

void NativeMenuBar::minimize() const {
    if (IsCocoa()) {
        native_menu::Minimize();
    }
}

void NativeMenuBar::zoom() const {
    if (IsCocoa()) {
        native_menu::Zoom();
    }
}

void NativeMenuBar::setSettingsKey(const QString& column) const {
    if (IsCocoa()) {
        native_menu::SetSettingsKey(column);
    }
}

MenuKeyFilter::MenuKeyFilter(const api::KeymapService& keymap)
    : Keymap_(keymap) {
    if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
        QCoreApplication::instance()->installNativeEventFilter(this);
        Installed_ = true;
        native_menu::KeepKeyEquivalents();
    }
}

MenuKeyFilter::~MenuKeyFilter() {
    if (Installed_ && QCoreApplication::instance() != nullptr) {
        QCoreApplication::instance()->removeNativeEventFilter(this);
    }
}

bool MenuKeyFilter::nativeEventFilter(const QByteArray& eventType,
                                      void* message, qintptr* /*result*/) {
    // The type of the events that -[NSApplication sendEvent:] filters
    // (qcocoaapplication.mm, qt_filterEvent): inside sendEvent:, so that
    // NSApp.currentEvent is the event, as when Qt hands a press on from a
    // menu. The event dispatcher's own "NSEvent" comes before it
    // (qcocoaeventdispatcher.mm) and is let be.
    return eventType == QByteArrayLiteral("mac_generic_NSEvent") &&
           native_menu::FilterKeyDown(message, Keymap_);
}

}  // namespace roost
