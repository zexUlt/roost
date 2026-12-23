#include "claude/backend/chat_dialogs.hpp"

#include "claude/backend/session_files.hpp"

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

// A card shows what Allow allows, whole: text that is over the limit sets
// `tooLong`, and the request gets no card.
QString Whole(const QString& text, bool& tooLong) {
    tooLong = tooLong || text.size() > MAX_CARD_TEXT;
    return text;
}

QJsonObject Diff(const QString& path, const QString& oldText,
                 const QString& newText, bool& tooLong) {
    return {{K("path"), path},
            {K("oldText"), Whole(oldText, tooLong)},
            {K("newText"), Whole(newText, tooLong)}};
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

// Whether a file is at `path` now; nullopt where the backend does not look (a
// link, a path that would make macOS ask the person for access).
std::optional<bool> FileIsThere(const QString& path, const QString& cwd) {
    const QString clean = QDir::cleanPath(path);
    if (!QDir::isAbsolutePath(clean)) {
        return std::nullopt;
    }
    const std::vector<Volume> volumes = MountedVolumes();
    const QString folder = QDir::cleanPath(cwd);
    for (const QString& home :
         {QDir::cleanPath(QDir::homePath()), QDir::home().canonicalPath()}) {
        if (AsksPermission(clean, home, folder, volumes, GUARDED_FOLDERS)) {
            return std::nullopt;
        }
    }
    const QFileInfo file(clean);
    if (file.isSymLink()) {
        return std::nullopt;
    }
    return file.exists();
}

// What one suggestion of the request does, as a person reads it.
QString SuggestionText(const QJsonObject& update) {
    const QString type = update.value(K("type")).toString();
    QString what = type;
    if (type == K("addRules") || type == K("replaceRules")) {
        QStringList rules;
        for (const QJsonValue& rule : update.value(K("rules")).toArray()) {
            const QJsonObject object = rule.toObject();
            const QString tool = object.value(K("toolName")).toString();
            const QString content = object.value(K("ruleContent")).toString();
            rules.append(content.isEmpty() ? tool
                                           : tool + u'(' + content + u')');
        }
        what = update.value(K("behavior")).toString() + u' ' +
               rules.join(QStringLiteral(", "));
    } else if (type == K("setMode")) {
        what =
            QStringLiteral("mode %1").arg(update.value(K("mode")).toString());
    }
    if (type == K("addDirectories")) {
        QStringList directories;
        for (const QJsonValue& one : update.value(K("directories")).toArray()) {
            directories.append(one.toString());
        }
        what = QStringLiteral("directory %1").arg(directories.join(u", "));
    }
    // Where the rule goes: this session, this project, or every project.
    const QString destination = update.value(K("destination")).toString();
    return destination.isEmpty() ? what
                                 : what + QStringLiteral(" in ") + destination;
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
    bool tooLong = false;
    const QString path = input.value(K("file_path")).toString();
    if (tool == K("Bash")) {
        summary = input.value(K("command")).toString();
        if (const QString description =
                input.value(K("description")).toString();
            !description.isEmpty()) {
            card.insert(K("description"), Whole(description, tooLong));
        }
        // What the command does beyond itself, as lines of the card.
        if (input.value(K("dangerouslyDisableSandbox")).toBool()) {
            card.insert(K("noSandbox"), true);
        }
        if (input.value(K("run_in_background")).toBool()) {
            card.insert(K("inBackground"), true);
        }
    } else if (tool == K("Edit")) {
        summary = path;
        if (input.value(K("replace_all")).toBool()) {
            card.insert(K("replaceAll"), true);
        }
        diffs.append(Diff(path, input.value(K("old_string")).toString(),
                          input.value(K("new_string")).toString(), tooLong));
    } else if (tool == K("MultiEdit")) {
        summary = path;
        for (const QJsonValue& edit : input.value(K("edits")).toArray()) {
            if (edit.toObject().value(K("replace_all")).toBool()) {
                card.insert(K("replaceAll"), true);
            }
            diffs.append(Diff(
                path, edit.toObject().value(K("old_string")).toString(),
                edit.toObject().value(K("new_string")).toString(), tooLong));
        }
    } else if (tool == K("Write")) {
        summary = path;
        // The diff is all additions: what Write drops is not on the card.
        const std::optional<bool> there =
            FileIsThere(path, request.value(K("cwd")).toString());
        if (!there) {
            card.insert(K("mayReplaceFile"), true);
        } else if (*there) {
            card.insert(K("replacesFile"), true);
        }
        diffs.append(
            Diff(path, {}, input.value(K("content")).toString(), tooLong));
    } else if (card.value(K("kind")).toString() == K("permission")) {
        // shortcut: a tool of another kind shows its input as compact JSON.
        summary = QString::fromUtf8(
            QJsonDocument(input).toJson(QJsonDocument::Compact));
    }
    card.insert(K("summary"), Whole(summary, tooLong));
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
        card.insert(K("plan"),
                    Whole(input.value(K("plan")).toString(), tooLong));
    }
    qsizetype total = summary.size() +
                      card.value(K("description")).toString().size() +
                      card.value(K("plan")).toString().size();
    for (const QJsonValue& diff : diffs) {
        total += diff.toObject().value(K("oldText")).toString().size() +
                 diff.toObject().value(K("newText")).toString().size();
    }
    if (tooLong || total > MAX_CARD_TOTAL) {
        return std::nullopt;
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
        for (const QString& question : known) {
            if (!answers.contains(question)) {
                return std::unexpected(
                    QStringLiteral("every question takes an answer"));
            }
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

QStringList HookCommand(const QString& hook, const QString& appImage) {
    if (!appImage.isEmpty()) {
        return {appImage, QStringLiteral("--claude-hook")};
    }
    return {hook};
}

namespace {

// The command goes through a shell: every word in single quotes, then the
// whole written as the JSON string it sits in.
QByteArray HookCommandLiteral(const QStringList& command) {
    QStringList quoted;
    for (const QString& word : command) {
        QString one = word;
        one.replace(u'\'', QStringLiteral("'\\''"));
        quoted.append(u'\'' + one + u'\'');
    }
    // A one-element array minus its brackets is the escaped, quoted string.
    return QJsonDocument(QJsonArray{quoted.join(u' ')})
        .toJson(QJsonDocument::Compact)
        .mid(1)
        .chopped(1);
}

// What a file of the copy holds.
QByteArray CopyContent(QFile& source, const QByteArray& literal) {
    return source.readAll().replace("\"@HOOK_COMMAND@\"", literal);
}

}  // namespace

std::expected<void, QString> PrepareMarketplace(const QString& source,
                                                const QStringList& command,
                                                const QString& target) {
    const QDir from(source);
    if (!from.exists() || command.isEmpty() ||
        !QFileInfo::exists(command.first())) {
        return std::unexpected(
            QStringLiteral("the plugin files of roost are not installed"));
    }
    QDir(target).removeRecursively();
    const QByteArray literal = HookCommandLiteral(command);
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
        const QByteArray content = CopyContent(in, literal);
        QFile out(destination);
        const bool runs = (in.permissions() & QFileDevice::ExeOwner) != 0;
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
            out.write(content) != content.size() ||
            (runs &&
             !out.setPermissions(out.permissions() | QFileDevice::ExeOwner |
                                 QFileDevice::ExeUser | QFileDevice::ExeGroup |
                                 QFileDevice::ExeOther))) {
            return std::unexpected(
                QStringLiteral("cannot write %1").arg(destination));
        }
    }
    return {};
}

bool CopyIsCurrent(const QString& source, const QStringList& command,
                   const QString& copy) {
    const QDir from(source);
    const QDir to(copy);
    if (command.isEmpty() || !from.exists() || !to.exists()) {
        return true;
    }
    const QByteArray literal = HookCommandLiteral(command);
    QDirIterator files(source, QDir::Files | QDir::Hidden,
                       QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const QString path = files.next();
        // The Finder writes its own, in the package too.
        if (files.fileName() == u".DS_Store") {
            continue;
        }
        QFile in(path);
        if (!in.open(QIODevice::ReadOnly)) {
            continue;
        }
        QFile installed(to.filePath(from.relativeFilePath(path)));
        if (!installed.open(QIODevice::ReadOnly) ||
            installed.readAll() != CopyContent(in, literal) ||
            (in.permissions() & QFileDevice::ExeOwner) !=
                (installed.permissions() & QFileDevice::ExeOwner)) {
            return false;
        }
    }
    // A file an earlier roost had. Hidden ones, at any depth, and the icon of
    // a folder are not ours to judge (the Finder and Claude Code write their
    // own).
    QDirIterator copied(copy, QDir::Files, QDirIterator::Subdirectories);
    while (copied.hasNext()) {
        const QString extra = to.relativeFilePath(copied.next());
        if (!extra.startsWith(u'.') && !extra.contains(u"/.") &&
            copied.fileName() != u"Icon\r" && !from.exists(extra)) {
            return false;
        }
    }
    return true;
}

bool HookCommandExists(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return true;
    }
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    const QJsonArray groups = document.object()
                                  .value(K("hooks"))
                                  .toObject()
                                  .value(K("PermissionRequest"))
                                  .toArray();
    if (groups.isEmpty()) {
        return true;
    }
    const QString command = groups.at(0)
                                .toObject()
                                .value(K("hooks"))
                                .toArray()
                                .at(0)
                                .toObject()
                                .value(K("command"))
                                .toString();
    // The first word of the shell command: quoted parts and \' outside them.
    QString word;
    bool quoted = false;
    for (qsizetype i = 0; i < command.size(); ++i) {
        const QChar c = command.at(i);
        if (c == u'\'') {
            quoted = !quoted;
        } else if (!quoted && c == u'\\' && i + 1 < command.size()) {
            word.append(command.at(++i));
        } else if (!quoted && c == u' ') {
            break;
        } else {
            word.append(c);
        }
    }
    return word.isEmpty() || QFileInfo::exists(word);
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
