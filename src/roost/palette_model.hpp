#pragma once

#include <QtQml/qqmlregistration.h>
#include <QAbstractListModel>
#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QLatin1StringView>
#include <QList>
#include <QModelIndex>
#include <QQmlParserStatus>
#include <QString>
#include <QStringList>
#include <QVariant>

#include <vector>

#include "api/api.hpp"
#include "core/key_chord.hpp"

namespace roost {

// The rows of the command palette (CommandPalette.qml), a type of the module
// Roost.Shell: the window's own, not part of the plugin API. One row per
// command that the manifests in plugins.list declare (the commands of the
// window are the ones of the built-in plugin `shell`), in the order the
// plugins were loaded and then the manifest's order, with what the window's
// copy of the keymap table says about its key (design.md §16, "Палитра").
//
// Roles: commandId, title, plugin (the id of the plugin that declares the
// command), experimental (that plugin is marked experimental), key (the keys of
// the table that run it, joined by ", "; a key that is active in one panel type
// only has it in parentheses after it: "Ctrl+Alt+L (sessions.list)"), conflict
// (a sentence that names the plugins that bind one key, "" if none), overridden
// (keymap.json took a key of the command or gave it another), capturesInput (a
// key of the command is one that the terminal needs: Ctrl or, on macOS, Alt
// with a letter, active in the terminal), shadowed (a sentence for each key of
// the command without a panel type that a key of a panel type has too:
// "Ctrl+Alt+L is shadowed in sessions.list by <title of the command that has it
// there>", the sentences joined by "; ", "" if none).
//
// The filter keeps the rows whose title or id has the typed letters in order,
// ignoring case; the rows stay in the order above, the filter ranks nothing.
// The rows follow plugins.list and the keymap table: an empty list while
// there is no API. GUI thread only.
//
// The same model feeds the macOS menu bar (Main.qml, design.md §19 "Где искать
// команду"). A command declares its place there in contributes.commands
// (design.md §5): `menu` (Edit, View, Session, Window, Help, or "none" for no
// item; Session when absent), `menuGroup` (the group of the menu, "" when
// absent) and `menuTitle` (the short text of the item, the title when absent).
// The window's own commands that the bar has as fixed items (`fixed`, they
// work without roostd) have their menu and title here. `menuText` is the text
// of the item: the title (without the marks of the palette: they are no title)
// and after a tab the first key of the table in the glyphs of macOS, which Qt
// shows in the key column of the native item (the key equivalent; the press
// still goes to the table, see MenuKeyFilter in native_menu_bar.hpp).
// `menuPanels` are the panel types of the command's keys when every key has
// one (Copy is the terminal's): the item is for those panels only; empty when
// a key has none or the command has no key.
//
// The property `menu` keeps the rows of one menu without the fixed ones: the
// groups in the order of their first command, a separator row (`separator`)
// between two groups, and one before the first and after the last group when
// `leadingSeparator` or `trailingSeparator` is set and the menu has a row.
//
// The names of the methods are QML's (camelCase), as in src/qml_api.
// NOLINTBEGIN(readability-identifier-naming)
class PaletteModel : public QAbstractListModel, public QQmlParserStatus {
    Q_OBJECT
    QML_ELEMENT
    Q_INTERFACES(QQmlParserStatus)
    // What the user typed; "" shows every command.
    Q_PROPERTY(QString filter READ filter WRITE setFilter NOTIFY filterChanged)
    // How many commands there are, whatever the filter.
    Q_PROPERTY(int total READ total NOTIFY totalChanged)
    // Counts the rebuilds; a binding that calls menuTextOf or keyOf reads it,
    // so that it is evaluated again when plugins.list or the table changes.
    Q_PROPERTY(int revision READ revision NOTIFY rebuilt)
    // The menu whose rows are shown ("" for the palette: every row).
    Q_PROPERTY(QString menu READ menu WRITE setMenu NOTIFY menuChanged)
    // A separator row before the first and after the last row of the menu.
    Q_PROPERTY(bool leadingSeparator READ leadingSeparator WRITE
                   setLeadingSeparator NOTIFY separatorsChanged)
    Q_PROPERTY(bool trailingSeparator READ trailingSeparator WRITE
                   setTrailingSeparator NOTIFY separatorsChanged)

