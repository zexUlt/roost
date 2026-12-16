#include "claude/backend/chat_dialogs.hpp"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>

#include <utility>

namespace roost::claude {

namespace {

QString K(const char* text) { return QString::fromLatin1(text); }

QString Clip(const QString& text, bool* cut = nullptr) {
    if (text.size() <= MAX_CARD_TEXT) {
        return text;
    }
    if (cut != nullptr) {
        *cut = true;
    }
    return text.left(MAX_CARD_TEXT);
}

QJsonObject Diff(const QString& path, const QString& oldText,
                 const QString& newText) {
    bool cut = false;
    const QString before = Clip(oldText, &cut);
    const QString after = Clip(newText, &cut);
    return {{K("path"), path},
            {K("oldText"), before},
            {K("newText"), after},
            {K("truncated"), cut}};
}

QString KindOf(const QString& tool) {
    if (tool == K("AskUserQuestion")) {
        return K("question");
    }
    if (tool == K("ExitPlanMode")) {
        return K("plan");
    }
    return K("permission");
}

// What one suggestion of the request does, as a person reads it.
QString SuggestionText(const QJsonObject& update) {
    const QString type = update.value(K("type")).toString();
    if (type == K("addRules") || type == K("replaceRules")) {
        QStringList rules;
        for (const QJsonValue& rule : update.value(K("rules")).toArray()) {
            const QJsonObject object = rule.toObject();
            const QString tool = object.value(K("toolName")).toString();
            const QString content = object.value(K("ruleContent")).toString();
            rules.append(content.isEmpty() ? tool
                                           : tool + u'(' + content + u')');
        }
        return rules.join(QStringLiteral(", "));
    }
    if (type == K("setMode")) {
        return QStringLiteral("mode %1").arg(
            update.value(K("mode")).toString());
    }
    if (type == K("addDirectories")) {
        QStringList directories;
        for (const QJsonValue& one : update.value(K("directories")).toArray()) {
            directories.append(one.toString());
        }
        return QStringLiteral("directory %1").arg(directories.join(u", "));
    }
    return type;
}

QJsonObject OutputOf(QJsonObject decision) {
    return {{K("hookSpecificOutput"),
             QJsonObject{{K("hookEventName"), K("PermissionRequest")},
                         {K("decision"), std::move(decision)}}}};
}

QJsonObject Deny(const QString& message) {
    QJsonObject decision{{K("behavior"), K("deny")}};
    if (!message.isEmpty()) {
        decision.insert(K("message"), message.left(MAX_CARD_TEXT));
    }
    return decision;
}

}  // namespace

std::optional<QJsonObject> CardOfRequest(const QJsonObject& request) {
    const QString tool = request.value(K("tool_name")).toString();
    const QJsonValue inputValue = request.value(K("tool_input"));
    if (!request.value(K("session_id")).isString() || tool.isEmpty() ||
        !inputValue.isObject()) {
        return std::nullopt;
    }
    const QJsonObject input = inputValue.toObject();
    QJsonObject card{{K("kind"), KindOf(tool)}, {K("tool"), tool}};
    QString summary;
    QJsonArray diffs;
    const QString path = input.value(K("file_path")).toString();
    if (tool == K("Bash")) {
        summary = input.value(K("command")).toString();
        if (const QString description =
                input.value(K("description")).toString();
            !description.isEmpty()) {
            card.insert(K("description"), Clip(description));
        }
    } else if (tool == K("Edit")) {
        summary = path;
        diffs.append(Diff(path, input.value(K("old_string")).toString(),
                          input.value(K("new_string")).toString()));
    } else if (tool == K("MultiEdit")) {
        summary = path;
        for (const QJsonValue& edit : input.value(K("edits")).toArray()) {
            diffs.append(
                Diff(path, edit.toObject().value(K("old_string")).toString(),
                     edit.toObject().value(K("new_string")).toString()));
        }
    } else if (tool == K("Write")) {
        summary = path;
        diffs.append(Diff(path, {}, input.value(K("content")).toString()));
    } else if (card.value(K("kind")).toString() == K("permission")) {
        // shortcut: a tool of another kind shows its input as compact JSON.
        summary = QString::fromUtf8(
            QJsonDocument(input).toJson(QJsonDocument::Compact));
    }
    card.insert(K("summary"), Clip(summary));
    if (!diffs.isEmpty()) {
        card.insert(K("diffs"), diffs);
    }
    QJsonArray suggestions;
    for (const QJsonValue& one :
         request.value(K("permission_suggestions")).toArray()) {
        if (one.isObject()) {
            suggestions.append(SuggestionText(one.toObject()));
        }
    }
    card.insert(K("suggestions"), suggestions);
    if (card.value(K("kind")).toString() == K("question")) {
        QJsonArray questions;
        for (const QJsonValue& value : input.value(K("questions")).toArray()) {
            const QJsonObject question = value.toObject();
            QJsonArray options;
            for (const QJsonValue& option :
                 question.value(K("options")).toArray()) {
                options.append(QJsonObject{
                    {K("label"),
                     option.toObject().value(K("label")).toString()},
                    {K("description"),
                     option.toObject().value(K("description")).toString()}});
            }
            questions.append(QJsonObject{
                {K("question"), question.value(K("question")).toString()},
                {K("header"), question.value(K("header")).toString()},
                {K("multiSelect"), question.value(K("multiSelect")).toBool()},
                {K("options"), options}});
        }
        card.insert(K("questions"), questions);
    }
    if (card.value(K("kind")).toString() == K("plan")) {
        card.insert(K("plan"), Clip(input.value(K("plan")).toString()));
    }
    return card;
}

std::expected<QJsonObject, QString> DecisionOfAnswer(
    const QJsonObject& request, const QJsonObject& answer) {
    const QString tool = request.value(K("tool_name")).toString();
    const QString kind = KindOf(tool);
    const QString choice = answer.value(K("choice")).toString();
    const QString message = answer.value(K("message")).toString();
    const QJsonObject input = request.value(K("tool_input")).toObject();
    if (kind == K("question")) {
        if (choice != K("submit") || !answer.value(K("answers")).isObject()) {
            return std::unexpected(
                QStringLiteral("a question takes {choice: submit, answers}"));
        }
        QStringList known;
        for (const QJsonValue& value : input.value(K("questions")).toArray()) {
            known.append(value.toObject().value(K("question")).toString());
        }
        QJsonObject answers;
        const QJsonObject given = answer.value(K("answers")).toObject();
        for (auto it = given.begin(); it != given.end(); ++it) {
            if (!known.contains(it.key()) || !it.value().isString()) {
                return std::unexpected(QStringLiteral(
                    "an answer to a question that was not asked"));
            }
            answers.insert(it.key(), it.value().toString().left(MAX_CARD_TEXT));
        }
        QJsonObject updated = input;
        updated.insert(K("answers"), answers);
        return OutputOf(
            {{K("behavior"), K("allow")}, {K("updatedInput"), updated}});
    }
    if (kind == K("plan")) {
        if (choice == K("approve")) {
            return OutputOf(
                {{K("behavior"), K("allow")}, {K("updatedInput"), input}});
        }
        if (choice == K("keepPlanning")) {
            return OutputOf(Deny(message.isEmpty()
                                     ? QStringLiteral("Keep planning.")
                                     : message));
        }
        return std::unexpected(
            QStringLiteral("a plan takes choice approve or keepPlanning"));
    }
    if (choice == K("allow")) {
        return OutputOf({{K("behavior"), K("allow")}});
    }
    if (choice == K("allowAlways")) {
        const QJsonArray suggestions =
            request.value(K("permission_suggestions")).toArray();
        if (suggestions.isEmpty()) {
            return std::unexpected(
                QStringLiteral("the request carried no suggestion to allow "
                               "always"));
        }
        return OutputOf({{K("behavior"), K("allow")},
                         {K("updatedPermissions"), suggestions}});
    }
    if (choice == K("deny")) {
        return OutputOf(Deny(message));
    }
    return std::unexpected(
        QStringLiteral("a permission takes choice allow, allowAlways or deny"));
}

std::expected<void, QString> PrepareMarketplace(const QString& source,
                                                const QString& hook,
                                                const QString& target) {
    const QDir from(source);
    if (!from.exists() || !QFileInfo::exists(hook)) {
        return std::unexpected(
            QStringLiteral("the plugin files of roost are not installed"));
    }
    QDir(target).removeRecursively();
    // The command goes through a shell: the path is quoted, then escaped for
    // the JSON string it sits in.
    QString command = u'"' + hook + u'"';
    command.replace(u'\\', QStringLiteral("\\\\"));
    command.replace(u'"', QStringLiteral("\\\""));
    QDirIterator files(source, QDir::Files | QDir::Hidden,
                       QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const QString path = files.next();
        const QString relative = from.relativeFilePath(path);
        const QString destination = QDir(target).filePath(relative);
        QFile in(path);
        if (!in.open(QIODevice::ReadOnly) ||
            !QDir().mkpath(QFileInfo(destination).absolutePath())) {
            return std::unexpected(
                QStringLiteral("cannot read %1 or write %2").arg(path, target));
        }
        QByteArray content = in.readAll();
        content.replace("\"@HOOK_COMMAND@\"", ('"' + command + '"').toUtf8());
        QFile out(destination);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
            out.write(content) != content.size()) {
            return std::unexpected(
                QStringLiteral("cannot write %1").arg(destination));
        }
    }
    return {};
}

std::optional<bool> PluginInstalled(QByteArrayView listJson) {
    const QJsonDocument document =
        QJsonDocument::fromJson(listJson.toByteArray());
    if (!document.isArray()) {
        return std::nullopt;
    }
    for (const QJsonValue& one : document.array()) {
        if (one.toObject().value(K("id")).toString() ==
            QLatin1String(PLUGIN_ID)) {
            return true;
        }
    }
    return false;
}

}  // namespace roost::claude
