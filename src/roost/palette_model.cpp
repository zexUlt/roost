#include "roost/palette_model.hpp"

#include <QJSEngine>
#include <QJsonArray>
#include <QKeyCombination>
#include <QKeySequence>
#include <QQmlEngine>
#include <QStringList>

#include <algorithm>
#include <array>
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
// The terminal of the shell area (ShellArea.qml): the same needs.
constexpr QLatin1StringView SHELL_PANEL{"terminal.shell"};

// Whether the key is one that the terminal needs (design.md §16, "Ввод
// текста"): Ctrl with a letter is a control character for the program, and
// Alt with a letter types a character on macOS; a key of text editing (an
// arrow, Home, End, Backspace, Delete) with Cmd, Ctrl or Alt is what the
// program's input line is moved by. Only a key that is active in the terminal
// can take it from there.
bool CapturesInput(const TableKey& key, EPlatform platform) {
    if (!key.When.isEmpty() && key.When != TERMINAL_PANEL &&
        key.When != SHELL_PANEL) {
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

// The window's own commands that the menu bar of macOS has as fixed items
// (Main.qml), so that they work without roostd: their menu and the title of
// the item, which the manifest does not give. Cocoa takes an item whose text
// starts with "About" or "Settings" for the one of the application menu.
struct FixedItem {
    QLatin1StringView Command;
    QLatin1StringView Menu;
    QString Title;
};

const std::array<FixedItem, 6>& FixedItems() {
    static const std::array<FixedItem, 6> FIXED_ITEMS{{
        {.Command = "shell.about"_L1,
         .Menu = "roost"_L1,
         .Title = u"About roost"_s},
        {.Command = "shell.settings"_L1,
         .Menu = "roost"_L1,
         .Title = u"Settings…"_s},
        {.Command = "terminal.copy"_L1, .Menu = "Edit"_L1, .Title = u"Copy"_s},
        {.Command = "terminal.paste"_L1,
         .Menu = "Edit"_L1,
         .Title = u"Paste"_s},
        {.Command = "shell.palette"_L1,
         .Menu = "View"_L1,
         .Title = u"Command Palette…"_s},
        {.Command = "shell.reportBug"_L1,
         .Menu = "Help"_L1,
         .Title = u"Report a Bug…"_s},
    }};
    return FIXED_ITEMS;
}

const FixedItem* FixedOf(const QString& command) {
    for (const FixedItem& item : FixedItems()) {
        if (item.Command == command) {
            return &item;
        }
    }
    return nullptr;
}

// The menus of the bar that a command may name in `menu`, and the value that
// keeps it out of the bar.
constexpr std::array<QLatin1StringView, 5> DECLARED_MENUS{
    "Edit"_L1, "View"_L1, "Session"_L1, "Window"_L1, "Help"_L1};
constexpr QLatin1StringView DEFAULT_MENU{"Session"};

// The menu of the bar that a command declares (`menu` of its entry in
// contributes.commands): one of DECLARED_MENUS, NO_MENU, or Session for a
// command that names none or a menu the bar has not.
QString MenuOf(const QJsonObject& command) {
    const QString declared = command.value(u"menu"_s).toString();
    if (declared == PaletteModel::NO_MENU ||
        std::ranges::find(DECLARED_MENUS, declared) != DECLARED_MENUS.end()) {
        return declared;
    }
    return DEFAULT_MENU;
}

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

// The key of the table as the menu bar shows it in its key column: the text
// of the sequence that Qt makes the key equivalent of the native item from
// (QCocoaMenuItem::mergeAccel reads the text after a tab as NativeText), with
// the glyphs of macOS there ("⇧⌘D"). Qt's Control is Command on macOS and
// its Meta the Control key. "" for a key Qt has no key for, and on macOS for
// Delete (the forward delete): Qt gives its item the delete character
// (QCocoaMenuItem::sync), which AppKit matches with the Backspace key, so the
// item would run on another key than the table's. The palette and the page
// Keys show it; the menus of Linux, drawn by Qt, show it too.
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

// The text of a menu item: the title, and after a tab the key of the key
// column. The marks of the palette (a conflict, keymap.json, a shadowed key)
// are not there: a native item is no place for a problem, the palette and the
// strip show them. `&` is the mnemonic mark of Qt.
QString MenuTextOf(const QString& title, const QString& key) {
    QString text = title;
    text.replace(u'&', u"&&"_s);
    if (!key.isEmpty()) {
        text += u'\t' + key;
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
            // An internal command is called by code, never by a person.
            if (id.isEmpty() || byId.contains(id) ||
                command.value(u"internal"_s).toBool()) {
                continue;
            }
            Entry entry;
            entry.CommandId = id;
            entry.Title = command.value(u"title"_s).toString(id);
            entry.Plugin = pluginId;
            entry.Experimental = plugin.value(u"experimental"_s).toBool();
            if (const FixedItem* fixed = FixedOf(id)) {
                entry.Fixed = true;
                entry.Menu = fixed->Menu;
                entry.MenuTitle = fixed->Title;
            } else {
                entry.Menu = MenuOf(command);
                entry.MenuTitle = command.value(u"menuTitle"_s).toString();
                if (entry.MenuTitle.isEmpty()) {
                    entry.MenuTitle = entry.Title;
                }
            }
            entry.MenuGroup = command.value(u"menuGroup"_s).toString();
            byId.insert(id, static_cast<int>(entries.size()));
            entries.push_back(std::move(entry));
        }
    }

    // What the table says of each command's keys. The key column of the menu
    // has one key of those it can show (MenuKeyOf): the first one without a
    // panel type, else the first one. A command whose every key has a panel
    // type is the command of those panels.
    for (Entry& entry : entries) {
        QStringList keys;
        const TableKey* columnKey = nullptr;
        bool everywhere = false;
        for (const int index : byCommand.value(entry.CommandId)) {
            const TableKey& key = table[static_cast<std::size_t>(index)];
            const bool shown = !MenuKeyOf(key.Chord, platform).isEmpty();
            if (shown && (columnKey == nullptr ||
                          (!columnKey->When.isEmpty() && key.When.isEmpty()))) {
                columnKey = &key;
            }
            keys.append(key.When.isEmpty() ? key.Text
                                           : QStringLiteral("%1 (%2)").arg(
                                                 key.Text, key.When));
            everywhere = everywhere || key.When.isEmpty();
            if (!key.When.isEmpty() && !entry.MenuPanels.contains(key.When)) {
                entry.MenuPanels.append(key.When);
            }
            entry.Overridden = entry.Overridden || key.Source == USER;
            entry.CapturesInput =
                entry.CapturesInput || CapturesInput(key, platform);
        }
        if (everywhere) {
            entry.MenuPanels.clear();
        }
        entry.Key = keys.join(QStringLiteral(", "));
        if (columnKey != nullptr) {
            entry.MenuKey = MenuKeyOf(columnKey->Chord, platform);
        }
        entry.MenuText = MenuTextOf(entry.MenuTitle, entry.MenuKey);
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
    const int shown = Shown_[static_cast<std::size_t>(index.row())];
    if (shown == SEPARATOR) {
        return role == SeparatorRole ? QVariant(true) : QVariant();
    }
    const Entry& entry = Entries_[static_cast<std::size_t>(shown)];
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
        case MenuGroupRole:
            return entry.MenuGroup;
        case MenuTitleRole:
            return entry.MenuTitle;
        case MenuPanelsRole:
            return entry.MenuPanels;
        case SeparatorRole:
            return false;
        case ExperimentalRole:
            return entry.Experimental;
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
        {MenuGroupRole, "menuGroup"},
        {MenuTitleRole, "menuTitle"},
        {MenuPanelsRole, "menuPanels"},
        {SeparatorRole, "separator"},
        {ExperimentalRole, "experimental"},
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

int PaletteModel::total() const {
    return static_cast<int>(
        std::ranges::count_if(Entries_, [this](const Entry& entry) {
            return !Hidden_.contains(entry.CommandId);
        }));
}

void PaletteModel::setHiddenCommands(const QStringList& hidden) {
    if (hidden == Hidden_) {
        return;
    }
    const int before = total();
    beginResetModel();
    Hidden_ = hidden;
    Shown_ = Shown();
    endResetModel();
    if (total() != before) {
        emit totalChanged();
    }
    emit hiddenCommandsChanged();
}

void PaletteModel::setLeadingSeparator(bool leading) {
    if (leading == LeadingSeparator_) {
        return;
    }
    beginResetModel();
    LeadingSeparator_ = leading;
    Shown_ = Shown();
    endResetModel();
    emit separatorsChanged();
}

void PaletteModel::setTrailingSeparator(bool trailing) {
    if (trailing == TrailingSeparator_) {
        return;
    }
    beginResetModel();
    TrailingSeparator_ = trailing;
    Shown_ = Shown();
    endResetModel();
    emit separatorsChanged();
}

QString PaletteModel::menuTextOf(const QString& commandId) const {
    for (const Entry& entry : Entries_) {
        if (entry.CommandId == commandId) {
            return entry.MenuText;
        }
    }
    // Not declared (no roostd, no plugin `shell` yet): the fixed item still
    // has its text, without a key.
    const FixedItem* fixed = FixedOf(commandId);
    return fixed == nullptr ? QString() : MenuTextOf(fixed->Title, {});
}

QString PaletteModel::keyOf(const QString& commandId) const {
    for (const Entry& entry : Entries_) {
        if (entry.CommandId == commandId) {
            return entry.Key;
        }
    }
    return {};
}

QString PaletteModel::menuKeyOf(const QString& commandId) const {
    for (const Entry& entry : Entries_) {
        if (entry.CommandId == commandId) {
            return entry.MenuKey;
        }
    }
    return {};
}

QStringList PaletteModel::menuPanelsOf(const QString& commandId) const {
    for (const Entry& entry : Entries_) {
        if (entry.CommandId == commandId) {
            return entry.MenuPanels;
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
    if (row < 0 || row >= static_cast<int>(Shown_.size()) ||
        Shown_[static_cast<std::size_t>(row)] == SEPARATOR) {
        return {};
    }
    return Entries_[static_cast<std::size_t>(
                        Shown_[static_cast<std::size_t>(row)])]
        .CommandId;
}

int PaletteModel::rowOf(const QString& commandId) const {
    for (std::size_t row = 0; row < Shown_.size(); ++row) {
        if (Shown_[row] != SEPARATOR &&
            Entries_[static_cast<std::size_t>(Shown_[row])].CommandId ==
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
    if (Menu_.isEmpty()) {
        for (std::size_t index = 0; index < Entries_.size(); ++index) {
            const Entry& entry = Entries_[index];
            if (!Hidden_.contains(entry.CommandId) &&
                (Matches(Filter_, entry.Title) ||
                 Matches(Filter_, entry.CommandId))) {
                shown.push_back(static_cast<int>(index));
            }
        }
        return shown;
    }
    // A menu: its groups in the order of their first command, the commands of
    // a group in their order, a separator between two groups.
    QStringList groups;
    QHash<QString, std::vector<int>> byGroup;
    for (std::size_t index = 0; index < Entries_.size(); ++index) {
        const Entry& entry = Entries_[index];
        if (entry.Menu != Menu_ || entry.Fixed ||
            Hidden_.contains(entry.CommandId) ||
            !(Matches(Filter_, entry.Title) ||
              Matches(Filter_, entry.CommandId))) {
            continue;
        }
        if (!byGroup.contains(entry.MenuGroup)) {
            groups.append(entry.MenuGroup);
        }
        byGroup[entry.MenuGroup].push_back(static_cast<int>(index));
    }
    if (groups.isEmpty()) {
        return shown;
    }
    if (LeadingSeparator_) {
        shown.push_back(SEPARATOR);
    }
    for (const QString& group : groups) {
        if (group != groups.front()) {
            shown.push_back(SEPARATOR);
        }
        const std::vector<int>& members = byGroup[group];
        shown.insert(shown.end(), members.begin(), members.end());
    }
    if (TrailingSeparator_) {
        shown.push_back(SEPARATOR);
    }
    return shown;
}

}  // namespace roost
