#include "claude/backend/status_line.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcessEnvironment>
#include <QRegularExpression>

#include <algorithm>
#include <utility>

namespace roost::claude {

namespace {

constexpr qint64 MAX_FILE_BYTES = 64LL * 1024 * 1024;
constexpr int MAX_PADDING = 20;
constexpr qsizetype MAX_OSC_CHARS = 4096;
// The window of Claude Code the percentages are of, until the id says
// otherwise. shortcut: 200k for every model; the 1M window of a `[1m]` model
// shows as over 100%, as the transcript does not say which one the session
// has.
constexpr qint64 CONTEXT_WINDOW_TOKENS = 200'000;

QString Key(const char* text) { return QString::fromLatin1(text); }

QJsonObject ReadObject(const QString& path) {
    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QJsonDocument::fromJson(file.read(MAX_FILE_BYTES)).object();
}

std::optional<StatusLineSetting> FromValue(const QJsonValue& value) {
    const QJsonObject object = value.toObject();
    const QString command = object.value(Key("command")).toString().trimmed();
    if (object.value(Key("type")).toString() != Key("command") ||
        command.isEmpty()) {
        return std::nullopt;
    }
    StatusLineSetting setting{.Command = command};
    setting.Padding =
        std::clamp(object.value(Key("padding")).toInt(0), 0, MAX_PADDING);
    setting.RefreshSeconds =
        std::max(0, object.value(Key("refreshInterval")).toInt(0));
    return setting;
}

bool HasTrust(const QJsonObject& projects, const QString& start) {
    QString path = QDir::cleanPath(start);
    for (;;) {
        if (projects.value(path)
                .toObject()
                .value(Key("hasTrustDialogAccepted"))
                .toBool()) {
            return true;
        }
        const qsizetype slash = path.lastIndexOf(u'/');
        if (slash < 0 || path == QStringLiteral("/")) {
            return false;
        }
        path = slash == 0 ? QStringLiteral("/") : path.left(slash);
    }
}

// The 256-colour cube and grey ramp as `#rrggbb`.
QString Rgb256(int index) {
    int red = 0;
    int green = 0;
    int blue = 0;
    if (index >= 232) {
        red = green = blue = 8 + 10 * (index - 232);
    } else {
        const auto level = [](int step) {
            return step == 0 ? 0 : 55 + 40 * step;
        };
        const int cell = index - 16;
        red = level(cell / 36);
        green = level(cell / 6 % 6);
        blue = level(cell % 6);
    }
    return QStringLiteral("#%1%2%3")
        .arg(red, 2, 16, QLatin1Char('0'))
        .arg(green, 2, 16, QLatin1Char('0'))
        .arg(blue, 2, 16, QLatin1Char('0'));
}

struct Style {
    // An ANSI colour 0-15 as digits, or `#rrggbb`; empty: the default.
    QString Fg;
    bool Bold = false;
    bool Dim = false;
    bool Italic = false;
    bool Underline = false;
    QString Href;
    bool operator==(const Style&) const = default;
};

class Parser {
public:
    QJsonArray Run(QByteArrayView bytes) {
        const QString text = QString::fromUtf8(bytes);
        const qsizetype size = text.size();
        qsizetype i = 0;
        while (i < size && Rows_.size() < MAX_STATUS_ROWS) {
            const QChar c = text[i];
            if (c.unicode() != 0x1b) {
                Put(c);
                ++i;
                continue;
            }
            i = Escape(text, i);
        }
        EndRow();
        while (!Rows_.isEmpty() && Rows_.last().toArray().isEmpty()) {
            Rows_.removeLast();
        }
        return Rows_;
    }

private:
    // Handles the sequence that starts at `at` (an ESC); returns where the
    // text goes on.
    qsizetype Escape(const QString& text, qsizetype at) {
        const qsizetype size = text.size();
        if (at + 1 >= size) {
            return size;
        }
        const QChar kind = text[at + 1];
        if (kind == u'[') {
            // CSI: parameter and intermediate bytes, then a final byte.
            qsizetype end = at + 2;
            while (end < size && text[end].unicode() >= 0x20 &&
                   text[end].unicode() <= 0x3f) {
                ++end;
            }
            if (end >= size) {
                return size;
            }
            const QChar final = text[end];
            if (final.unicode() >= 0x40 && final.unicode() <= 0x7e) {
                if (final == u'm') {
                    Sgr(text.mid(at + 2, end - at - 2));
                }
                return end + 1;
            }
            // A control character inside: the sequence was cut short.
            return end;
        }
        if (kind == u']' || kind == u'P' || kind == u'X' || kind == u'^' ||
            kind == u'_') {
            // OSC and the other strings: up to BEL or ST (ESC \).
            qsizetype end = at + 2;
            const qsizetype limit = std::min(size, at + 2 + MAX_OSC_CHARS);
            while (end < limit && text[end].unicode() != 0x07 &&
                   text[end].unicode() != 0x9c &&
                   !(text[end].unicode() == 0x1b && end + 1 < size &&
                     text[end + 1] == u'\\')) {
                ++end;
            }
            if (kind == u']' && end < limit) {
                Osc(text.mid(at + 2, end - at - 2));
            }
            if (end >= limit) {
                // No end within the limit: what is left is not text either.
                return limit == size ? size : limit;
            }
            return text[end].unicode() == 0x1b ? end + 2 : end + 1;
        }
        // Two-character escapes, and those with intermediates (`ESC ( B`).
        qsizetype end = at + 1;
        while (end < size && text[end].unicode() >= 0x20 &&
               text[end].unicode() <= 0x2f) {
            ++end;
        }
        return std::min(size, end + 1);
    }

