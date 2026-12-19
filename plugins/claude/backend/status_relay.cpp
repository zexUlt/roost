#include "claude/backend/status_relay.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

#include <utility>

namespace roost::claude {

namespace {

constexpr QLatin1StringView HEAD{"t="};
constexpr QLatin1StringView TMP{".tmp."};
// After the temporary name: the input goes whole into the file beside the
// target, the original takes it as stdin (the pid stays the one the shell had),
// and the file replaces the target by `mv`.
constexpr QLatin1StringView AFTER_TMP{
    "$$; if cat 2>/dev/null >\"$t\"; then exec <\"$t\"; mv -f \"$t\" "};
// A `cat` that stopped half way still hands the original what it read.
constexpr QLatin1StringView AFTER_TARGET{
    " 2>/dev/null || rm -f \"$t\"; else [ -r \"$t\" ] && exec <\"$t\"; rm -f "
    "\"$t\"; fi; exec /bin/sh -c "};
constexpr QByteArrayView KEY{"\"statusLine\""};
const QString LINE_KEY = QStringLiteral("statusLine");

QString Quote(const QString& text) {
    QString quoted = text;
    return u'\'' + quoted.replace(u'\'', QLatin1StringView("'\\''")) + u'\'';
}

struct Loaded {
    bool Exists = false;
    QByteArray Text;
    QJsonObject Object;
    std::optional<QString> Command;
};

std::expected<Loaded, RelayError> Load(const QString& path) {
    Loaded loaded;
    QFile file(path);
    if (!file.exists()) {
        // A link to nothing: writing would replace the link by a file.
        if (QFileInfo(path).isSymLink()) {
            return std::unexpected(
                QStringLiteral("%1 is a link to a file that does not exist")
                    .arg(path));
        }
        return loaded;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        return std::unexpected(
            QStringLiteral("%1: %2").arg(path, file.errorString()));
    }
    loaded.Exists = true;
    loaded.Text = file.readAll();
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(loaded.Text, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return std::unexpected(
            RelayError{QStringLiteral("%1 is not valid JSON: %2 at offset %3")
                           .arg(path, error.error != QJsonParseError::NoError
                                          ? error.errorString()
                                          : QStringLiteral("not an object"))
                           .arg(error.offset),
                       true});
    }
    loaded.Object = document.object();
    if (loaded.Object.contains(LINE_KEY)) {
        const QJsonObject line = loaded.Object.value(LINE_KEY).toObject();
        if (line.value(QStringLiteral("type")).toString() !=
            QStringLiteral("command")) {
            return std::unexpected(
                QStringLiteral(
                    "statusLine in %1 is not a command; change it by hand "
                    "or remove it, then Check Again")
                    .arg(path));
        }
        const QJsonValue command = line.value(QStringLiteral("command"));
        if (!command.isString() || command.toString().trimmed().isEmpty()) {
            return std::unexpected(
                QStringLiteral(
                    "statusLine in %1 has no command; change it by hand or "
                    "remove it, then Check Again")
                    .arg(path));
        }
        loaded.Command = command.toString();
    }
    return loaded;
}

// A wrapper that writes another file (another data directory) is not ours:
// off, so that turning on rewrites the path.
RelayState StateOf(const Loaded& loaded, const QString& file) {
    const std::optional<Relay> relay =
        loaded.Command ? ParseRelay(*loaded.Command) : std::nullopt;
    return {.On = relay && (file.isEmpty() || relay->File == file),
            .HasCommand = loaded.Command &&
                          !(relay && relay->Original == NO_STATUS_LINE)};
}

QByteArray Encode(const QString& text) {
    QJsonArray array;
    array.append(text);
    const QByteArray json = QJsonDocument(array).toJson(QJsonDocument::Compact);
    return json.mid(1, json.size() - 2);
}

QJsonObject LineOf(const QString& command) {
    return {{QStringLiteral("type"), QStringLiteral("command")},
            {QStringLiteral("command"), command}};
}

bool Matches(const QByteArray& bytes, const QJsonObject& expected) {
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &error);
    return error.error == QJsonParseError::NoError && document.isObject() &&
           document.object() == expected;
}

// The end of the JSON value that starts at `start`.
qsizetype ValueEnd(const QByteArray& text, qsizetype start) {
    int depth = 0;
    bool inString = false;
    for (qsizetype i = start; i < text.size(); ++i) {
        const char c = text.at(i);
        if (inString) {
            if (c == '\\') {
                ++i;
            } else if (c == '"') {
                inString = false;
                if (depth == 0) {
                    return i + 1;
                }
            }
        } else if (c == '"') {
            inString = true;
        } else if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            if (--depth <= 0) {
                return depth == 0 ? i + 1 : i;
            }
        } else if (depth == 0 && i > start &&
                   (c == ',' || QChar(c).isSpace())) {
            return i;
        }
    }
    return -1;
}

