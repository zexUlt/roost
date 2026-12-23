#include "claude/backend/session_files.hpp"

#include <sys/stat.h>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QThread>
#include <QUrl>

#include <algorithm>
#include <cctype>

#include "claude/backend/acp_reader.hpp"

namespace roost::claude {

namespace {

constexpr qint64 CHUNK_BYTES = 1024 * 1024;

QString Key(const char* name) { return QString::fromLatin1(name); }

bool IgnoredTool(const QString& name) {
    return name == QStringLiteral("Read") || name == QStringLiteral("Grep") ||
           name == QStringLiteral("Glob");
}

bool StartsWithNoCase(QByteArrayView text, std::string_view word) {
    if (text.size() < static_cast<qsizetype>(word.size())) {
        return false;
    }
    for (std::size_t i = 0; i < word.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(text[i])) != word[i]) {
            return false;
        }
    }
    return true;
}

// Some `.<extension>` is in the line, in any case.
bool MentionsExtension(QByteArrayView line) {
    for (qsizetype dot = line.indexOf('.'); dot >= 0;
         dot = line.indexOf('.', dot + 1)) {
        const QByteArrayView after = line.sliced(dot + 1);
        if (std::ranges::any_of(FILE_EXTENSIONS, [&](std::string_view ext) {
                return StartsWithNoCase(after, ext);
            })) {
            return true;
        }
    }
    return false;
}

QString ExtensionGroup() {
    QStringList extensions;
    for (std::string_view ext : FILE_EXTENSIONS) {
        extensions.append(QString::fromLatin1(ext.data(), ext.size()));
    }
    return extensions.join(u'|');
}

const QRegularExpression& PathPattern() {
    static const QRegularExpression PATTERN(
        QStringLiteral(
            R"([^\s"'`<>()\[\]{}|;,=:*?\\]+\.(?:%1)(?![A-Za-z0-9_]))")
            .arg(ExtensionGroup()),
        QRegularExpression::CaseInsensitiveOption);
    return PATTERN;
}

// The text without its fenced code blocks: they hold commands and listings.
QString WithoutFences(const QString& text) {
    static const QRegularExpression OPENING(
        QStringLiteral(R"(\A(```+(?=[^`]*\z)|~~~+))"));
    QStringList kept;
    QString fence;
    for (const QString& line : text.split(u'\n')) {
        const QString trimmed = line.trimmed();
        if (fence.isEmpty()) {
            fence = OPENING.match(trimmed).captured(1);
            if (fence.isEmpty()) {
                kept.append(line);
            }
        } else if (trimmed.startsWith(fence) &&
                   trimmed.count(fence.front()) == trimmed.size()) {
            fence.clear();
        }
    }
    return kept.join(u'\n');
}

// The names of a reply: whole inline code spans (the only form with spaces),
// the targets of links, bare words outside the spans that count, typographic
// quotes apart. A span or a target counts if it ends in a listed extension,
// without a `:12` or `#L10` after it.
QStringList ReplyNames(const QString& reply) {
    static const QRegularExpression SPAN(
        QStringLiteral(R"((?<!`)(`+)(?!`)(.+?)(?<!`)\1(?!`))"));
    static const QRegularExpression LINK(QStringLiteral(
        R"(\]\(\s*(?:<([^>\n]*)>|((?:[^()\s]|\([^()\s]*\))+))(?:\s+"[^"\n]*")?\s*\))"));
    static const QRegularExpression PLACE(
        QStringLiteral(R"((?:#[^/.]*|:\d+(?::\d+)?)\z)"));
    static const QRegularExpression NAMED(
        QStringLiteral(R"([^/]\.(?:%1)\z)").arg(ExtensionGroup()),
        QRegularExpression::CaseInsensitiveOption);
    const QString text = WithoutFences(reply);
    QStringList names;
    const auto whole = [&names](QString name) {
        name.remove(PLACE);
        if (!NAMED.match(name).hasMatch()) {
            return false;
        }
        names.append(name);
        return true;
    };
    QString bare = text;
    for (auto spans = SPAN.globalMatch(text); spans.hasNext();) {
        const QRegularExpressionMatch span = spans.next();
        if (whole(span.captured(2).trimmed())) {
            bare.replace(span.capturedStart(), span.capturedLength(),
                         QString(span.capturedLength(), u' '));
        }
    }
    for (auto links = LINK.globalMatch(text); links.hasNext();) {
        const QRegularExpressionMatch link = links.next();
        QString target = link.captured(1) + link.captured(2);
        if (target.startsWith(u"file://")) {
            target.remove(0, 7);
        }
        target.remove(PLACE);
        whole(QUrl::fromPercentEncoding(target.toUtf8()));
    }
    // Not in PathPattern: what the tools name is matched as it was.
    static const QRegularExpression QUOTES(QStringLiteral("[«»“”„]"));
    bare.replace(QUOTES, QStringLiteral(" "));
    for (auto words = PathPattern().globalMatch(bare); words.hasNext();) {
        names.append(words.next().captured());
    }
    names.removeDuplicates();
    return names;
}

// Drops the quarter of the map with the oldest times.
template <class TMap, class TTime>
void DropOldestQuarter(TMap& map, TTime time) {
    std::vector<std::pair<qint64, typename TMap::key_type>> byTime;
    byTime.reserve(map.size());
    for (auto it = map.cbegin(); it != map.cend(); ++it) {
        byTime.emplace_back(time(it.value()), it.key());
    }
    const auto drop = byTime.begin() + byTime.size() / 4;
    std::ranges::nth_element(byTime, drop);
    for (auto it = byTime.begin(); it != drop; ++it) {
        map.remove(it->second);
    }
}

// Every string of the value, however deep.
void CollectStrings(const QJsonValue& value, QStringList& out) {
    if (value.isString()) {
        out.append(value.toString());
    } else if (value.isArray()) {
        for (const QJsonValue item : value.toArray()) {
            CollectStrings(item, out);
        }
    } else if (value.isObject()) {
        const QJsonObject object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            CollectStrings(it.value(), out);
        }
    }
}

}  // namespace