    void Put(QChar c) {
        const char16_t code = c.unicode();
        if (code == u'\n') {
            EndRow();
        } else if (code == u'\t') {
            Text_ += QStringLiteral("    ");
        } else if (code < 0x20 || (code >= 0x7f && code <= 0x9f) ||
                   (code >= 0x202a && code <= 0x202e) ||
                   (code >= 0x2066 && code <= 0x2069)) {
            // Control characters and bidi overrides, which would reorder the
            // text of a row.
        } else {
            Text_ += c;
        }
    }

    void Flush() {
        if (Text_.isEmpty()) {
            return;
        }
        QJsonObject span{{Key("t"), Text_}};
        if (!Style_.Fg.isEmpty()) {
            span.insert(Key("fg"), Style_.Fg.startsWith(u'#')
                                       ? QJsonValue(Style_.Fg)
                                       : QJsonValue(Style_.Fg.toInt()));
        }
        if (Style_.Bold) {
            span.insert(Key("b"), true);
        }
        if (Style_.Dim) {
            span.insert(Key("d"), true);
        }
        if (Style_.Italic) {
            span.insert(Key("i"), true);
        }
        if (Style_.Underline) {
            span.insert(Key("u"), true);
        }
        if (!Style_.Href.isEmpty()) {
            span.insert(Key("href"), Style_.Href);
        }
        Row_.append(span);
        Text_.clear();
    }

    void EndRow() {
        Flush();
        if (Rows_.size() < MAX_STATUS_ROWS) {
            Rows_.append(Row_);
        }
        Row_ = {};
    }

