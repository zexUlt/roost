#include "roost/palette_model.hpp"

#include <QJSEngine>
#include <QJsonArray>
#include <QQmlEngine>
#include <QStringList>

#include <optional>
#include <utility>

#include "api/keymap_service.hpp"
#include "qml_api/roost_singleton.hpp"

namespace roost {

using namespace Qt::StringLiterals;

namespace {

const QString USER = QStringLiteral("user");

// One entry of the keymap table, its key parsed.
struct TableKey {
    KeyChord Chord;
    // The key as the table writes it.
    QString Text;
    QString When;
    QString Command;
    QString Source;
};

// The pair that a key is in the table: the chord in the form that keys are
// compared in, and the panel type, which cannot hold a NUL.
QString PairOf(const KeyChord& chord, const QString& when) {
    return WriteKeyChord(MatchForm(chord)) + QChar(u'\0') + when;
}

// A key as a person reads it.
QString Describe(const KeyChord& chord, const QString& when) {
    const QString text = WriteKeyChord(chord);
    return when.isEmpty() ? text
                          : QStringLiteral("%1 (when %2)").arg(text, when);
}

bool IsLetter(const QString& key) {
    return key.size() == 1 && key.front().isLetter();
}

// The keys of text editing: the program's input line moves and deletes with
// them.
bool IsEditingKey(const QString& key) {
    return key == u"Left"_s || key == u"Right"_s || key == u"Up"_s ||
           key == u"Down"_s || key == u"Home"_s || key == u"End"_s ||
           key == u"Backspace"_s || key == u"Delete"_s;
}

// The panel type of the built-in terminal, as `when` names it.
constexpr QLatin1StringView TERMINAL_PANEL{"terminal.view"};

// Whether the key is one that the terminal needs (design.md §16, "Ввод
// текста"): Ctrl with a letter is a control character for the program, and
// Alt with a letter types a character on macOS; a key of text editing (an
// arrow, Home, End, Backspace, Delete) with Cmd, Ctrl or Alt is what the
// program's input line is moved by. Only a key that is active in the terminal
// can take it from there.
bool CapturesInput(const TableKey& key, EPlatform platform) {
    if (!key.When.isEmpty() && key.When != TERMINAL_PANEL) {
        return false;
    }
    if (IsEditingKey(key.Chord.Key)) {
        return key.Chord.Cmd || key.Chord.Ctrl || key.Chord.Alt;
    }
    if (!IsLetter(key.Chord.Key)) {
        return false;
    }
    // With Cmd, Alt types nothing: Cmd+Alt+Z takes no character.
    return key.Chord.Ctrl ||
           (platform == EPlatform::Mac && key.Chord.Alt && !key.Chord.Cmd);
}

// "pb", "pb and pc", "pb, pc and pd".
QString JoinNames(const QStringList& names) {
    if (names.size() == 1) {
        return names.front();
    }
    return names.mid(0, names.size() - 1).join(QStringLiteral(", ")) +
           QStringLiteral(" and ") + names.back();
}

// What a row says of a key that several plugins bind: the first one keeps it.
QString ConflictSentence(const QString& key, const QString& winner,
                         const QStringList& losers) {
    return QStringLiteral("%1 is bound by %2: %3 keeps it, %4 %5 ignored")
        .arg(key, JoinNames(QStringList{winner} + losers), winner,
             JoinNames(losers),
             losers.size() == 1 ? QStringLiteral("is") : QStringLiteral("are"));
}

void AddSentence(QString& all, const QString& sentence) {
    if (!all.isEmpty()) {
        all += QStringLiteral("; ");
    }
    all += sentence;
}

// The title that the menu bar of macOS shows for the window's own commands
// instead of the manifest's: "" for any other command. The bar has these as
// fixed items, so that they work without roostd; Cocoa takes an item whose
// text starts with "About" or "Settings" for the one of the application menu.
QString FixedTitle(const QString& command) {
    if (command == u"shell.about"_s) {
        return u"About roost"_s;
    }
    if (command == u"shell.settings"_s) {
        return u"Settings…"_s;
    }
    if (command == u"shell.palette"_s) {
        return u"Command Palette…"_s;
    }
    if (command == u"shell.reportBug"_s) {
        return u"Report a Bug…"_s;
    }
    return {};
}

// The menu of the bar that holds a command, by its id; a command of a plugin
// that no line below names goes to Session, as the plugins that start a kind
// of session do.
QString MenuOf(const QString& command) {
    if (command == u"shell.about"_s || command == u"shell.settings"_s) {
        return u"roost"_s;
    }
    if (command == u"shell.reportBug"_s) {
        return u"Help"_s;
    }
    if (command == u"shell.palette"_s || command == u"layout.toggleLists"_s ||
        command.startsWith(u"logs."_s) ||
        command.startsWith(u"terminal.font"_s)) {
        return u"View"_s;
    }
    // The panels and what acts on the focused one.
    if (command.startsWith(u"layout."_s) ||
        command.startsWith(u"terminal."_s) || command == u"shell.focusList"_s) {
        return u"Window"_s;
    }
    return u"Session"_s;
}

// The text of a menu item: the key follows the title after two spaces and is
// text only (a tab or a shortcut would make a key equivalent of it), then the
// marks that the palette gives the row: the key that loses a conflict, the key
// that keymap.json changed, the key that a key of a panel shadows there. `&`
// is the mnemonic mark of Qt.
QString MenuTextOf(const QString& title, const QString& key, bool conflict,
                   bool overridden, bool shadowed) {
    QString text = title;
    text.replace(u'&', u"&&"_s);
    if (!key.isEmpty()) {
        QString shownKey = key;
        shownKey.replace(u'&', u"&&"_s);
        text += u"  "_s + shownKey;
    }
    if (conflict) {
        text += u"  (conflict)"_s;
    }
    if (overridden) {
        text += u"  (keymap.json)"_s;
    }
    if (shadowed) {
        text += u"  (shadowed)"_s;
    }
    return text;
}

}  // namespace

PaletteModel::PaletteModel(QObject* parent) : QAbstractListModel(parent) {}

std::vector<PaletteModel::Entry> PaletteModel::BuildEntries(
    const QJsonObject& plugins, const QJsonObject& keymap, EPlatform platform) {
    // The table, by pair and by command.
    std::vector<TableKey> table;
    QHash<QString, int> byPair;
    QHash<QString, QList<int>> byCommand;
    for (const QJsonValue& value : keymap.value(u"bindings"_s).toArray()) {
        const QJsonObject binding = value.toObject();
        const QString text = binding.value(u"key"_s).toString();
        const auto chord = ParseKeyChord(text, platform);
        const QString command = binding.value(u"command"_s).toString();
        if (!chord || command.isEmpty()) {
            continue;
        }
        const int index = static_cast<int>(table.size());
        table.push_back(
            TableKey{.Chord = *chord,
                     .Text = text,
                     .When = binding.value(u"when"_s).toString(),
                     .Command = command,
                     .Source = binding.value(u"source"_s).toString()});
        byPair.insert(PairOf(*chord, table.back().When), index);
        byCommand[command].append(index);
    }

    // The commands, in the order of the plugins and then of the manifest.
    std::vector<Entry> entries;
    QHash<QString, int> byId;
    const QJsonArray pluginList = plugins.value(u"plugins"_s).toArray();
    for (const QJsonValue& value : pluginList) {
        const QJsonObject plugin = value.toObject();
        const QString pluginId = plugin.value(u"id"_s).toString();
        const QJsonArray commands = plugin.value(u"contributes"_s)
                                        .toObject()
                                        .value(u"commands"_s)
                                        .toArray();
        for (const QJsonValue& item : commands) {
            const QJsonObject command = item.toObject();
            const QString id = command.value(u"id"_s).toString();
            if (id.isEmpty() || byId.contains(id)) {
                continue;
            }
            Entry entry;
            entry.CommandId = id;
            entry.Title = command.value(u"title"_s).toString(id);
            entry.Plugin = pluginId;
            byId.insert(id, static_cast<int>(entries.size()));
            entries.push_back(std::move(entry));
        }
    }

    // What the table says of each command's keys.
    for (Entry& entry : entries) {
        QStringList keys;
        QStringList plainKeys;
        for (const int index : byCommand.value(entry.CommandId)) {
            const TableKey& key = table[static_cast<std::size_t>(index)];
            if (!plainKeys.contains(key.Text)) {
                plainKeys.append(key.Text);
            }
            keys.append(key.When.isEmpty() ? key.Text
                                           : QStringLiteral("%1 (%2)").arg(
                                                 key.Text, key.When));
            entry.Overridden = entry.Overridden || key.Source == USER;
            entry.CapturesInput =
                entry.CapturesInput || CapturesInput(key, platform);
        }
        entry.Key = keys.join(QStringLiteral(", "));
        // The menu names no panel type: an internal id says nothing there.
        entry.MenuKey = plainKeys.join(QStringLiteral(", "));
        entry.Fixed = !FixedTitle(entry.CommandId).isEmpty();
        entry.Menu = MenuOf(entry.CommandId);
    }

    // A key without a panel type that a key of a panel type has too (in
    // MatchForm) does not work in that panel: the window looks the pair with
    // the panel type up first (design.md §16, "Разрешение"). The row of the
    // key says where, and who has it there.
    QHash<QString, QList<int>> inPanels;
    for (std::size_t index = 0; index < table.size(); ++index) {
        if (!table[index].When.isEmpty()) {
            inPanels[PairOf(table[index].Chord, {})].append(
                static_cast<int>(index));
        }
    }
    for (const TableKey& key : table) {
        const auto own = byId.constFind(key.Command);
        const auto panels = inPanels.constFind(PairOf(key.Chord, {}));
        if (!key.When.isEmpty() || own == byId.constEnd() ||
            panels == inPanels.constEnd()) {
            continue;
        }
        for (const int panel : *panels) {
            const TableKey& holder = table[static_cast<std::size_t>(panel)];
            if (holder.Command == key.Command) {
                continue;
            }
            const auto holderEntry = byId.constFind(holder.Command);
            AddSentence(
                entries[static_cast<std::size_t>(*own)].Shadowed,
                QStringLiteral("%1 is shadowed in %2 by %3")
                    .arg(key.Text, holder.When,
                         holderEntry == byId.constEnd()
                             ? holder.Command
                             : entries[static_cast<std::size_t>(*holderEntry)]
                                   .Title));
        }
    }

    // The keys that the manifests ask for, against the table: the loser of a
    // conflict and the key that keymap.json took are not in the table under
    // their command, so they are found from the manifest. The losers of one
    // key are collected first: the key has one sentence, which the winner and
    // every loser get.
    struct Conflict {
        QString Key;
        QString Winner;
        QString WinnerCommand;
        QStringList Losers;
        QList<int> Rows;
    };
    std::vector<Conflict> conflicts;
    QHash<QString, int> conflictOf;
    for (const QJsonValue& value : pluginList) {
        const QJsonObject plugin = value.toObject();
        const QString pluginId = plugin.value(u"id"_s).toString();
        const QJsonArray bindings = plugin.value(u"contributes"_s)
                                        .toObject()
                                        .value(u"keybindings"_s)
                                        .toArray();
        for (const QJsonValue& item : bindings) {
            const QJsonObject binding = item.toObject();
            const QString command = binding.value(u"command"_s).toString();
            const auto own = byId.constFind(command);
            if (own == byId.constEnd()) {
                continue;
            }
            const auto stringOf =
                [&binding](const QString& name) -> std::optional<QString> {
                const QJsonValue field = binding.value(name);
                if (!field.isString()) {
                    return std::nullopt;
                }
                return field.toString();
            };
            const auto chord = ChooseKeyChord(stringOf(u"key"_s),
                                              stringOf(u"mac"_s), platform);
            if (!chord || !*chord) {
                continue;
            }
            const QString when = binding.value(u"when"_s).toString();
            const auto taken = byPair.constFind(PairOf(**chord, when));
            if (taken == byPair.constEnd()) {
                continue;
            }
            const TableKey& holder = table[static_cast<std::size_t>(*taken)];
            if (holder.Source == pluginId) {
                continue;
            }
            Entry& mine = entries[static_cast<std::size_t>(*own)];
            if (holder.Source == USER) {
                mine.Overridden = true;
                continue;
            }
            const QString pair = PairOf(**chord, when);
            auto found = conflictOf.find(pair);
            if (found == conflictOf.end()) {
                found =
                    conflictOf.insert(pair, static_cast<int>(conflicts.size()));
                conflicts.push_back(Conflict{
                    .Key = Describe(**chord, when),
                    .Winner = holder.Source,
                    .WinnerCommand = holder.Command,
                    .Losers = {},
                    .Rows = {},
                });
            }
            Conflict& conflict = conflicts[static_cast<std::size_t>(*found)];
            if (!conflict.Losers.contains(pluginId)) {
                conflict.Losers.append(pluginId);
            }
            if (!conflict.Rows.contains(*own)) {
                conflict.Rows.append(*own);
            }
        }
    }
    for (const Conflict& conflict : conflicts) {
        const QString sentence =
            ConflictSentence(conflict.Key, conflict.Winner, conflict.Losers);
        for (const int row : conflict.Rows) {
            AddSentence(entries[static_cast<std::size_t>(row)].Conflict,
                        sentence);
        }
        if (const auto winner = byId.constFind(conflict.WinnerCommand);
            winner != byId.constEnd()) {
            AddSentence(entries[static_cast<std::size_t>(*winner)].Conflict,
                        sentence);
        }
    }
    // The marks are known now.
    for (Entry& entry : entries) {
        const QString fixedTitle = FixedTitle(entry.CommandId);
        entry.MenuText =
            MenuTextOf(entry.Fixed ? fixedTitle : entry.Title, entry.MenuKey,
                       !entry.Conflict.isEmpty(), entry.Overridden,
                       !entry.Shadowed.isEmpty());
    }
    return entries;
}

bool PaletteModel::Matches(const QString& pattern, const QString& text) {
    const QString wanted = pattern.toLower();
    const QString haystack = text.toLower();
    qsizetype next = 0;
    for (const QChar letter : wanted) {
        next = haystack.indexOf(letter, next);
        if (next < 0) {
            return false;
        }
        ++next;
    }
    return true;
}

void PaletteModel::SetApi(api::Api* api) {
    for (const QMetaObject::Connection& connection : Connections_) {
        disconnect(connection);
    }
    Connections_.clear();
    Api_ = api;
    if (Api_ != nullptr) {
        Connections_.append(connect(&Api_->Plugins(),
                                    &api::PluginService::Changed, this,
                                    &PaletteModel::Rebuild));
        Connections_.append(connect(&Api_->Keymap(),
                                    &api::KeymapService::Changed, this,
                                    &PaletteModel::Rebuild));
    }
    Rebuild();
}

void PaletteModel::componentComplete() {
    if (Api_ != nullptr) {
        return;
    }
    QQmlEngine* engine = qmlEngine(this);
    if (engine == nullptr) {
        return;
    }
    auto* singleton =
        engine->singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
    if (singleton != nullptr && singleton->api() != nullptr) {
        SetApi(singleton->api());
    }
}

int PaletteModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(Shown_.size());
}