qsizetype SkipSpace(const QByteArray& text, qsizetype from) {
    while (from < text.size() && QChar(text.at(from)).isSpace()) {
        ++from;
    }
    return from;
}

// The bytes outside the spliced span are the file as it was; the result is
// accepted only if it parses to `expected`. Every place the old text is in is
// tried: the same command may be in a hook too.
std::optional<QByteArray> Replace(const QByteArray& text, const QString& from,
                                  const QString& to,
                                  const QJsonObject& expected) {
    const QByteArray old = Encode(from);
    for (qsizetype at = text.indexOf(old); at >= 0;
         at = text.indexOf(old, at + 1)) {
        QByteArray result = text;
        result.replace(at, old.size(), Encode(to));
        if (Matches(result, expected)) {
            return result;
        }
    }
    return std::nullopt;
}

// The indent of the first member (the spaces or tabs after the first newline
// inside the object), two spaces when there is none.
QByteArray IndentOf(const QByteArray& text, qsizetype open) {
    qsizetype i = open + 1;
    while (i < text.size() && (text.at(i) == ' ' || text.at(i) == '\t')) {
        ++i;
    }
    if (i < text.size() && text.at(i) == '\r') {
        ++i;
    }
    if (i >= text.size() || text.at(i) != '\n') {
        return "  ";
    }
    const qsizetype from = ++i;
    while (i < text.size() && (text.at(i) == ' ' || text.at(i) == '\t')) {
        ++i;
    }
    return i > from && i < text.size() && text.at(i) == '"'
               ? text.mid(from, i - from)
               : QByteArray("  ");
}

std::optional<QByteArray> Insert(const QByteArray& text, const QString& command,
                                 bool wasEmpty, const QJsonObject& expected) {
    const qsizetype open = text.indexOf('{');
    if (open < 0) {
        return std::nullopt;
    }
    QByteArray member =
        "\n" + IndentOf(text, open) + QByteArray(KEY) +
        ": {\"type\": \"command\", \"command\": " + Encode(command) + "}";
    member += wasEmpty ? "\n" : ",";
    QByteArray result = text;
    result.insert(open + 1, member);
    return Matches(result, expected) ? std::optional(result) : std::nullopt;
}

std::optional<QByteArray> Remove(const QByteArray& text,
                                 const QJsonObject& expected) {
    const QByteArray key = QByteArray(KEY);
    for (qsizetype at = text.indexOf(key); at >= 0;
         at = text.indexOf(key, at + 1)) {
        qsizetype i = SkipSpace(text, at + key.size());
        if (i >= text.size() || text.at(i) != ':') {
            continue;
        }
        const qsizetype end = ValueEnd(text, SkipSpace(text, i + 1));
        if (end < 0) {
            continue;
        }
        // The line of the member goes with its newline, and the comma that
        // follows it; the last member takes the comma before it.
        qsizetype begin = at;
        while (begin > 0 &&
               (text.at(begin - 1) == ' ' || text.at(begin - 1) == '\t')) {
            --begin;
        }
        if (begin > 0 && text.at(begin - 1) == '\n') {
            --begin;
            if (begin > 0 && text.at(begin - 1) == '\r') {
                --begin;
            }
        }
        QByteArray result = text;
        const qsizetype after = SkipSpace(text, end);
        if (after < text.size() && text.at(after) == ',') {
            result.remove(begin, after + 1 - begin);
        } else {
            qsizetype comma = begin;
            while (comma > 0 && QChar(text.at(comma - 1)).isSpace()) {
                --comma;
            }
            if (comma > 0 && text.at(comma - 1) == ',') {
                begin = comma - 1;
            }
            result.remove(begin, end - begin);
        }
        if (expected.isEmpty()) {
            // What is left of the object is `{}`, as before the key was put.
            const qsizetype open = result.indexOf('{');
            const qsizetype close = result.lastIndexOf('}');
            if (open >= 0 && close > open) {
                result.remove(open + 1, close - open - 1);
            }
        }
        if (Matches(result, expected)) {
            return result;
        }
    }
    return std::nullopt;
}