    void Sgr(const QString& params) {
        Flush();
        QList<int> codes;
        for (const QString& part :
             params.split(QRegularExpression(QStringLiteral("[;:]")))) {
            codes.append(part.isEmpty() ? 0 : part.toInt());
        }
        for (qsizetype n = 0; n < codes.size(); ++n) {
            const int code = codes[n];
            if (code == 0) {
                const QString href = Style_.Href;
                Style_ = {};
                Style_.Href = href;
            } else if (code == 1) {
                Style_.Bold = true;
            } else if (code == 2) {
                Style_.Dim = true;
            } else if (code == 3) {
                Style_.Italic = true;
            } else if (code == 4) {
                Style_.Underline = true;
            } else if (code == 22) {
                Style_.Bold = Style_.Dim = false;
            } else if (code == 23) {
                Style_.Italic = false;
            } else if (code == 24) {
                Style_.Underline = false;
            } else if (code >= 30 && code <= 37) {
                Style_.Fg = QString::number(code - 30);
            } else if (code >= 90 && code <= 97) {
                Style_.Fg = QString::number(code - 90 + 8);
            } else if (code == 39) {
                Style_.Fg.clear();
            } else if (code == 38 || code == 48) {
                // An extended colour: `5;n` or `2;r;g;b`. A background is
                // read to be skipped.
                QString colour;
                if (n + 2 < codes.size() && codes[n + 1] == 5) {
                    const int index = std::clamp(codes[n + 2], 0, 255);
                    colour =
                        index < 16 ? QString::number(index) : Rgb256(index);
                    n += 2;
                } else if (n + 4 < codes.size() && codes[n + 1] == 2) {
                    colour = QStringLiteral("#%1%2%3")
                                 .arg(std::clamp(codes[n + 2], 0, 255), 2, 16,
                                      QLatin1Char('0'))
                                 .arg(std::clamp(codes[n + 3], 0, 255), 2, 16,
                                      QLatin1Char('0'))
                                 .arg(std::clamp(codes[n + 4], 0, 255), 2, 16,
                                      QLatin1Char('0'));
                    n += 4;
                }
                if (code == 38 && !colour.isEmpty()) {
                    Style_.Fg = colour;
                }
            }
            // Backgrounds, reverse, blink and the rest are dropped.
        }
    }

    // `8;params;URI`: a link opens, an empty URI closes it. Only http and
    // https are kept, as the links of the chat are.
    void Osc(const QString& body) {
        if (!body.startsWith(QStringLiteral("8;"))) {
            return;
        }
        Flush();
        const qsizetype split = body.indexOf(u';', 2);
        const QString uri = split < 0 ? QString() : body.mid(split + 1);
        static const QRegularExpression WEB(
            QStringLiteral(R"(\Ahttps?://\S+\z)"),
            QRegularExpression::CaseInsensitiveOption);
        Style_.Href = WEB.match(uri).hasMatch() ? uri : QString();
    }