QVariant PaletteModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() < 0 ||
        index.row() >= static_cast<int>(Shown_.size())) {
        return {};
    }
    const Entry& entry = Entries_[static_cast<std::size_t>(
        Shown_[static_cast<std::size_t>(index.row())])];
    switch (role) {
        case CommandIdRole:
            return entry.CommandId;
        case TitleRole:
            return entry.Title;
        case PluginRole:
            return entry.Plugin;
        case KeyRole:
            return entry.Key;
        case ConflictRole:
            return entry.Conflict;
        case OverriddenRole:
            return entry.Overridden;
        case CapturesInputRole:
            return entry.CapturesInput;
        case ShadowedRole:
            return entry.Shadowed;
        case MenuRole:
            return entry.Menu;
        case MenuTextRole:
            return entry.MenuText;
        case FixedRole:
            return entry.Fixed;
        default:
            return {};
    }
}

QHash<int, QByteArray> PaletteModel::roleNames() const {
    return {
        {CommandIdRole, "commandId"},
        {TitleRole, "title"},
        {PluginRole, "plugin"},
        {KeyRole, "key"},
        {ConflictRole, "conflict"},
        {OverriddenRole, "overridden"},
        {CapturesInputRole, "capturesInput"},
        {ShadowedRole, "shadowed"},
        {MenuRole, "menu"},
        {MenuTextRole, "menuText"},
        {FixedRole, "fixed"},
    };
}