QString MungedDirectory(const QString& cwd) {
    QString result = cwd;
    for (QChar& c : result) {
        if (c.unicode() >= 128 || !c.isLetterOrNumber()) {
            c = u'-';
        }
    }
    return result;
}

bool IsTranscriptId(const QString& text) {
    static const QRegularExpression PATTERN(
        QStringLiteral(R"(\A[0-9A-Za-z_-]+\z)"));
    return PATTERN.match(text).hasMatch();
}

QString FindTranscriptFile(const QString& cwd, const QString& id, bool scan) {
    if (!IsTranscriptId(id)) {
        return {};
    }
    const QString configured = qEnvironmentVariable("CLAUDE_CONFIG_DIR");
    const QString projects =
        (configured.isEmpty() ? QDir::homePath() + QStringLiteral("/.claude")
                              : configured) +
        QStringLiteral("/projects");
    const QString name = id + QStringLiteral(".jsonl");
    const QString guess = projects + u'/' + MungedDirectory(cwd) + u'/' + name;
    if (QFile::exists(guess)) {
        return guess;
    }
    if (scan) {
        const QDir directory(projects);
        for (const QString& folder :
             directory.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            const QString candidate = directory.filePath(folder) + u'/' + name;
            if (QFile::exists(candidate)) {
                return candidate;
            }
        }
    }
    return {};
}

void SessionFiles::Clear() {
    Names_.clear();
    Ignored_.clear();
    Calls_.clear();
    Replies_.clear();
    Started_ = 0;
}

void SessionFiles::NoteReply(QString text, const QString& cwd, qint64 at) {
    text.replace(QLatin1StringView("${CLAUDE_JOB_DIR}"),
                 QLatin1StringView("$CLAUDE_JOB_DIR"));
    for (const QString& name : ReplyNames(text)) {
        const std::pair key{name, cwd};
        if (!Replies_.contains(key) && Replies_.size() >= MAX_CHECKED) {
            DropOldestQuarter(Replies_, [](qint64 last) { return last; });
        }
        Replies_[key] = at;
    }
}