    Style Style_;
    QString Text_;
    QJsonArray Row_;
    QJsonArray Rows_;
};

// `claude-opus-5-5-20260101` is `Opus 5.5`; an id of another shape is its own
// name.
QString DisplayName(const QString& id) {
    static const QRegularExpression SHAPE(QStringLiteral(
        R"(\Aclaude-([a-z]+)-(\d+)(?:-(\d{1,2}))?(?:-\d{8})?\z)"));
    const QRegularExpressionMatch match = SHAPE.match(id);
    if (!match.hasMatch()) {
        return id;
    }
    QString family = match.captured(1);
    family[0] = family[0].toUpper();
    QString version = match.captured(2);
    if (!match.captured(3).isEmpty()) {
        version += u'.' + match.captured(3);
    }
    return family + u' ' + version;
}

}  // namespace

bool IsTrusted(const QString& claudeJson, const QString& cwd) {
    if (cwd.isEmpty()) {
        return false;
    }
    const QJsonObject projects =
        ReadObject(claudeJson).value(Key("projects")).toObject();
    if (HasTrust(projects, cwd)) {
        return true;
    }
    // Claude Code may have recorded the real path of a symlinked directory.
    const QString real = QFileInfo(cwd).canonicalFilePath();
    return !real.isEmpty() && real != QDir::cleanPath(cwd) &&
           HasTrust(projects, real);
}

std::optional<StatusLineSetting> ReadStatusLineSetting(
    const StatusLineFiles& files, const QString& cwd) {
    struct Candidate {
        QString Path;
        bool Project;
    };
    std::vector<Candidate> candidates;
    if (!cwd.isEmpty()) {
        const QDir dir(cwd);
        candidates.push_back(
            {dir.filePath(Key(".claude/settings.local.json")), true});
        candidates.push_back(
            {dir.filePath(Key(".claude/settings.json")), true});
    }
    candidates.push_back({files.UserSettings, false});
    std::optional<bool> trusted;
    for (const Candidate& candidate : candidates) {
        const QJsonObject settings = ReadObject(candidate.Path);
        if (!settings.contains(Key("statusLine"))) {
            continue;
        }
        if (candidate.Project) {
            if (!trusted) {
                trusted = IsTrusted(files.ClaudeJson, cwd);
            }
            if (!*trusted) {
                // Claude Code does not run a command of a project that it
                // does not trust: the next file decides.
                continue;
            }
        }
        return FromValue(settings.value(Key("statusLine")));
    }
    return std::nullopt;
}

QJsonArray ParseStatusLineOutput(QByteArrayView output) {
    return Parser().Run(output);
}

QByteArray StatusLineJson(const StatusLineSession& session) {
    QJsonObject root{
        {Key("session_id"), session.SessionId},
        {Key("transcript_path"), session.TranscriptPath},
        {Key("cwd"), session.Cwd},
        {Key("workspace"), QJsonObject{{Key("current_dir"), session.Cwd},
                                       {Key("project_dir"), session.Cwd}}}};
    if (!session.SessionName.isEmpty()) {
        root.insert(Key("session_name"), session.SessionName);
    }
    if (!session.ModelId.isEmpty()) {
        root.insert(Key("model"), QJsonObject{{Key("id"), session.ModelId},
                                              {Key("display_name"),
                                               DisplayName(session.ModelId)}});
    }
    if (session.Usage) {
        const TokenUsage& usage = *session.Usage;
        const qint64 input =
            usage.Input + usage.CacheCreation + usage.CacheRead;
        const qint64 used = input * 100 / CONTEXT_WINDOW_TOKENS;
        root.insert(
            Key("context_window"),
            QJsonObject{
                {Key("total_input_tokens"), input},
                {Key("total_output_tokens"), usage.Output},
                {Key("context_window_size"), CONTEXT_WINDOW_TOKENS},
                {Key("used_percentage"), used},
                {Key("remaining_percentage"), std::max<qint64>(0, 100 - used)},
                {Key("current_usage"),
                 QJsonObject{
                     {Key("input_tokens"), usage.Input},
                     {Key("output_tokens"), usage.Output},
                     {Key("cache_creation_input_tokens"), usage.CacheCreation},
                     {Key("cache_read_input_tokens"), usage.CacheRead}}}});
        root.insert(Key("exceeds_200k_tokens"),
                    input + usage.Output > CONTEXT_WINDOW_TOKENS);
    }
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

StatusLine::StatusLine(StatusLineFiles files,
                       std::chrono::milliseconds debounce,
                       std::chrono::milliseconds timeout, QObject* parent)
    : QObject(parent), Files_(std::move(files)), Timeout_(timeout) {
    DebounceTimer_.setSingleShot(true);
    DebounceTimer_.setInterval(debounce);
    // The pause is over: the setting is looked at again (trust may have been
    // given), and the command runs unless the look started it.
    connect(&DebounceTimer_, &QTimer::timeout, this, [this] {
        if (!Reload()) {
            Run();
        }
    });
    connect(&RefreshTimer_, &QTimer::timeout, this, [this] { Run(); });
    const auto onFile = [this] {
        SyncWatcher();
        Reload();
    };
    connect(&Watcher_, &QFileSystemWatcher::fileChanged, this, onFile);
    connect(&Watcher_, &QFileSystemWatcher::directoryChanged, this, onFile);
}

StatusLine::~StatusLine() { Cancel(); }

void StatusLine::SetSession(const StatusLineSession& session) {
    const bool first = !HaveSession_;
    const bool moved = !first && session.Cwd != Session_.Cwd;
    const bool trigger = first || session.SessionId != Session_.SessionId ||
                         session.Turns != Session_.Turns ||
                         session.Compactions != Session_.Compactions ||
                         session.Mode != Session_.Mode ||
                         session.Columns != Session_.Columns ||
                         session.Cwd != Session_.Cwd;
    Session_ = session;
    HaveSession_ = true;
    if (first || moved) {
        SyncWatcher();
        // The first look runs the command at once, which covers the trigger.
        if (Reload()) {
            return;
        }
    }
    if (trigger && Setting_) {
        DebounceTimer_.start();
    }
}

QJsonObject StatusLine::Output() const {
    if (!Setting_ || Rows_.isEmpty()) {
        return {};
    }
    return {{Key("rows"), Rows_}, {Key("padding"), Setting_->Padding}};
}

bool StatusLine::Reload() {
    const auto setting = ReadStatusLineSetting(Files_, Session_.Cwd);
    if (setting == Setting_) {
        return false;
    }
    Setting_ = setting;
    DebounceTimer_.stop();
    if (Setting_ && Setting_->RefreshSeconds > 0) {
        RefreshTimer_.start(std::chrono::seconds(Setting_->RefreshSeconds));
    } else {
        RefreshTimer_.stop();
    }
    if (!Setting_) {
        Cancel();
        SetRows({});
        emit Changed();
        return true;
    }
    emit Changed();
    Run();
    return true;
}

void StatusLine::SyncWatcher() {
    QStringList wanted{Files_.UserSettings,
                       QFileInfo(Files_.UserSettings).absolutePath()};
    if (!Session_.Cwd.isEmpty()) {
        const QDir dir(Session_.Cwd);
        // The directory too: a file that is replaced by a rename, or made
        // after the chat opened, is seen as a change of its directory.
        wanted << Session_.Cwd << dir.filePath(Key(".claude"))
               << dir.filePath(Key(".claude/settings.json"))
               << dir.filePath(Key(".claude/settings.local.json"));
    }
    QStringList present;
    for (const QString& path : std::as_const(wanted)) {
        if (!path.isEmpty() && QFileInfo::exists(path)) {
            present.append(path);
        }
    }
    const QStringList watched = Watcher_.files() + Watcher_.directories();
    QStringList stale;
    for (const QString& path : watched) {
        if (!present.contains(path)) {
            stale.append(path);
        }
    }
    if (!stale.isEmpty()) {
        Watcher_.removePaths(stale);
    }
    QStringList missing;
    for (const QString& path : std::as_const(present)) {
        if (!watched.contains(path)) {
            missing.append(path);
        }
    }
    if (!missing.isEmpty()) {
        Watcher_.addPaths(missing);
    }
}

void StatusLine::Run() {
    if (!Setting_ || !HaveSession_) {
        return;
    }
    Cancel();
    DebounceTimer_.stop();
    RunRequest request;
    request.Program = QStringLiteral("/bin/sh");
    request.Args = {QStringLiteral("-c"), Setting_->Command};
    if (QFileInfo(Session_.Cwd).isDir()) {
        request.WorkingDirectory = Session_.Cwd;
    }
    request.Timeout = Timeout_;
    request.Name = QStringLiteral("status line");
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(Key("COLUMNS"), QString::number(Session_.Columns));
    request.Environment = environment;
    // Only the JSON goes to the command, never a word of the session as an
    // argument.
    request.Input = StatusLineJson(Session_);
    request.MaxOutput = MAX_STATUS_BYTES;
    Run_ = new ClaudeRun(std::move(request), this);
    const quint64 generation = Generation_;
    const QString command = Setting_->Command;
    Run_->Start().then(this, [this, generation, command](RunResult result) {
        if (generation == Generation_) {
            Finish(command, result);
        }
    });
}

void StatusLine::Cancel() {
    ++Generation_;
    if (Run_) {
        delete Run_.data();
    }
}

void StatusLine::Finish(const QString& command, const RunResult& result) {
    if (!result || result->ExitCode != 0) {
        // One line for a command, not for every run of it.
        if (!Logged_.contains(command)) {
            Logged_.insert(command);
            qWarning("claude-adapter: status line: %s",
                     qUtf8Printable(
                         result ? QStringLiteral("the command exited with %1")
                                      .arg(result->ExitCode)
                                : result.error()));
        }
        SetRows({});
        return;
    }
    SetRows(ParseStatusLineOutput(result->StandardOutput));
}

void StatusLine::SetRows(QJsonArray rows) {
    if (rows == Rows_) {
        return;
    }
    Rows_ = std::move(rows);
    emit Changed();
}

}  // namespace roost::claude