void PaletteModel::setMenu(const QString& menu) {
    if (menu == Menu_) {
        return;
    }
    beginResetModel();
    Menu_ = menu;
    Shown_ = Shown();
    endResetModel();
    emit menuChanged();
}

QString PaletteModel::menuTextOf(const QString& commandId) const {
    for (const Entry& entry : Entries_) {
        if (entry.CommandId == commandId) {
            return entry.MenuText;
        }
    }
    // Not declared (no roostd, no plugin `shell` yet): the fixed item still
    // has its text, without a key.
    return MenuTextOf(FixedTitle(commandId), {}, false, false, false);
}

QString PaletteModel::keyOf(const QString& commandId) const {
    for (const Entry& entry : Entries_) {
        if (entry.CommandId == commandId) {
            return entry.Key;
        }
    }
    return {};
}

void PaletteModel::setFilter(const QString& filter) {
    if (filter == Filter_) {
        return;
    }
    beginResetModel();
    Filter_ = filter;
    Shown_ = Shown();
    endResetModel();
    emit filterChanged();
}

QString PaletteModel::commandAt(int row) const {
    if (row < 0 || row >= static_cast<int>(Shown_.size())) {
        return {};
    }
    return Entries_[static_cast<std::size_t>(
                        Shown_[static_cast<std::size_t>(row)])]
        .CommandId;
}

