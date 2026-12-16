#include "chat/model/item.hpp"

#include <QMetaType>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QVariantList>

#include <cmath>

#include "chat/model/diff.hpp"

namespace roost::chat {

std::optional<qlonglong> WholeNumber(const QVariant& value) {
    switch (value.typeId()) {
        case QMetaType::Int:
        case QMetaType::UInt:
        case QMetaType::LongLong:
        case QMetaType::ULongLong:
            return value.toLongLong();
        case QMetaType::Double: {
            const double number = value.toDouble();
            if (std::isfinite(number) && number == std::floor(number) &&
                std::abs(number) < 9e15) {
                return static_cast<qlonglong>(number);
            }
            return std::nullopt;
        }
        default:
            return std::nullopt;
    }
}

std::optional<QString> StringOf(const QVariantMap& map, const char* key) {
    const QVariant value = map.value(QString::fromLatin1(key));
    if (value.typeId() != QMetaType::QString) {
        return std::nullopt;
    }
    return value.toString();
}

bool IsTrue(const QVariantMap& map, const char* key) {
    const QVariant value = map.value(QString::fromLatin1(key));
    return value.typeId() == QMetaType::Bool && value.toBool();
}

namespace {

QVariantList ParseDiffs(const QVariant& raw) {
    QVariantList out;
    if (raw.typeId() != QMetaType::QVariantList) {
        return out;
    }
    for (const QVariant& entry : raw.toList()) {
        const QVariantMap diff = entry.toMap();
        const QString path = StringOf(diff, "path").value_or(QString());
        if (path.isEmpty()) {
            continue;
        }
        const bool truncated = IsTrue(diff, "truncated");
        QVariantList hunks;
        if (!truncated) {
            const QString patch = StringOf(diff, "patch").value_or(QString());
            hunks =
                patch.isEmpty()
                    ? DiffOfTexts(StringOf(diff, "oldText").value_or(QString()),
                                  StringOf(diff, "newText").value_or(QString()))
                    : ParseUnifiedDiff(patch);
        }
        out.append(QVariantMap{
            {"path", path}, {"truncated", truncated}, {"hunks", hunks}});
    }
    return out;
}

QString OneOf(const QString& value, const QSet<QString>& known,
              const QString& otherwise) {
    return known.contains(value) ? value : otherwise;
}

}  // namespace

QVariantMap ParseDialog(const QVariantMap& raw) {
    const QString id = StringOf(raw, "id").value_or(QString());
    const QString kind = StringOf(raw, "kind").value_or(QString());
    if (id.isEmpty() ||
        (kind != "permission" && kind != "question" && kind != "plan")) {
        return {};
    }
    QVariantMap card{{"id", id}, {"kind", kind}};
    for (const char* key : {"tool", "summary", "description", "plan"}) {
        card.insert(key, StringOf(raw, key).value_or(QString()));
    }
    // The flags of a command that widen what Allow allows.
    card.insert("noSandbox", IsTrue(raw, "noSandbox"));
    card.insert("inBackground", IsTrue(raw, "inBackground"));
    QVariantList suggestions;
    for (const QVariant& one : raw.value("suggestions").toList()) {
        if (one.typeId() == QMetaType::QString) {
            suggestions.append(one);
        }
    }
    card.insert("suggestions", suggestions);
    QVariantList questions;
    for (const QVariant& one : raw.value("questions").toList()) {
        const QVariantMap question = one.toMap();
        QVariantList options;
        for (const QVariant& option : question.value("options").toList()) {
            options.append(QVariantMap{
                {"label",
                 StringOf(option.toMap(), "label").value_or(QString())},
                {"description",
                 StringOf(option.toMap(), "description").value_or(QString())}});
        }
        questions.append(QVariantMap{
            {"question", StringOf(question, "question").value_or(QString())},
            {"header", StringOf(question, "header").value_or(QString())},
            {"multiSelect", IsTrue(question, "multiSelect")},
            {"options", options}});
    }
    card.insert("questions", questions);
    card.insert("diffs", ParseDiffs(raw.value("diffs")));
    return card;
}

namespace {

void AddPart(QVariantList& parts, const char* kind, const QString& text) {
    if (!text.isEmpty()) {
        parts.append(QVariantMap{{"kind", kind}, {"text", text}});
    }
}

// Runs of lines that start with ">" are quotes (the marker and one space after
// it dropped), the rest is text. The same inside a pasted block: text copied
// from a terminal is often a quote itself.
void AddTextAndQuotes(QVariantList& parts, const QString& text) {
    QStringList run;
    bool quoting = false;
    const auto flush = [&] {
        AddPart(parts, quoting ? "quote" : "text", run.join('\n'));
        run.clear();
    };
    for (const QString& line : text.split('\n')) {
        const bool quote = line.startsWith('>');
        if (quote != quoting) {
            flush();
            quoting = quote;
        }
        run.append(quote
                       ? line.mid(line.startsWith(QStringLiteral("> ")) ? 2 : 1)
                       : line);
    }
    flush();
}

QString WithoutOneNewline(QString text, bool front, bool back) {
    if (front && text.startsWith('\n')) {
        text.remove(0, 1);
    }
    if (back && text.endsWith('\n')) {
        text.chop(1);
    }
    return text;
}

}  // namespace

QVariantList UserTextParts(const QString& text) {
    // The pair is `<pasted_content id="X">` ... `</pasted_content id="X">` with
    // the same X; a tag with no pair stays in the text as it is.
    static const QRegularExpression OPEN(
        QStringLiteral("<pasted_content id=\"([^\"<>]*)\">"));
    QVariantList parts;
    qsizetype done = 0;
    qsizetype from = 0;
    while (true) {
        const QRegularExpressionMatch open = OPEN.match(text, from);
        if (!open.hasMatch()) {
            break;
        }
        const QString close =
            QStringLiteral("</pasted_content id=\"%1\">").arg(open.captured(1));
        const qsizetype end = text.indexOf(close, open.capturedEnd());
        if (end < 0) {
            from = open.capturedEnd();
            continue;
        }
        AddTextAndQuotes(parts, WithoutOneNewline(
                                    text.mid(done, open.capturedStart() - done),
                                    done > 0, true));
        QVariantList inner;
        AddTextAndQuotes(
            inner, WithoutOneNewline(
                       text.mid(open.capturedEnd(), end - open.capturedEnd()),
                       true, true));
        if (!inner.isEmpty()) {
            parts.append(QVariantMap{{"kind", "pasted"}, {"parts", inner}});
        }
        done = end + close.size();
        from = done;
    }
    AddTextAndQuotes(parts, WithoutOneNewline(text.mid(done), done > 0, false));
    return parts;
}

std::optional<QVariantMap> ParseItem(const QVariantMap& raw) {
    const std::optional<qlonglong> seq = WholeNumber(raw.value("seq"));
    const QString id = StringOf(raw, "id").value_or(QString());
    const QString kind = StringOf(raw, "kind").value_or(QString());
    if (!seq || *seq < 0 || id.isEmpty()) {
        return std::nullopt;
    }
    static const QSet<QString> TEXT_KINDS = {"user", "assistant", "thinking",
                                             "notice"};
    const bool isTool = kind == QStringLiteral("tool");
    const bool isPlan = kind == QStringLiteral("plan");
    if (!isTool && !isPlan && !TEXT_KINDS.contains(kind)) {
        return std::nullopt;
    }
    QVariantMap item{{"seq", *seq},
                     {"id", id},
                     {"kind", kind},
                     {"truncated", IsTrue(raw, "truncated")}};
    if (const auto at = WholeNumber(raw.value("at"))) {
        item.insert("at", *at);
    }
    if (const auto parent = StringOf(raw, "parentId")) {
        item.insert("parentId", *parent);
    }
    if (isPlan) {
        static const QSet<QString> PLAN_STATUSES = {"pending", "in_progress",
                                                    "completed"};
        QVariantList entries;
        if (raw.value("entries").typeId() == QMetaType::QVariantList) {
            for (const QVariant& entry : raw.value("entries").toList()) {
                const QVariantMap map = entry.toMap();
                entries.append(QVariantMap{
                    {"content", StringOf(map, "content").value_or(QString())},
                    {"status",
                     OneOf(StringOf(map, "status").value_or(QString()),
                           PLAN_STATUSES, QStringLiteral("pending"))}});
            }
        }
        item.insert("entries", entries);
        return item;
    }
    if (!isTool) {
        item.insert("text", StringOf(raw, "text").value_or(QString()));
        if (kind == QStringLiteral("user")) {
            item.insert("parts", UserTextParts(item.value("text").toString()));
            if (const auto path = StringOf(raw, "imagePath")) {
                item.insert("imagePath", *path);
            }
        }
        if (kind == QStringLiteral("notice")) {
            item.insert("level",
                        StringOf(raw, "level") == QStringLiteral("error")
                            ? QStringLiteral("error")
                            : QStringLiteral("info"));
        }
        return item;
    }
    static const QSet<QString> TOOL_KINDS = {"read",  "edit",   "delete",
                                             "move",  "search", "execute",
                                             "think", "fetch"};
    static const QSet<QString> STATUSES = {"pending", "waiting", "completed",
                                           "failed"};
    item.insert("name", StringOf(raw, "name").value_or(QString()));
    item.insert("toolKind", OneOf(StringOf(raw, "toolKind").value_or(QString()),
                                  TOOL_KINDS, QStringLiteral("other")));
    item.insert("title", StringOf(raw, "title").value_or(QString()));
    item.insert("input", raw.value("input").typeId() == QMetaType::QVariantMap
                             ? raw.value("input")
                             : QVariant(QVariantMap()));
    item.insert("status", OneOf(StringOf(raw, "status").value_or(QString()),
                                STATUSES, QStringLiteral("pending")));
    if (const auto output = StringOf(raw, "output")) {
        item.insert("output", *output);
    }
    item.insert("diffs", ParseDiffs(raw.value("diffs")));
    return item;
}

}  // namespace roost::chat
