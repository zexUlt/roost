#include "claude/backend/status_line.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcessEnvironment>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "claude/backend/status_relay.hpp"

namespace roost::claude {

namespace {

constexpr qint64 MAX_FILE_BYTES = 64LL * 1024 * 1024;
constexpr int MAX_PADDING = 20;
constexpr qsizetype MAX_OSC_CHARS = 4096;
constexpr qint64 DEFAULT_WINDOW_TOKENS = 200'000;
constexpr qint64 WIDE_WINDOW_TOKENS = 1'000'000;
// shortcut: the server's current auto-compact window of a 1M model, it may
// change; look at https://code.claude.com/docs/en/model-config ("Set the
// auto-compact window") when the percentages drift.
constexpr qint64 WIDE_AUTO_COMPACT_TOKENS = 400'000;
// `exceeds_200k_tokens` is a fixed 200k threshold, whatever the window is.
constexpr qint64 EXCEEDS_TOKENS = 200'000;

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

bool Accepted(const QJsonObject& projects, const QString& path) {
    return projects.value(path)
        .toObject()
        .value(Key("hasTrustDialogAccepted"))
        .toBool();
}

// The directory and, outside a git repository, its parents.
bool HasTrust(const QJsonObject& projects, const QString& start, bool parents) {
    QString path = QDir::cleanPath(start);
    for (;;) {
        if (Accepted(projects, path)) {
            return true;
        }
        const qsizetype slash = path.lastIndexOf(u'/');
        if (!parents || slash < 0 || path == QStringLiteral("/")) {
            return false;
        }
        path = slash == 0 ? QStringLiteral("/") : path.left(slash);
    }
}

QString FirstLine(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.read(4096))
                                                .section(u'\n', 0, 0)
                                                .trimmed()
                                          : QString();
}

// A tree of the files that make a settings object: the file, then the drop-ins
// of its `.d` directory in the order of their names.
QStringList ManagedFiles(const QString& path) {
    if (path.isEmpty()) {
        return {};
    }
    QStringList files{path};
    const QFileInfo info(path);
    const QDir dropIns(info.absolutePath() + u'/' + info.completeBaseName() +
                       QStringLiteral(".d"));
    for (const QString& name :
         dropIns.entryList({Key("*.json")}, QDir::Files, QDir::Name)) {
        files.append(dropIns.filePath(name));
    }
    return files;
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

}  // namespace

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

QStringList EffortLevels(const QString& modelName) {
    static const QRegularExpression SHAPE(
        QStringLiteral(R"(\A(Fable|Opus|Sonnet|Haiku) (\d+)(?:\.(\d+))?)"));
    const QRegularExpressionMatch match = SHAPE.match(modelName);
    if (!match.hasMatch()) {
        return {};
    }
    const QString family = match.captured(1);
    const int version =
        (match.captured(2).toInt() * 100) + match.captured(3).toInt();
    QStringList levels{QStringLiteral("low"), QStringLiteral("medium"),
                       QStringLiteral("high")};
    if (family == u"Fable" || (family == u"Opus" && version >= 407) ||
        (family == u"Sonnet" && version >= 500) ||
        (family == u"Haiku" && version >= 505)) {
        levels << QStringLiteral("xhigh");
    } else if (version != 406 || family == u"Haiku") {
        return {};
    }
    return levels << QStringLiteral("max") << QStringLiteral("auto");
}

qint64 ContextWindowTokens(const QString& modelId, bool seenOver200k) {
    // The transcript's `message.model` has no `[1m]`, Claude Code's own id has.
    if (seenOver200k || modelId.endsWith(QStringLiteral("[1m]"))) {
        return WIDE_WINDOW_TOKENS;
    }
    // 1M by default: Fable, Sonnet 5 and later, Haiku 5.5 and later, Opus 4.7
    // and later. Opus 4.6 and Sonnet 4.6 have 1M only with `[1m]`, the rest and
    // an id of another shape 200k. https://code.claude.com/docs/en/model-config
    // ("Extended context").
    static const QRegularExpression SHAPE(QStringLiteral(
        R"(\Aclaude-([a-z]+)-(\d+)(?:-(\d{1,2}))?(?:-\d{8})?\z)"));
    const QRegularExpressionMatch match = SHAPE.match(modelId);
    if (!match.hasMatch()) {
        return DEFAULT_WINDOW_TOKENS;
    }
    const QString family = match.captured(1);
    const int major = match.captured(2).toInt();
    const int minor = match.captured(3).toInt();
    const bool wide = family == QStringLiteral("fable") ||
                      (family == QStringLiteral("sonnet") && major >= 5) ||
                      (family == QStringLiteral("haiku") &&
                       (major > 5 || (major == 5 && minor >= 5))) ||
                      (family == QStringLiteral("opus") &&
                       (major > 4 || (major == 4 && minor >= 7)));
    return wide ? WIDE_WINDOW_TOKENS : DEFAULT_WINDOW_TOKENS;
}

QString DefaultManagedSettingsPath() {
#ifdef Q_OS_MACOS
    return QStringLiteral(
        "/Library/Application Support/ClaudeCode/managed-settings.json");
#else
    return QStringLiteral("/etc/claude-code/managed-settings.json");
#endif
}

ProjectRoot FindProjectRoot(const QString& cwd) {
    const QString start = QDir::cleanPath(cwd);
    QString path = start;
    while (!path.isEmpty()) {
        const QFileInfo git(path + QStringLiteral("/.git"));
        if (git.isDir()) {
            return {path, true};
        }
        if (git.isFile()) {
            // A linked worktree or a submodule: `gitdir: <dir>`. The dir of a
            // worktree has `commondir`, the `.git` of the main checkout.
            QString gitDir = FirstLine(git.filePath());
            if (gitDir.startsWith(QStringLiteral("gitdir:"))) {
                gitDir = QDir(path).absoluteFilePath(gitDir.mid(7).trimmed());
                const QString common = FirstLine(gitDir + "/commondir");
                if (!common.isEmpty()) {
                    const QFileInfo main(
                        QDir::cleanPath(QDir(gitDir).absoluteFilePath(common)));
                    if (main.fileName() == QStringLiteral(".git")) {
                        return {main.absolutePath(), true};
                    }
                }
            }
            return {path, true};
        }
        const qsizetype slash = path.lastIndexOf(u'/');
        if (slash < 0 || path == QStringLiteral("/")) {
            break;
        }
        path = slash == 0 ? QStringLiteral("/") : path.left(slash);
    }
    return {start, false};
}

bool IsTrusted(const QString& claudeJson, const QString& cwd) {
    if (cwd.isEmpty()) {
        return false;
    }
    const QJsonObject projects =
        ReadObject(claudeJson).value(Key("projects")).toObject();
    const ProjectRoot root = FindProjectRoot(cwd);
    if (HasTrust(projects, root.Path, !root.InGit)) {
        return true;
    }
    // Claude Code may have recorded the real path of a symlinked directory.
    const QString real = QFileInfo(root.Path).canonicalFilePath();
    return !real.isEmpty() && real != root.Path &&
           HasTrust(projects, real, !root.InGit);
}

namespace {

struct Candidate {
    QString Path;
    bool Project = false;
    bool Managed = false;
};

// In the order of precedence, highest first.
std::vector<Candidate> Candidates(const StatusLineFiles& files,
                                  const QString& cwd) {
    std::vector<Candidate> candidates;
    const QStringList managed = ManagedFiles(files.ManagedSettings);
    if (!managed.isEmpty()) {
        // One settings object of them: the path stands for all of the files.
        candidates.push_back({files.ManagedSettings, false, true});
    }
    if (!cwd.isEmpty()) {
        const QString root = FindProjectRoot(cwd).Path;
        const QString local = Key("/.claude/settings.local.json");
        candidates.push_back({root + local, true, false});
        if (QDir::cleanPath(cwd) != root) {
            // Where Claude Code before 2.1.211 kept it.
            candidates.push_back({QDir::cleanPath(cwd) + local, true, false});
        }
        candidates.push_back(
            {QDir::cleanPath(cwd) + Key("/.claude/settings.json"), true,
             false});
    }
    candidates.push_back({files.UserSettings, false, false});
    return candidates;
}

// Nested blocks merge key by key, any other value of a later file replaces
// the one of an earlier file (the drop-in rules of the managed settings).
void MergeInto(QJsonObject& target, const QJsonObject& later) {
    for (auto it = later.begin(); it != later.end(); ++it) {
        if (it.value().isObject() && target.value(it.key()).isObject()) {
            QJsonObject block = target.value(it.key()).toObject();
            MergeInto(block, it.value().toObject());
            target.insert(it.key(), block);
        } else {
            target.insert(it.key(), it.value());
        }
    }
}

QJsonObject ReadManaged(const StatusLineFiles& files) {
    QJsonObject merged;
    for (const QString& path : ManagedFiles(files.ManagedSettings)) {
        MergeInto(merged, ReadObject(path));
    }
    return merged;
}

QJsonObject ReadCandidate(const StatusLineFiles& files,
                          const Candidate& candidate) {
    return candidate.Managed ? ReadManaged(files) : ReadObject(candidate.Path);
}

}  // namespace

std::optional<StatusLineSetting> ReadStatusLineSetting(
    const StatusLineFiles& files, const QString& cwd) {
    // Claude Code turns the status line off in a folder it does not trust,
    // the managed one too.
    if (!IsTrusted(files.ClaudeJson, cwd)) {
        return std::nullopt;
    }
    // Under `allowManagedHooksOnly` only the managed settings are read.
    const bool managedOnly =
        ReadManaged(files).value(Key("allowManagedHooksOnly")).toBool();
    bool lineKnown = false;
    bool lineManaged = false;
    std::optional<StatusLineSetting> line;
    bool hooksKnown = false;
    bool hooksOff = false;
    bool hooksOffManaged = false;
    for (const Candidate& candidate : Candidates(files, cwd)) {
        if (managedOnly && !candidate.Managed) {
            continue;
        }
        const QJsonObject settings = ReadCandidate(files, candidate);
        const bool hasLine = !lineKnown && settings.contains(Key("statusLine"));
        const bool hasHooks =
            !hooksKnown && settings.contains(Key("disableAllHooks"));
        if (!hasLine && !hasHooks) {
            continue;
        }
        if (hasHooks) {
            hooksKnown = true;
            hooksOff = settings.value(Key("disableAllHooks")).toBool();
            hooksOffManaged = candidate.Managed;
        }
        if (hasLine) {
            lineKnown = true;
            lineManaged = candidate.Managed;
            line = FromValue(settings.value(Key("statusLine")));
            // The relay of the limits (ADR 017): only the person's own
            // command runs here, never `tee` and its file.
            if (line) {
                if (const auto original = UnwrapRelay(line->Command)) {
                    line->Command = *original;
                    if (*original == NO_STATUS_LINE) {
                        line.reset();
                    }
                }
            }
        }
    }
    if (hooksOff && !(lineManaged && !hooksOffManaged)) {
        return std::nullopt;
    }
    return line;
}

QJsonArray ParseStatusLineOutput(QByteArrayView output) {
    return Parser().Run(output);
}

RateLimits RateLimits::Live(qint64 nowSeconds) const {
    RateLimits live = *this;
    for (auto* window : {&live.FiveHour, &live.SevenDay}) {
        if (*window && (*window)->ResetsAt <= nowSeconds) {
            window->reset();
        }
    }
    return live;
}

namespace {

// The cuts of an answer of the adapter, which this process does not trust.
constexpr qsizetype MAX_POOLS = 16;
constexpr qsizetype MAX_METERS = 32;
constexpr qsizetype MAX_TIME_CHARS = 64;

std::optional<RateLimitWindow> WindowOf(const QJsonObject& meter,
                                        qint64 nowSeconds) {
    const QJsonValue percent = meter.value(Key("usedPercent"));
    const QJsonValue resets = meter.value(Key("resetsAt"));
    if (!percent.isDouble() || !resets.isString() ||
        resets.toString().size() > MAX_TIME_CHARS) {
        return std::nullopt;
    }
    QDateTime at = QDateTime::fromString(resets.toString(), Qt::ISODateWithMs);
    if (!at.isValid()) {
        at = QDateTime::fromString(resets.toString(), Qt::ISODate);
    }
    const double used = percent.toDouble();
    if (!at.isValid() || !std::isfinite(used) ||
        at.toSecsSinceEpoch() <= nowSeconds) {
        return std::nullopt;
    }
    return RateLimitWindow{.UsedPercentage = std::clamp(used, 0.0, 100.0),
                           .ResetsAt = at.toSecsSinceEpoch()};
}

QJsonObject WindowJson(const RateLimitWindow& window) {
    return {{Key("used_percentage"), window.UsedPercentage},
            {Key("resets_at"), window.ResetsAt}};
}

}  // namespace

RateLimits ParseQuotaStatus(const QJsonObject& status, qint64 nowSeconds) {
    RateLimits limits;
    const QJsonArray pools = status.value(Key("pools")).toArray();
    for (qsizetype i = 0; i < std::min(pools.size(), MAX_POOLS); ++i) {
        const QJsonObject pool = pools.at(i).toObject();
        // Other pools hold a `seven_day` meter too: the weekly of one model.
        if (pool.value(Key("poolId")).toString() != QStringLiteral("plan")) {
            continue;
        }
        const QJsonArray meters = pool.value(Key("meters")).toArray();
        for (qsizetype j = 0; j < std::min(meters.size(), MAX_METERS); ++j) {
            const QJsonObject meter = meters.at(j).toObject();
            const QString id = meter.value(Key("meterId")).toString();
            if (id == QStringLiteral("five_hour")) {
                limits.FiveHour = WindowOf(meter, nowSeconds);
            } else if (id == QStringLiteral("seven_day")) {
                limits.SevenDay = WindowOf(meter, nowSeconds);
            }
        }
    }
    return limits;
}

std::optional<RateLimits> ParseStatusLineLimits(const QJsonObject& input,
                                                qint64 nowSeconds) {
    const QJsonValue value = input.value(Key("rate_limits"));
    if (!value.isObject()) {
        return std::nullopt;
    }
    const QJsonObject object = value.toObject();
    const auto window =
        [&](const char* name) -> std::optional<RateLimitWindow> {
        const QJsonObject meter = object.value(Key(name)).toObject();
        const QJsonValue percent = meter.value(Key("used_percentage"));
        const QJsonValue resets = meter.value(Key("resets_at"));
        if (!percent.isDouble() || !resets.isDouble()) {
            return std::nullopt;
        }
        const double used = percent.toDouble();
        const double at = resets.toDouble();
        // 1e15 s is far beyond any date and keeps the cast defined.
        if (!std::isfinite(used) || !std::isfinite(at) ||
            at != std::floor(at) || at <= static_cast<double>(nowSeconds) ||
            at > 1e15) {
            return std::nullopt;
        }
        return RateLimitWindow{.UsedPercentage = std::clamp(used, 0.0, 100.0),
                               .ResetsAt = static_cast<qint64>(at)};
    };
    return RateLimits{.FiveHour = window("five_hour"),
                      .SevenDay = window("seven_day")};
}

ContextUsage ContextOf(const TokenUsage& usage, const QString& modelId,
                       bool wideWindow, std::optional<qint64> hookWindow) {
    const qint64 input = usage.Input + usage.CacheCreation + usage.CacheRead;
    const qint64 window = hookWindow.value_or(ContextWindowTokens(
        modelId, wideWindow || input > DEFAULT_WINDOW_TOKENS));
    // Since Claude Code v2.1.336 `used_percentage` is of the auto-compact
    // window (https://code.claude.com/docs/en/statusline, "Context window
    // fields"), `auto` capped at the model window. The settings
    // `autoCompactWindow` and `modelSettings` are not read here.
    const qint64 compact =
        window == WIDE_WINDOW_TOKENS ? WIDE_AUTO_COMPACT_TOKENS : window;
    return {.Tokens = input,
            .Window = window,
            .CompactWindow = compact,
            .UsedPercentage = input * 100 / compact};
}

QByteArray StatusLineJson(const StatusLineSession& session) {
    QJsonObject root{
        {Key("session_id"), session.SessionId},
        {Key("transcript_path"), session.TranscriptPath},
        {Key("cwd"), session.Cwd},
        {Key("workspace"), QJsonObject{{Key("current_dir"), session.Cwd},
                                       {Key("project_dir"), session.Cwd},
                                       {Key("added_dirs"), QJsonArray()}}}};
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
        const auto [input, window, compact, used] = ContextOf(
            usage, session.ModelId, session.WideWindow, session.HookWindow);
        root.insert(
            Key("context_window"),
            QJsonObject{
                {Key("total_input_tokens"), input},
                {Key("total_output_tokens"), usage.Output},
                {Key("context_window_size"), window},
                {Key("used_percentage"), used},
                {Key("remaining_percentage"), std::max<qint64>(0, 100 - used)},
                {Key("current_usage"),
                 QJsonObject{
                     {Key("input_tokens"), usage.Input},
                     {Key("output_tokens"), usage.Output},
                     {Key("cache_creation_input_tokens"), usage.CacheCreation},
                     {Key("cache_read_input_tokens"), usage.CacheRead}}}});
        root.insert(Key("exceeds_200k_tokens"),
                    input + usage.Output > EXCEEDS_TOKENS);
    }
    // https://code.claude.com/docs/en/statusline, "rate_limits": each window
    // has `used_percentage` (0 to 100) and `resets_at` (Unix epoch seconds);
    // the whole field and each window are left out when there is no data.
    if (!session.Limits.Empty()) {
        QJsonObject limits;
        if (session.Limits.FiveHour) {
            limits.insert(Key("five_hour"),
                          WindowJson(*session.Limits.FiveHour));
        }
        if (session.Limits.SevenDay) {
            limits.insert(Key("seven_day"),
                          WindowJson(*session.Limits.SevenDay));
        }
        root.insert(Key("rate_limits"), limits);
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
    WatchTimer_.setSingleShot(true);
    WatchTimer_.setInterval(debounce);
    // A directory reports every file made or removed in it; the settings are
    // read again only if one of their files is another than it was.
    connect(&WatchTimer_, &QTimer::timeout, this, [this] {
        SyncWatcher();
        if (Fingerprint() != Fingerprint_) {
            Reload();
        }
    });
    // Started once per pause: events that keep coming must not postpone the
    // read for good.
    const auto onFile = [this] {
        if (!WatchTimer_.isActive()) {
            WatchTimer_.start();
        }
    };
    connect(&Watcher_, &QFileSystemWatcher::fileChanged, this, onFile);
    connect(&Watcher_, &QFileSystemWatcher::directoryChanged, this, onFile);
}

StatusLine::~StatusLine() { Cancel(); }

void StatusLine::SetSession(const StatusLineSession& session) {
    const bool first = !HaveSession_;
    const bool moved = !first && session.Cwd != Session_.Cwd;
    const bool trigger =
        first || session.SessionId != Session_.SessionId ||
        session.Turns != Session_.Turns ||
        session.Compactions != Session_.Compactions ||
        session.Mode != Session_.Mode || session.Columns != Session_.Columns ||
        session.Limits != Session_.Limits || session.Cwd != Session_.Cwd ||
        session.HookWindow != Session_.HookWindow;
    Session_ = session;
    HaveSession_ = true;
    if (first || moved) {
        SyncWatcher();
        // The first look runs the command at once, which covers the trigger.
        if (Reload()) {
            return;
        }
    }
    // Also with no setting: the trust given since is seen at the pause's end.
    if (trigger) {
        DebounceTimer_.start();
    }
}

QJsonObject StatusLine::Output() const {
    if (!Setting_ || Rows_.isEmpty()) {
        return {};
    }
    return {{Key("rows"), Rows_}, {Key("padding"), Setting_->Padding}};
}

QStringList StatusLine::Fingerprint() const {
    QStringList paths = ManagedFiles(Files_.ManagedSettings);
    for (const Candidate& candidate : Candidates(Files_, Session_.Cwd)) {
        paths.append(candidate.Path);
    }
    paths.append(Files_.ClaudeJson);
    QStringList marks;
    for (const QString& path : std::as_const(paths)) {
        const QFileInfo info(path);
        marks.append(QStringLiteral("%1|%2|%3|%4")
                         .arg(path)
                         .arg(info.exists())
                         .arg(info.size())
                         .arg(info.lastModified().toMSecsSinceEpoch()));
    }
    return marks;
}

bool StatusLine::Reload() {
    Fingerprint_ = Fingerprint();
    ++SettingReads_;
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
    if (!Files_.ManagedSettings.isEmpty()) {
        const QFileInfo managed(Files_.ManagedSettings);
        wanted << Files_.ManagedSettings << managed.absolutePath()
               << managed.absolutePath() + u'/' + managed.completeBaseName() +
                      QStringLiteral(".d");
        for (const QString& path : ManagedFiles(Files_.ManagedSettings)) {
            wanted << path;
        }
    }
    if (!Session_.Cwd.isEmpty()) {
        // The directory too: a file that is replaced by a rename, or made
        // after the chat opened, is seen as a change of its directory.
        for (const QString& base : {QDir::cleanPath(Session_.Cwd),
                                    FindProjectRoot(Session_.Cwd).Path}) {
            const QDir dir(base);
            wanted << base << dir.filePath(Key(".claude"))
                   << dir.filePath(Key(".claude/settings.json"))
                   << dir.filePath(Key(".claude/settings.local.json"));
        }
    }
    wanted.removeDuplicates();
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
    request.Verb = QStringLiteral("command `%1`").arg(Setting_->Command);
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
