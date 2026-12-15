#include "qml_api/menu_key.hpp"

#include <QHash>
#include <QJsonObject>
#include <QKeyCombination>
#include <QKeySequence>

namespace roost {

using namespace Qt::StringLiterals;

namespace {

// The Qt key of a key of the table, by its name (ParseKeyChord's): a named
// key, F1 to F24, or one character; 0 for none.
int QtKeyOf(const QString& name) {
    static const QHash<QString, int> NAMED_KEYS{
        {u"Left"_s, Qt::Key_Left},
        {u"Right"_s, Qt::Key_Right},
        {u"Up"_s, Qt::Key_Up},
        {u"Down"_s, Qt::Key_Down},
        {u"Home"_s, Qt::Key_Home},
        {u"End"_s, Qt::Key_End},
        {u"PageUp"_s, Qt::Key_PageUp},
        {u"PageDown"_s, Qt::Key_PageDown},
        {u"Insert"_s, Qt::Key_Insert},
        {u"Delete"_s, Qt::Key_Delete},
        {u"Backspace"_s, Qt::Key_Backspace},
        {u"Enter"_s, Qt::Key_Return},
        {u"Tab"_s, Qt::Key_Tab},
        {u"Space"_s, Qt::Key_Space},
        {u"Escape"_s, Qt::Key_Escape},
    };
    if (const auto found = NAMED_KEYS.constFind(name);
        found != NAMED_KEYS.cend()) {
        return *found;
    }
    if (name.size() > 1 && name.front() == u'F') {
        bool number = false;
        const int index = name.mid(1).toInt(&number);
        constexpr int lastFunctionKey = 24;
        if (number && index >= 1 && index <= lastFunctionKey) {
            return Qt::Key_F1 + index - 1;
        }
        return 0;
    }
    return name.size() == 1 ? name.front().toUpper().unicode() : 0;
}

}  // namespace

QString MenuKeyOf(const KeyChord& chord, EPlatform platform) {
    const int key = QtKeyOf(chord.Key);
    if (key == 0 || (platform == EPlatform::Mac && key == Qt::Key_Delete)) {
        return {};
    }
    Qt::KeyboardModifiers modifiers;
    if (platform == EPlatform::Mac) {
        modifiers.setFlag(Qt::ControlModifier, chord.Cmd);
        modifiers.setFlag(Qt::MetaModifier, chord.Ctrl);
    } else {
        modifiers.setFlag(Qt::ControlModifier, chord.Ctrl);
    }
    modifiers.setFlag(Qt::AltModifier, chord.Alt);
    modifiers.setFlag(Qt::ShiftModifier, chord.Shift);
    return QKeySequence(QKeyCombination(modifiers, static_cast<Qt::Key>(key)))
        .toString(QKeySequence::NativeText);
}

QString MenuKeyOfCommand(const QJsonArray& bindings, const QString& command,
                         EPlatform platform) {
    QString found;
    bool foundHasPanel = true;
    for (const QJsonValue& value : bindings) {
        const QJsonObject binding = value.toObject();
        if (binding.value(u"command"_s).toString() != command) {
            continue;
        }
        const auto chord =
            ParseKeyChord(binding.value(u"key"_s).toString(), platform);
        const QString shown = chord ? MenuKeyOf(*chord, platform) : QString();
        const bool hasPanel = !binding.value(u"when"_s).toString().isEmpty();
        if (!shown.isEmpty() &&
            (found.isEmpty() || (foundHasPanel && !hasPanel))) {
            found = shown;
            foundHasPanel = hasPanel;
        }
    }
    return found;
}

}  // namespace roost