int PaletteModel::rowOf(const QString& commandId) const {
    for (std::size_t row = 0; row < Shown_.size(); ++row) {
        if (Entries_[static_cast<std::size_t>(Shown_[row])].CommandId ==
            commandId) {
            return static_cast<int>(row);
        }
    }
    return -1;
}

void PaletteModel::Rebuild() {
    const int before = total();
    beginResetModel();
    if (Api_ != nullptr) {
        Entries_ = BuildEntries(Api_->Plugins().Plugins(),
                                Api_->Keymap().Table(), HostPlatform());
    } else {
        Entries_.clear();
    }
    Shown_ = Shown();
    endResetModel();
    if (total() != before) {
        emit totalChanged();
    }
    ++Revision_;
    emit rebuilt();
}

std::vector<int> PaletteModel::Shown() const {
    std::vector<int> shown;
    for (std::size_t index = 0; index < Entries_.size(); ++index) {
        const Entry& entry = Entries_[index];
        if (!Menu_.isEmpty() && (entry.Menu != Menu_ || entry.Fixed)) {
            continue;
        }
        if (Matches(Filter_, entry.Title) ||
            Matches(Filter_, entry.CommandId)) {
            shown.push_back(static_cast<int>(index));
        }
    }
    return shown;
}

}  // namespace roost