// Writes `bytes` into the file `path` leads to (a link stays a link), if it
// still has the bytes `loaded` read; the mode of the file is kept.
std::expected<void, QString> Save(const QString& path, const Loaded& loaded,
                                  const QByteArray& bytes,
                                  const std::function<void()>& beforeWrite) {
    const QFileInfo info(path);
    const QString target = loaded.Exists ? info.canonicalFilePath() : path;
    if (beforeWrite) {
        beforeWrite();
    }
    const QString changed =
        QStringLiteral("%1 changed while roost was editing it; try again")
            .arg(path);
    if (loaded.Exists) {
        QFile again(target);
        if (!again.open(QIODevice::ReadOnly) ||
            again.readAll() != loaded.Text) {
            return std::unexpected(changed);
        }
    } else if (QFileInfo::exists(path)) {
        return std::unexpected(changed);
    }
    QFile::Permissions mode = QFile::ReadOwner | QFile::WriteOwner;
    if (loaded.Exists) {
        mode = QFileInfo(target).permissions();
    } else if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        return std::unexpected(
            QStringLiteral("cannot make the directory of %1").arg(path));
    }
    QSaveFile file(target);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() ||
        !file.setPermissions(mode) || !file.commit()) {
        return std::unexpected(
            QStringLiteral("%1: %2").arg(path, file.errorString()));
    }
    return {};
}

std::expected<void, QString> SetCommand(
    const QString& settings, const Loaded& loaded, const QString& command,
    const std::function<void()>& beforeWrite) {
    QJsonObject expected = loaded.Object;
    // The other keys of the old one (padding, refreshInterval) stay.
    QJsonObject line = loaded.Command ? loaded.Object.value(LINE_KEY).toObject()
                                      : LineOf(command);
    line.insert(QStringLiteral("command"), command);
    expected.insert(LINE_KEY, line);
    const auto bytes =
        loaded.Command
            ? Replace(loaded.Text, *loaded.Command, command, expected)
        : loaded.Exists
            ? Insert(loaded.Text, command, loaded.Object.isEmpty(), expected)
            : std::optional(QByteArray("{\n  " + QByteArray(KEY) +
                                       ": {\"type\": \"command\", "
                                       "\"command\": " +
                                       Encode(command) + "}\n}\n"));
    if (!bytes) {
        return std::unexpected(
            QStringLiteral("cannot edit %1 safely; edit statusLine.command "
                           "there by hand")
                .arg(settings));
    }
    return Save(settings, loaded, *bytes, beforeWrite);
}

std::expected<void, QString> RemoveLine(
    const QString& settings, const Loaded& loaded,
    const std::function<void()>& beforeWrite) {
    QJsonObject expected = loaded.Object;
    expected.remove(LINE_KEY);
    const auto bytes = Remove(loaded.Text, expected);
    if (!bytes) {
        return std::unexpected(
            QStringLiteral("cannot edit %1 safely; remove statusLine there "
                           "by hand")
                .arg(settings));
    }
    return Save(settings, loaded, *bytes, beforeWrite);
}

}  // namespace

QString WrapRelay(const QString& original, const QString& file) {
    return HEAD + Quote(file + TMP) + AFTER_TMP + Quote(file) + AFTER_TARGET +
           Quote(original);
}

namespace {

struct Quoted {
    QString Text;
    qsizetype End = 0;  // after the closing quote
};

// The single-quoted text that starts at `at` (after the opening quote);
// `'\''` is a quote inside it.
std::optional<Quoted> ReadQuoted(const QString& command, qsizetype at) {
    Quoted quoted;
    for (;;) {
        const qsizetype quote = command.indexOf(u'\'', at);
        if (quote < 0) {
            return std::nullopt;
        }
        quoted.Text += QStringView(command).mid(at, quote - at);
        if (command.mid(quote, 4) == QLatin1StringView("'\\''")) {
            quoted.Text += u'\'';
            at = quote + 4;
            continue;
        }
        quoted.End = quote + 1;
        return quoted;
    }
}

}  // namespace