    // Command ids that are left out of every row (and of the menus).
    Q_PROPERTY(QStringList hiddenCommands READ hiddenCommands WRITE
                   setHiddenCommands NOTIFY hiddenCommandsChanged)

public:
    enum ERole {
        CommandIdRole = Qt::UserRole + 1,
        TitleRole,
        PluginRole,
        KeyRole,
        ConflictRole,
        OverriddenRole,
        CapturesInputRole,
        ShadowedRole,
        MenuRole,
        MenuTextRole,
        FixedRole,
        MenuGroupRole,
        MenuTitleRole,
        MenuPanelsRole,
        SeparatorRole,
        ExperimentalRole,
    };

    // The `menu` of a command that has no item in the bar.
    static constexpr QLatin1StringView NO_MENU{"none"};

    // One command of the palette.
    struct Entry {
        QString CommandId;
        QString Title;
        QString Plugin;
        QString Key;
        // The key of the key column of the menu, in the glyphs of macOS.
        QString MenuKey;
        QString Conflict;
        bool Overridden = false;
        bool CapturesInput = false;
        QString Shadowed;
        QString Menu;
        QString MenuGroup;
        QString MenuTitle;
        QString MenuText;
        QStringList MenuPanels;
        bool Fixed = false;
        // The plugin of the command says `experimental: true`.
        bool Experimental = false;
    };

    explicit PaletteModel(QObject* parent = nullptr);

    // The rows for the plugins.list answer and the keymap table, as the
    // window of `platform` has them. Not a member so that it has no state.
    static std::vector<Entry> BuildEntries(const QJsonObject& plugins,
                                           const QJsonObject& keymap,
                                           EPlatform platform);

    // Whether the letters of `pattern` are in `text` in that order, with
    // anything between them, ignoring case. An empty pattern matches.
    static bool Matches(const QString& pattern, const QString& text);

    // Follows the API of the window; found by itself in a QML engine that has
    // the Roost singleton. A second call changes the API.
    void SetApi(api::Api* api);

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    void classBegin() override {}
    void componentComplete() override;

    QString filter() const { return Filter_; }
    void setFilter(const QString& filter);
    int total() const;
    int revision() const { return Revision_; }
    QStringList hiddenCommands() const { return Hidden_; }
    void setHiddenCommands(const QStringList& hidden);
    QString menu() const { return Menu_; }
    void setMenu(const QString& menu);
    bool leadingSeparator() const { return LeadingSeparator_; }
    void setLeadingSeparator(bool leading);
    bool trailingSeparator() const { return TrailingSeparator_; }
    void setTrailingSeparator(bool trailing);

    // The text of the menu item of a command: its title and key, "" for a
    // command that is neither declared nor one of the fixed ones.
    Q_INVOKABLE QString menuTextOf(const QString& commandId) const;
    // The keys of a command as the palette shows them, "" if it has none.
    Q_INVOKABLE QString keyOf(const QString& commandId) const;
    // The key of the key column of a command's item (QKeySequence's
    // NativeText), "" if it has none.
    Q_INVOKABLE QString menuKeyOf(const QString& commandId) const;
    // The `menuPanels` of a command, empty if it has none.
    Q_INVOKABLE QStringList menuPanelsOf(const QString& commandId) const;

    // The id of the command of the shown row, "" if there is none or it is a
    // separator.
    Q_INVOKABLE QString commandAt(int row) const;
    // The shown row of a command, -1 if it is not shown.
    Q_INVOKABLE int rowOf(const QString& commandId) const;

signals:
    // The rows were rebuilt from plugins.list or the keymap table, after the
    // view has seen the reset: the chosen row may have moved or be gone.
    void rebuilt();
    void filterChanged();
    void totalChanged();
    void menuChanged();
    void hiddenCommandsChanged();
    void separatorsChanged();

private:
    void Rebuild();
    // The indexes of the entries that the filter keeps, in their order, and
    // SEPARATOR for a separator row of a menu.
    std::vector<int> Shown() const;

    static constexpr int SEPARATOR = -1;

    api::Api* Api_ = nullptr;
    QString Filter_;
    QString Menu_;
    QStringList Hidden_;
    bool LeadingSeparator_ = false;
    bool TrailingSeparator_ = false;
    int Revision_ = 0;
    std::vector<Entry> Entries_;
    std::vector<int> Shown_;
    QList<QMetaObject::Connection> Connections_;
};
// NOLINTEND(readability-identifier-naming)

}  // namespace roost
