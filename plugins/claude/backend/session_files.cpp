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

const QRegularExpression& PathPattern() {
    static const QRegularExpression PATTERN(
        [] {
            QStringList extensions;
            for (std::string_view ext : FILE_EXTENSIONS) {
                extensions.append(QString::fromLatin1(ext.data(), ext.size()));
            }
            return QStringLiteral(
                       R"([^\s"'`<>()\[\]{}|;,=:*?\\]+\.(?:%1)(?![A-Za-z0-9_]))")
                .arg(extensions.join(u'|'));
        }(),
        QRegularExpression::CaseInsensitiveOption);
    return PATTERN;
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

void SessionFiles::Clear() {
    Names_.clear();
    Ignored_.clear();
}

void SessionFiles::Feed(QByteArrayView line) {
    if (!MentionsExtension(line)) {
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
    const auto note = [&](const QStringList& strings) {
        for (const QString& text : strings) {
            auto matches = PathPattern().globalMatch(text);
            while (matches.hasNext() && Names_.size() < MAX_NAMES) {
                const QString name = matches.next().captured();
                const auto it = Names_.constFind(name);
                if (it == Names_.cend() || at < it.value()) {
                    Names_.insert(name, at);
                }
            }
        }
    };
    const QJsonObject attachment = record.value(Key("attachment")).toObject();
    if (attachment.value(Key("type")).toString() ==
        QStringLiteral("plan_mode")) {
        // Only the path: `rendered` is the text of the reminder.
        note({attachment.value(Key("planFilePath")).toString()});
    }
    const QJsonValue content =
        record.value(Key("message")).toObject().value(Key("content"));
    if (!content.isArray()) {
        return;
    }
    for (const QJsonValue value : content.toArray()) {
        const QJsonObject block = value.toObject();
        const QString type = block.value(Key("type")).toString();
        QStringList strings;
        if (type == QStringLiteral("tool_use")) {
            if (IgnoredTool(block.value(Key("name")).toString())) {
                Ignored_.insert(block.value(Key("id")).toString());
                continue;
            }
            CollectStrings(block.value(Key("input")), strings);
        } else if (type == QStringLiteral("tool_result")) {
            if (Ignored_.contains(block.value(Key("tool_use_id")).toString())) {
                continue;
            }
            CollectStrings(block.value(Key("content")), strings);
        } else {
            continue;
        }
        note(strings);
    }
}

std::vector<SessionFile> SessionFiles::List(const QString& cwd,
                                            const QString& plansDir) const {
    const QString root = QDir(cwd).canonicalPath();
    const QString plans =
        plansDir.isEmpty() ? QString() : QDir(plansDir).canonicalPath();
    std::vector<SessionFile> found;
    if (root.isEmpty() && plans.isEmpty()) {
        return found;
    }
    QSet<QString> seen;
    for (auto it = Names_.cbegin(); it != Names_.cend(); ++it) {
        const QString canonical =
            QFileInfo(QDir(cwd).absoluteFilePath(it.key())).canonicalFilePath();
        const bool plan = !plans.isEmpty() &&
                          canonical.startsWith(plans + u'/') &&
                          canonical.endsWith(QStringLiteral(".md"));
        if (canonical.isEmpty() || seen.contains(canonical) ||
            (!plan && (root.isEmpty() || !canonical.startsWith(root + u'/')))) {
            continue;
        }
        const QFileInfo info(canonical);
        const qint64 mtime = info.lastModified().toMSecsSinceEpoch();
        if (!info.isFile() || mtime < it.value()) {
            continue;
        }
        seen.insert(canonical);
        found.push_back({canonical, mtime, info.size(), plan});
    }
    std::ranges::sort(found, [](const SessionFile& a, const SessionFile& b) {
        return a.Mtime != b.Mtime ? a.Mtime > b.Mtime : a.Path < b.Path;
    });
    if (found.size() > static_cast<std::size_t>(MAX_FILES)) {
        found.resize(MAX_FILES);
    }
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
    for (;;) {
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