void SessionFiles::Feed(QByteArrayView line) {
    // A call is parsed, whether or not it names a file: its id and time are
    // what the result is matched to, and a Grep call has no extension in it.
    // Until the start of the transcript is known every line is read.
    if (Started_ != 0 && !MentionsExtension(line) &&
        !line.contains("\"tool_use\"")) {
        return;
    }
    const QJsonObject record =
        QJsonDocument::fromJson(line.toByteArray()).object();
    const qint64 at =
        QDateTime::fromString(record.value(Key("timestamp")).toString(),
                              Qt::ISODateWithMs)
            .toMSecsSinceEpoch();
    if (at <= 0) {
        return;
    }
    if (Started_ == 0) {
        Started_ = at;
    }
    const auto note = [&](const QStringList& strings, qint64 time) {
        for (QString text : strings) {
            text.replace(QLatin1StringView("${CLAUDE_JOB_DIR}"),
                         QLatin1StringView("$CLAUDE_JOB_DIR"));
            auto matches = PathPattern().globalMatch(text);
            while (matches.hasNext()) {
                const QString name = matches.next().captured();
                const auto it = Names_.find(name);
                if (it != Names_.end()) {
                    it->First = std::min(it->First, time);
                    it->Last = std::max(it->Last, time);
                    continue;
                }
                if (Names_.size() >= MAX_NAMES) {
                    DropOldestQuarter(Names_, [](const NameTimes& times) {
                        return times.Last;
                    });
                }
                Names_.insert(name, {time, time});
            }
        }
    };
    const QJsonObject attachment = record.value(Key("attachment")).toObject();
    if (attachment.value(Key("type")).toString() ==
        QStringLiteral("plan_mode")) {
        // Only the path: `rendered` is the text of the reminder.
        note({attachment.value(Key("planFilePath")).toString()}, at);
    }
    const QJsonObject message = record.value(Key("message")).toObject();
    const bool reply =
        record.value(Key("type")).toString() == QStringLiteral("assistant") &&
        !record.value(Key("isSidechain")).toBool() &&
        message.value(Key("stop_reason")).toString() !=
            QStringLiteral("tool_use");
    const QJsonValue content = message.value(Key("content"));
    if (!content.isArray()) {
        return;
    }
    for (const QJsonValue value : content.toArray()) {
        const QJsonObject block = value.toObject();
        const QString type = block.value(Key("type")).toString();
        QStringList strings;
        qint64 time = at;
        if (type == QStringLiteral("tool_use")) {
            const QString id = block.value(Key("id")).toString();
            if (IgnoredTool(block.value(Key("name")).toString())) {
                // A result with no extension is not parsed and drops nothing:
                // the sets are capped, not exact.
                if (Ignored_.size() >= MAX_NAMES) {
                    Ignored_.clear();
                }
                Ignored_.insert(id);
                continue;
            }
            if (Calls_.size() >= MAX_NAMES) {
                Calls_.clear();
            }
            Calls_.insert(id, at);
            CollectStrings(block.value(Key("input")), strings);
        } else if (type == QStringLiteral("tool_result")) {
            const QString id = block.value(Key("tool_use_id")).toString();
            if (Ignored_.remove(id)) {
                continue;
            }
            // The result is written after the tool ran: the call's time.
            if (const auto call = Calls_.find(id); call != Calls_.end()) {
                time = call.value();
                Calls_.erase(call);
            }
            CollectStrings(block.value(Key("content")), strings);
        } else if (reply && type == QStringLiteral("text")) {
            NoteReply(block.value(Key("text")).toString(),
                      record.value(Key("cwd")).toString(), at);
            continue;
        } else {
            continue;
        }
        note(strings, time);
    }
}

