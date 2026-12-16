#include "claude/backend/slash_commands.hpp"

#include <QHash>
#include <QJsonArray>
#include <QSet>
#include <QStringList>

#include <algorithm>

namespace roost::claude {

namespace {

constexpr qsizetype MAX_DESCRIPTION = 200;

QString Key(const char* text) { return QString::fromLatin1(text); }

bool GoodName(const QString& name) {
    if (name.isEmpty() || name.startsWith(u"mcp:")) {
        return false;
    }
    return std::ranges::none_of(name, [](QChar c) { return c.isSpace(); });
}

QString Shorten(QString text) {
    text = text.section(u'\n', 0, 0).trimmed();
    if (text.size() > MAX_DESCRIPTION) {
        text = text.left(MAX_DESCRIPTION - 1).trimmed() + QChar(0x2026);
    }
    return text;
}

}  // namespace

std::vector<SlashCommand> ParseSkillListing(const QString& content,
                                            const QStringList& names) {
    // `names` is the authority: a line of a description that starts with "- "
    // is no skill unless the record names it.
    QHash<QString, QString> descriptions;
    for (const QString& line : content.split(u'\n')) {
        if (!line.startsWith(u"- ")) {
            // Another line of the description above it.
            continue;
        }
        const QString entry = line.mid(2);
        const qsizetype colon = entry.indexOf(u": ");
        const QString name = (colon < 0 ? entry : entry.left(colon)).trimmed();
        if (names.contains(name) && !descriptions.contains(name)) {
            descriptions.insert(
                name, colon < 0 ? QString() : Shorten(entry.mid(colon + 2)));
        }
    }
    std::vector<SlashCommand> commands;
    for (const QString& name : names) {
        if (GoodName(name) &&
            std::ranges::none_of(commands, [&](const SlashCommand& listed) {
                return listed.Name == name;
            })) {
            commands.push_back({.Name = name,
                                .Description = descriptions.value(name),
                                .Hint = {}});
        }
    }
    return commands;
}

std::optional<std::vector<SlashCommand>> ParseAvailableCommands(
    const QJsonObject& params) {
    const QJsonObject update = params.value(Key("update")).toObject();
    if (update.value(Key("sessionUpdate")).toString() !=
        QStringLiteral("available_commands_update")) {
        return std::nullopt;
    }
    std::vector<SlashCommand> commands;
    for (const QJsonValue entry :
         update.value(Key("availableCommands")).toArray()) {
        const QJsonObject object = entry.toObject();
        const QString name = object.value(Key("name")).toString();
        if (GoodName(name)) {
            commands.push_back(
                {.Name = name,
                 .Description =
                     Shorten(object.value(Key("description")).toString()),
                 .Hint = object.value(Key("input"))
                             .toObject()
                             .value(Key("hint"))
                             .toString()});
        }
    }
    return commands;
}

const std::vector<SlashCommand>& HiddenBuiltIns() {
    static const std::vector<SlashCommand> COMMANDS{
        {.Name = "clear",
         .Description = "Start a new conversation with empty context",
         .Hint = {}},
        {.Name = "color",
         .Description = "Set the prompt bar color of this session",
         .Hint = {}},
        {.Name = "doctor",
         .Description = "Check the health of the Claude Code installation",
         .Hint = {}},
        {.Name = "focus", .Description = "Toggle the focus view", .Hint = {}},
        {.Name = "reload-plugins",
         .Description = "Reload the plugins of this session",
         .Hint = {}},
        {.Name = "fast", .Description = "Toggle fast mode", .Hint = {}},
    };
    return COMMANDS;
}

std::vector<SlashCommand> MergeCommands(
    const std::vector<const std::vector<SlashCommand>*>& lists) {
    std::vector<SlashCommand> merged;
    QSet<QString> seen;
    for (const auto* list : lists) {
        for (const SlashCommand& command : *list) {
            if (!seen.contains(command.Name)) {
                seen.insert(command.Name);
                merged.push_back(command);
            }
        }
    }
    return merged;
}

QJsonObject ToJson(const SlashCommand& command) {
    QJsonObject object{{Key("name"), command.Name},
                       {Key("description"), command.Description}};
    if (!command.Hint.isEmpty()) {
        object.insert(Key("hint"), command.Hint);
    }
    return object;
}

}  // namespace roost::claude
