#pragma once

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QPointer>
#include <QQmlParserStatus>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantMap>

namespace roost {

class RoostSingleton;

// What the keys section of the settings window (SettingsWindow.qml) needs of
// the key code that QML has not got, a type of the module Roost.Shell: the
// chord of a key press as the table writes it, two spellings of one key made
// equal, and who holds a key now. The window's own platform throughout: its
// copy of the table and its Cmd, Ctrl and Meta. GUI thread only.
//
// The names of the methods are QML's (camelCase), as in src/qml_api.
// NOLINTBEGIN(readability-identifier-naming)
class KeyChords : public QObject, public QQmlParserStatus {
    Q_OBJECT
    QML_ELEMENT
    Q_INTERFACES(QQmlParserStatus)

public:
    explicit KeyChords(QObject* parent = nullptr);

    void classBegin() override {}
    void componentComplete() override;

    // The chord of a QML KeyEvent in the text that the table and the file use
    // ("Cmd+Shift+N", design.md §16), as KeyMatcher::ChordOf names it: the
    // key by the layout and the position, Qt's Control and Meta swapped back
    // on macOS. Empty for a modifier alone, a key the table has no name for,
    // and, on Linux, a key with Super held. Call it from a key handler.
    Q_INVOKABLE QString chordOf(QObject* event) const;

    // The form in which two keys are the same key: the chord of `text` (as
    // the window's platform reads it) in the form of the table's index, in
    // the normal text. Empty when `text` does not parse. `Ctrl+Shift+N` and
    // `shift+ctrl+n` are one; so are `Ctrl++` and `Ctrl+Shift+=`.
    Q_INVOKABLE QString sameKey(const QString& text) const;

    // The chord that a plugin's keybinding gives on the window's platform,
    // in the text roostd keys its registry by (`Keys_`: the chord as the
    // table writes it, with no MatchForm), or empty when roostd binds none
    // for it. `key` and `mac` are the fields of the binding, undefined or
    // not a string when absent. roostd's rule (`ChooseKeyChord`): `key` is
    // read by Linux rules and `mac` by Mac rules, an error in either one
    // rejects the binding on every platform, then the field of this platform
    // acts (`mac` on macOS when there is one, else `key`; Linux: `key`). Also
    // empty for a bare key (no Cmd, Ctrl or Alt, and not F1 to F24) with an
    // empty `when`, which roostd does not bind either; `when` is passed so
    // that one call answers whether the binding acts.
    Q_INVOKABLE QString actingChord(const QVariant& key, const QVariant& mac,
                                    const QString& when) const;

    // The keys of a chord text, each one apart, for the keycaps of a row:
    // "Cmd+Shift+=" is ["Cmd", "Shift", "="], "Cmd++" is ["Cmd", "+"]. The
    // text is not checked, and no platform reads it.
    Q_INVOKABLE QStringList parts(const QString& text) const;

    // The binding of the table that holds `chordText` in the panel type
    // `when` (empty: for any panel): {command, args, source, key}, or an
    // empty map when no one holds it, the table is not loaded or the text
    // does not parse. `key` is the chord as the table writes it.
    Q_INVOKABLE QVariantMap holder(const QString& chordText,
                                   const QString& when) const;

private:
    QPointer<RoostSingleton> Singleton_;
};
// NOLINTEND(readability-identifier-naming)

}  // namespace roost