std::vector<SessionFile> SessionFiles::List(const QString& cwd,
                                            const QString& configDir,
                                            const QString& jobId) const {
    const QString root = QDir(cwd).canonicalPath();
    const QString config =
        configDir.isEmpty() ? QString() : QDir(configDir).canonicalPath();
    const QString plans = config.isEmpty() ? QString() : config + u"/plans";
    // The job folder of this session; an id that is no one path component
    // gives none (as ReadDetail).
    QString job = config.isEmpty() || jobId.isEmpty() || jobId.contains(u'/') ||
                          jobId.startsWith(u'.')
                      ? QString()
                      : QDir(config + u"/jobs/" + jobId).canonicalPath();
    // A job folder that is a symlink out of `config`/jobs is no job folder;
    // `jobs` itself may be a link, so its canonical path is the root.
    const QString jobs =
        config.isEmpty() ? QString() : QDir(config + u"/jobs").canonicalPath();
    if (jobs.isEmpty() || !job.startsWith(jobs + u'/')) {
        job.clear();
    }
    std::vector<SessionFile> found;
    if (root.isEmpty() && plans.isEmpty() && job.isEmpty()) {
        return found;
    }
    // The newest names; the rest are not touched.
    std::vector<std::pair<QString, NameTimes>> names;
    names.reserve(Names_.size());
    for (auto it = Names_.cbegin(); it != Names_.cend(); ++it) {
        names.emplace_back(it.key(), it.value());
    }
    if (names.size() > static_cast<std::size_t>(MAX_CHECKED)) {
        std::ranges::nth_element(names, names.begin() + MAX_CHECKED,
                                 [](const auto& a, const auto& b) {
                                     return a.second.Last > b.second.Last;
                                 });
        names.resize(MAX_CHECKED);
    }
    // Without CLAUDE_CONFIG_DIR Claude Code keeps .claude.json (the account
    // and the env of the MCP servers) in $HOME, next to the config dir.
    const QString globalState =
        config.isEmpty() || !qEnvironmentVariable("CLAUDE_CONFIG_DIR").isEmpty()
            ? QString()
            : QFileInfo(config).absolutePath() + u"/.claude.json";
    QSet<QString> seen;
    const auto canonicalIn = [](const QString& folder, const QString& name) {
        QString written = name;
        if (written.startsWith(u"~/")) {
            written = QDir::homePath() + written.mid(1);
        }
        return QFileInfo(QDir(folder).absoluteFilePath(written))
            .canonicalFilePath();
    };
    const auto resolve = [&](const QString& folder, const QString& name) {
        if (name.startsWith(u"$CLAUDE_JOB_DIR/")) {
            return job.isEmpty()
                       ? QString()
                       : QFileInfo(job + name.mid(15)).canonicalFilePath();
        }
        return canonicalIn(folder, name);
    };
    // Keeps the file if it may be listed and is not older than `since`.
    const auto add = [&](const QString& canonical, qint64 since, bool named) {
        if (canonical.isEmpty() || canonical == globalState ||
            seen.contains(canonical)) {
            return;
        }
        const bool plan = !plans.isEmpty() &&
                          canonical.startsWith(plans + u'/') &&
                          canonical.endsWith(QStringLiteral(".md"));
        const bool inJob = !job.isEmpty() && canonical.startsWith(job + u'/');
        // The config dir holds credentials and settings: only a plan of it and
        // the job folder of the session.
        const bool inConfig =
            !config.isEmpty() && canonical.startsWith(config + u'/');
        if (!plan && !inJob &&
            (inConfig || root.isEmpty() ||
             !canonical.startsWith(root + u'/'))) {
            return;
        }
        // The files of Claude Code itself in the job folder.
        if (inJob && (canonical == job + u"/state.json" ||
                      canonical == job + u"/timeline.jsonl")) {
            return;
        }
        const QFileInfo info(canonical);
        const qint64 mtime = info.lastModified().toMSecsSinceEpoch();
        if (!info.isFile() || mtime < since) {
            return;
        }
        seen.insert(canonical);
        found.push_back({canonical, mtime, info.size(), plan,
                         inJob ? canonical.mid(job.size() + 1) : QString(),
                         named || plan});
    };
    // First the replies, so that a file a tool names too is a result.
    for (auto it = Replies_.cbegin(); it != Replies_.cend(); ++it) {
        const auto& [name, recordCwd] = it.key();
        QString canonical =
            recordCwd.isEmpty() ? QString() : resolve(recordCwd, name);
        if (canonical.isEmpty()) {
            canonical = resolve(cwd, name);
        }
        add(canonical, Started_, true);
    }
    for (const auto& [name, times] : names) {
        add(resolve(cwd, name), times.First, false);
    }
    const auto newer = [](const SessionFile& a, const SessionFile& b) {
        return a.Mtime != b.Mtime ? a.Mtime > b.Mtime : a.Path < b.Path;
    };
    if (found.size() > static_cast<std::size_t>(MAX_FILES)) {
        std::ranges::sort(
            found, [&](const SessionFile& a, const SessionFile& b) {
                return a.Result != b.Result ? a.Result : newer(a, b);
            });
        found.resize(MAX_FILES);
    }
    std::ranges::sort(found, newer);
    return found;
}

void ReadNewLines(const QString& path, TailState& state,
                  const std::function<void()>& restarted,
                  const std::function<void(QByteArrayView)>& line) {
    struct stat info{};
    if (::stat(QFile::encodeName(path).constData(), &info) != 0) {
        return;
    }
    const auto inode = static_cast<unsigned long long>(info.st_ino);
    if (inode != state.Inode || info.st_size < state.Offset) {
        const bool first = state.Inode == 0;
        state = {inode, 0};
        if (!first) {
            restarted();
        }
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || !file.seek(state.Offset)) {
        return;
    }
    // `rest` is the start of a line that the chunks have not finished.
    QByteArray rest;
    bool skipping = false;
    std::int64_t partial = 0;
    std::int64_t consumed = 0;
    // The backend that ends does not wait for the rest of a long read.
    while (!QThread::currentThread()->isInterruptionRequested()) {
        const QByteArray chunk = file.read(CHUNK_BYTES);
        if (chunk.isEmpty()) {
            break;
        }
        qsizetype from = 0;
        for (;;) {
            const qsizetype end = chunk.indexOf('\n', from);
            if (end < 0) {
                break;
            }
            skipping |= rest.size() + (end - from) > MAX_LINE_LENGTH;
            if (!skipping) {
                if (rest.isEmpty()) {
                    line(QByteArrayView(chunk).sliced(from, end - from));
                } else {
                    rest.append(chunk.constData() + from, end - from);
                    line(rest);
                }
            }
            consumed += partial + (end - from) + 1;
            partial = 0;
            rest.clear();
            skipping = false;
            from = end + 1;
        }
        partial += chunk.size() - from;
        if (!skipping) {
            rest.append(chunk.constData() + from, chunk.size() - from);
            if (rest.size() > MAX_LINE_LENGTH) {
                rest.clear();
                skipping = true;
            }
        }
    }
    state.Offset += consumed;
}

}  // namespace roost::claude