std::optional<Relay> ParseRelay(const QString& command) {
    if (!command.startsWith(HEAD + u'\'')) {
        return std::nullopt;
    }
    const auto tmp = ReadQuoted(command, HEAD.size() + 1);
    if (!tmp || !QStringView(command).mid(tmp->End).startsWith(AFTER_TMP)) {
        return std::nullopt;
    }
    qsizetype at = tmp->End + AFTER_TMP.size();
    if (!QStringView(command).mid(at).startsWith(u'\'')) {
        return std::nullopt;
    }
    const auto file = ReadQuoted(command, at + 1);
    if (!file || file->Text + TMP != tmp->Text ||
        !QStringView(command).mid(file->End).startsWith(AFTER_TARGET)) {
        return std::nullopt;
    }
    at = file->End + AFTER_TARGET.size();
    if (!QStringView(command).mid(at).startsWith(u'\'')) {
        return std::nullopt;
    }
    const auto original = ReadQuoted(command, at + 1);
    if (!original || original->End != command.size() ||
        original->Text.isEmpty()) {
        return std::nullopt;
    }
    return Relay{.File = file->Text, .Original = original->Text};
}

std::optional<QString> UnwrapRelay(const QString& command) {
    const auto relay = ParseRelay(command);
    return relay ? std::optional(relay->Original) : std::nullopt;
}

QString UserSettingsPath() {
    const QString configured = qEnvironmentVariable("CLAUDE_CONFIG_DIR");
    return (configured.isEmpty() ? QDir::homePath() + QStringLiteral("/.claude")
                                 : configured) +
           QStringLiteral("/settings.json");
}

RelayResult RelayStatus(const QString& settings, const QString& file) {
    const auto loaded = Load(settings);
    if (!loaded) {
        return std::unexpected(loaded.error());
    }
    return StateOf(*loaded, file);
}

RelayResult TurnRelayOn(const QString& settings, const QString& file,
                        const std::function<void()>& beforeWrite) {
    const auto loaded = Load(settings);
    if (!loaded) {
        return std::unexpected(loaded.error());
    }
    const QString original =
        loaded->Command
            ? UnwrapRelay(*loaded->Command).value_or(*loaded->Command)
            : QString(NO_STATUS_LINE);
    const QString wrapped = WrapRelay(original, file);
    // 0700: a file that `tee` makes again in it stays private.
    const QString directory = QFileInfo(file).absolutePath();
    if (!QDir().mkpath(directory) ||
        !QFile::setPermissions(directory, QFile::ReadOwner | QFile::WriteOwner |
                                              QFile::ExeOwner)) {
        return std::unexpected(QStringLiteral("cannot make %1").arg(directory));
    }
    const bool changed = loaded->Command != wrapped;
    if (changed) {
        if (const auto done =
                SetCommand(settings, *loaded, wrapped, beforeWrite);
            !done) {
            return std::unexpected(done.error());
        }
    }
    return RelayState{.On = true,
                      .HasCommand = original != NO_STATUS_LINE,
                      .Changed = changed};
}

namespace {

// The input file and the temporaries a run stopped by TERM left beside it.
void RemoveInput(const QString& file) {
    QFile::remove(file);
    const QFileInfo info(file);
    QDir dir = info.dir();
    for (const QString& left :
         dir.entryList({info.fileName() + TMP + u'*'}, QDir::Files)) {
        dir.remove(left);
    }
}

}  // namespace

RelayResult TurnRelayOff(const QString& settings, const QString& file,
                         const std::function<void()>& beforeWrite) {
    const auto loaded = Load(settings);
    if (!loaded) {
        return std::unexpected(loaded.error());
    }
    const std::optional<QString> original =
        loaded->Command ? UnwrapRelay(*loaded->Command) : std::nullopt;
    if (!original) {
        // The person took the wrapper off: the input it left is stale.
        RemoveInput(file);
        return StateOf(*loaded, file);
    }
    const auto done =
        *original == NO_STATUS_LINE
            ? RemoveLine(settings, *loaded, beforeWrite)
            : SetCommand(settings, *loaded, *original, beforeWrite);
    if (!done) {
        return std::unexpected(done.error());
    }
    RemoveInput(file);
    return RelayState{.On = false,
                      .HasCommand = *original != NO_STATUS_LINE,
                      .Changed = true};
}

}  // namespace roost::claude
